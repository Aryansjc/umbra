#include "tui_app.hpp"

#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstddef>
#include <csignal>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "acp_backend.hpp"
#include "ansi_region.hpp"
#include "command_palette.hpp"
#include "config.hpp"
#include "events.hpp"
#include "osc.hpp"
#include "process_pipe.hpp"
#include "replay_backend.hpp"
#include "screen_buffer.hpp"
#include "session_store.hpp"
#include "tui_input.hpp"
#include "tui_overlay.hpp"
#include "tui_renderer.hpp"
#include "term_guard.hpp"
#include "theme.hpp"
#include "utf8_width.hpp"

namespace agy::app {

namespace {

using Clock = std::chrono::steady_clock;

std::optional<std::string> pick_option_id(
    const core::PermissionRequest& req,
    std::string_view preferred_kind,
    std::string_view fallback_kind = "") {
    for (const auto& opt : req.options) {
        if (opt.kind == preferred_kind) {
            return opt.option_id;
        }
    }
    if (!fallback_kind.empty()) {
        for (const auto& opt : req.options) {
            if (opt.kind == fallback_kind) {
                return opt.option_id;
            }
        }
    }
    return std::nullopt;
}

std::string run_capture(std::string_view command, int* exit_status = nullptr) {
    transport::SpawnOptions spawn;
    spawn.executable = "/bin/sh";
    spawn.args = {"-c", std::string(command)};
    const transport::CommandCaptureResult res =
        transport::run_command_capture(spawn, 5000);
    if (exit_status != nullptr) {
        *exit_status = res.timed_out ? 124 : res.exit_code;
    }
    if (!res.spawned) {
        return {};
    }
    return res.stdout_data;
}

std::string shell_quote(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('\'');
    for (const char c : text) {
        if (c == '\'') {
            out.append("'\\''");
        } else {
            out.push_back(c);
        }
    }
    out.push_back('\'');
    return out;
}

std::string trim_ascii(std::string_view text) {    std::size_t begin = 0;
    while (begin < text.size() &&
           std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
        ++begin;
    }
    std::size_t end = text.size();
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

std::string base64_encode(std::string_view text) {
    static constexpr std::array<char, 64> kAlphabet{
        'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L', 'M',
        'N', 'O', 'P', 'Q', 'R', 'S', 'T', 'U', 'V', 'W', 'X', 'Y', 'Z',
        'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm',
        'n', 'o', 'p', 'q', 'r', 's', 't', 'u', 'v', 'w', 'x', 'y', 'z',
        '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', '+', '/'};
    std::string out;
    out.reserve(((text.size() + 2) / 3) * 4);
    std::size_t i = 0;
    while (i + 2 < text.size()) {
        const unsigned int v = (static_cast<unsigned int>(
                                    static_cast<unsigned char>(text[i])) << 16U) |
                               (static_cast<unsigned int>(
                                    static_cast<unsigned char>(text[i + 1])) << 8U) |
                               static_cast<unsigned int>(
                                   static_cast<unsigned char>(text[i + 2]));
        out.push_back(kAlphabet.at((v >> 18U) & 0x3FU));
        out.push_back(kAlphabet.at((v >> 12U) & 0x3FU));
        out.push_back(kAlphabet.at((v >> 6U) & 0x3FU));
        out.push_back(kAlphabet.at(v & 0x3FU));
        i += 3;
    }
    if (i + 1 == text.size()) {
        const unsigned int v = static_cast<unsigned int>(
                                   static_cast<unsigned char>(text[i])) << 16U;
        out.push_back(kAlphabet.at((v >> 18U) & 0x3FU));
        out.push_back(kAlphabet.at((v >> 12U) & 0x3FU));
        out.append("==");
    } else if (i + 2 == text.size()) {
        const unsigned int v = (static_cast<unsigned int>(
                                    static_cast<unsigned char>(text[i])) << 16U) |
                               (static_cast<unsigned int>(
                                    static_cast<unsigned char>(text[i + 1])) << 8U);
        out.push_back(kAlphabet.at((v >> 18U) & 0x3FU));
        out.push_back(kAlphabet.at((v >> 12U) & 0x3FU));
        out.push_back(kAlphabet.at((v >> 6U) & 0x3FU));
        out.push_back('=');
    }
    return out;
}

std::size_t prev_codepoint(std::string_view text, std::size_t pos) {
    if (pos == 0 || text.empty()) {
        return 0;
    }
    std::size_t index = std::min(pos, text.size()) - 1;
    while (index > 0 &&
           (static_cast<unsigned char>(text[index]) & 0xC0U) == 0x80U) {
        --index;
    }
    return index;
}

std::size_t next_codepoint(std::string_view text, std::size_t pos) {
    if (pos >= text.size()) {
        return text.size();
    }
    std::size_t index = pos + 1;
    while (index < text.size() &&
           (static_cast<unsigned char>(text[index]) & 0xC0U) == 0x80U) {
        ++index;
    }
    return index;
}

std::string git_branch(const std::string& cwd) {
    const std::string out = run_capture("git -C '" + cwd + "' rev-parse --abbrev-ref HEAD 2>/dev/null");
    return trim_ascii(out);
}

void write_all(int fd, std::string_view bytes) {
    std::size_t written = 0;
    while (written < bytes.size()) {
        const ssize_t n = ::write(fd, bytes.data() + written, bytes.size() - written);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) {
                continue;
            }
            break;
        }
        written += static_cast<std::size_t>(n);
    }
}

struct LocalCommandSpec {
    std::string_view label;
    std::string_view description;
};

constexpr LocalCommandSpec kLocalCommands[] = {
    {"/help", "Show keybindings and commands"},
    {"/model", "Choose the model"},
    {"/effort", "Choose reasoning effort"},
    {"/mode", "Choose execution mode"},
    {"/agent", "Choose the agent"},
    {"/new", "Start a new session"},
    {"/resume", "Resume a previous session"},
    {"/usage", "Show live token and context usage"},
    {"/credits", "Show plan tier and usage telemetry"},
    {"/quota", "Show quota, tier, and usage telemetry"},
    {"/context", "Show context window usage"},
    {"/expand", "Expand latest activity"},
    {"/thinking", "Toggle thinking display"},
    {"/sidebar", "Toggle sidebar"},
    {"/copy", "Copy last response"},
    {"/clear", "Clear transcript"},
    {"/logs", "Show backend logs"},
    {"/diff", "Show workspace diff stats"},
    {"/skills", "List workspace skills"},
    {"/permissions", "Show permission settings"},
    {"/config", "Show or update configuration"},
    {"/codesearch", "Search the workspace"},
    {"/btw", "Ask a side question in isolation"},
    {"/title", "Set the session title"},
    {"/add-dir", "Add a workspace directory"},
    {"/remote-control", "Manage the remote-control daemon"},
    {"/mcp", "Manage MCP servers"},
    {"/plugin", "Manage plugins"},
    {"/models", "List available models"},
    {"/conversations", "List saved conversations"},
    {"/changelog", "Show changelog and release notes"},
    {"/login", "Log in with Google"},
    {"/logout", "Log out of Antigravity"},
    {"/quit", "Quit agy-lite"},
};

bool starts_with_ci(std::string_view text, std::string_view prefix) noexcept {
    if (prefix.size() > text.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        const unsigned char a = static_cast<unsigned char>(text[i]);
        const unsigned char b = static_cast<unsigned char>(prefix[i]);
        if (std::tolower(a) != std::tolower(b)) {
            return false;
        }
    }
    return true;
}

std::string slash_label(std::string_view name) {
    std::string label = "/";
    if (!name.empty() && name.front() == '/') {
        name.remove_prefix(1);
    }
    label.append(name);
    return label;
}

constexpr std::string_view kEnterScreen =
    "\x1b[?1049h\x1b[2J\x1b[H\x1b[?25l\x1b[?1000h\x1b[?1006h\x1b[?2004h";
constexpr std::string_view kLeaveScreen =
    "\x1b[?2004l\x1b[?1006l\x1b[?1000l\x1b[?25h\x1b[?1049l";

}  // namespace

struct TuiApp::Impl {
    explicit Impl(AppOptions options)
        : opts(std::move(options)),
          transcript(opts.cwd),
          renderer(config::make_ui_palette()),
          screen(80, 24) {
        view.cwd = opts.cwd;
        view.model = opts.model.empty() ? opts.config.default_model : opts.model;
        view.effort = opts.effort.empty() ? opts.config.default_effort : opts.effort;
        if (view.effort.empty()) {
            view.effort = "high";
        }
        const std::string initial_mode = opts.mode.empty() ? "default" : opts.mode;
        view.mode = render::mode_from_id(initial_mode);
        view.sidebar_enabled = true;
        view.submode = opts.agent;
        view.remote_control_active = opts.remote_control;
        palette.set_query("");
    }

    AppOptions opts;
    std::unique_ptr<transport::IBackend> backend;
    std::unique_ptr<transport::FileEventTap> event_tap;
    core::SessionStore store;
    render::Transcript transcript;
    render::TuiRenderer renderer;
    render::ScreenBuffer screen;
    render::CommandPalette palette;
    render::CompletionMenu completion;
    render::Picker picker;
    render::TuiViewState view;
    render::TuiFrameInfo frame;
    InputDecoder decoder;
    std::deque<core::PermissionRequest> pending_perms;
    std::deque<std::string> queued_prompts;
    core::UsageInfo last_usage;

    enum class CompletionKind : std::uint8_t { none, slash, file };
    enum class PickerKind : std::uint8_t { none, model, effort, mode, resume, agent };

    bool has_session_init{false};
    bool initial_prompt_sent{false};
    bool busy{false};
    bool exit_requested{false};
    bool stdin_closed{false};
    bool suspended{false};
    bool awaiting_crash{false};
    bool replay_done{false};
    bool dirty{true};
    bool palette_open{false};
    bool permission_expanded{false};
    bool completion_dismissed{false};
    bool resume_list_pending{false};
    bool remote_start_attempted{false};
    bool file_index_ready{false};
    int exit_code{0};
    std::string active_session_id;
    std::string resume_target;
    CompletionKind completion_kind{CompletionKind::none};
    PickerKind picker_kind{PickerKind::none};
    std::vector<std::string> file_index;
    std::vector<core::ServerCommand> server_commands;
    std::vector<std::string> agent_choices;

    Clock::time_point turn_start{};
    Clock::time_point last_spinner{};
    Clock::time_point last_sigint{};
    bool has_last_sigint{false};
    RawTermGuard* term_guard_{nullptr};
    render::TurnMode turn_mode{render::TurnMode::build};
    std::string turn_model;

    // ---- terminal lifecycle -------------------------------------------------
    void enter_screen() {
        write_all(STDOUT_FILENO, kEnterScreen);
        screen.invalidate();
        dirty = true;
    }

    void leave_screen() {
        write_all(STDOUT_FILENO, kLeaveScreen);
    }

    // ---- backend ------------------------------------------------------------
    std::unique_ptr<transport::IBackend> make_backend() {
        if (!opts.replay_path.empty()) {
            return std::make_unique<transport::ReplayBackend>(
                opts.replay_path, opts.replay_speed);
        }
        transport::BackendOptions bopts;
        bopts.agy_bin = opts.agy_bin;
        bopts.cwd = opts.cwd;
        bopts.model = opts.model.empty() ? opts.config.default_model : opts.model;
        bopts.effort = opts.effort.empty() ? opts.config.default_effort : opts.effort;
        bopts.mode = opts.mode;
        bopts.agent = opts.agent;
        bopts.resume_session_id = opts.resume_session_id;
        bopts.continue_latest = opts.continue_latest;
        bopts.sandbox = opts.sandbox;
        bopts.add_dirs = opts.add_dirs;
        bopts.dangerously_skip_permissions = opts.dangerously_skip_permissions;
        bopts.disable_telemetry = opts.disable_telemetry;
        bopts.disable_slash_commands = opts.disable_slash_commands;
        bopts.process_per_session = opts.process_per_session;
        bopts.project = opts.project;
        bopts.new_project = opts.new_project;
        bopts.remote_control = opts.remote_control;
        bopts.remote_agent = opts.remote_agent;
        bopts.settings_json = opts.settings_json;
        bopts.json_schema = opts.json_schema;
        bopts.log_file = opts.log_file;
        bopts.print_timeout_sec = opts.print_timeout_sec;
        bopts.extra_flags = opts.config.agy_flags;
        bopts.event_tap = event_tap.get();
        return std::make_unique<transport::AcpBackend>(std::move(bopts));
    }

    bool start_backend(std::string& err) {
        backend = make_backend();
        return backend->start(err);
    }

    // ---- notices and completion -------------------------------------------
    void append_notice(std::string_view text, bool failed = false) {
        transcript.append_notice(text, failed);
        if (view.auto_follow) {
            view.scroll_lines = 0;
        }
        dirty = true;
    }

    void scroll_to_bottom() {
        view.scroll_lines = 0;
        view.auto_follow = true;
        dirty = true;
    }

    std::vector<render::CompletionEntry> slash_entries(
        std::string_view typed) const {
        std::vector<render::CompletionEntry> out;
        for (const auto& spec : kLocalCommands) {
            if (starts_with_ci(spec.label, typed)) {
                out.push_back(render::CompletionEntry{
                    std::string(spec.label), std::string(spec.description), "local"});
            }
        }
        for (const auto& command : server_commands) {
            const std::string label = slash_label(command.name);
            if (starts_with_ci(label, typed)) {
                out.push_back(render::CompletionEntry{
                    label, core::sanitize_terminal_text(command.description), "server"});
            }
        }
        // Exact matches first: typing `/mode` must run `/mode`, not `/model`,
        // and Enter executes the selected row.
        if (!typed.empty()) {
            for (std::size_t i = 0; i < out.size(); ++i) {
                if (out[i].label == typed) {
                    if (i != 0) {
                        render::CompletionEntry exact = std::move(out[i]);
                        out.erase(out.begin() + static_cast<std::ptrdiff_t>(i));
                        out.insert(out.begin(), std::move(exact));
                    }
                    break;
                }
            }
        }
        return out;
    }

    static constexpr std::size_t kMaxFileIndex = 2000;

    void ensure_file_index() {
        if (file_index_ready) {
            return;
        }
        file_index_ready = true;
        file_index.clear();
        namespace fs = std::filesystem;
        const fs::path root = opts.cwd.empty() ? fs::path(".") : fs::path(opts.cwd);
        std::error_code ec;
        fs::recursive_directory_iterator it(
            root, fs::directory_options::skip_permission_denied, ec);
        if (ec) {
            return;
        }
        const fs::recursive_directory_iterator end;
        while (it != end && file_index.size() < kMaxFileIndex) {
            const fs::directory_entry entry = *it;
            const std::string name = entry.path().filename().string();
            std::error_code type_ec;
            if (entry.is_directory(type_ec)) {
                if (!type_ec &&
                    (name == ".git" || name == "build" || name == "node_modules" ||
                     name.rfind("build-", 0) == 0)) {
                    it.disable_recursion_pending();
                }
            } else if (!type_ec && entry.is_regular_file(type_ec)) {
                std::error_code rel_ec;
                const fs::path relative = fs::relative(entry.path(), root, rel_ec);
                if (!rel_ec) {
                    file_index.push_back(relative.generic_string());
                }
            }
            std::error_code increment_ec;
            it.increment(increment_ec);
            if (increment_ec) {
                break;
            }
        }
        std::sort(file_index.begin(), file_index.end());
    }

    void refresh_completion() {
        if (completion_dismissed || palette_open || picker.is_open() ||
            !pending_perms.empty() || awaiting_crash) {
            completion.clear();
            completion_kind = CompletionKind::none;
            return;
        }
        if (view.prompt_text.empty()) {
            completion.clear();
            completion_kind = CompletionKind::none;
            return;
        }

        const bool slash_candidate =
            view.prompt_text.front() == '/' &&
            view.prompt_text.find_first_of(" \t\n") == std::string::npos;
        if (slash_candidate) {
            completion_kind = CompletionKind::slash;
            completion.set_title("Commands");
            completion.set_hint(
                "\xE2\x86\x91\xE2\x86\x93 navigate   tab complete   "
                "\xE2\x86\xB5 run   esc close");
            completion.set_entries(slash_entries(view.prompt_text));
            dirty = true;
            return;
        }

        std::size_t end = std::min(view.prompt_cursor, view.prompt_text.size());
        std::size_t start = end;
        while (start > 0 &&
               std::isspace(static_cast<unsigned char>(view.prompt_text[start - 1])) == 0) {
            --start;
        }
        if (start >= end || view.prompt_text[start] != '@') {
            completion.clear();
            completion_kind = CompletionKind::none;
            return;
        }

        const std::string_view query(view.prompt_text.data() + start + 1, end - start - 1);
        ensure_file_index();
        const auto matches = render::rank_path_candidates(file_index, query, 8);
        std::vector<render::CompletionEntry> entries;
        entries.reserve(matches.size());
        for (const std::size_t index : matches) {
            entries.push_back(render::CompletionEntry{
                file_index[index], std::string(), "file"});
        }
        completion_kind = CompletionKind::file;
        completion.set_title("Files");
        completion.set_hint(
            "\xE2\x86\x91\xE2\x86\x93 navigate   tab/\xE2\x86\xB5 insert   esc close");
        completion.set_entries(std::move(entries));
        dirty = true;
    }

    void on_prompt_edited() {
        completion_dismissed = false;
        refresh_completion();
        dirty = true;
    }

    void complete_slash_entry() {
        const render::CompletionEntry* entry = completion.selected();
        if (entry == nullptr) {
            return;
        }
        view.prompt_text = entry->label + " ";
        view.prompt_cursor = view.prompt_text.size();
        completion.clear();
        completion_kind = CompletionKind::none;
        dirty = true;
    }

    void complete_file_entry() {
        const render::CompletionEntry* entry = completion.selected();
        if (entry == nullptr) {
            return;
        }
        std::size_t end = std::min(view.prompt_cursor, view.prompt_text.size());
        std::size_t start = end;
        while (start > 0 &&
               std::isspace(static_cast<unsigned char>(view.prompt_text[start - 1])) == 0) {
            --start;
        }
        if (start >= end || view.prompt_text[start] != '@') {
            return;
        }
        const std::string replacement = "@" + entry->label + " ";
        view.prompt_text.replace(start, end - start, replacement);
        view.prompt_cursor = start + replacement.size();
        completion.clear();
        completion_kind = CompletionKind::none;
        completion_dismissed = false;
        dirty = true;
    }

    // ---- zero-argument pickers --------------------------------------------
    void open_choice_picker(
        PickerKind kind,
        std::string title,
        std::vector<render::PickerOption> options,
        std::string current) {
        if (options.empty()) {
            append_notice("No options are available from the server.", true);
            return;
        }
        completion.clear();
        completion_kind = CompletionKind::none;
        picker.open(std::move(title), std::move(options), std::move(current));
        picker_kind = kind;
        view.composer_focused = false;
        dirty = true;
    }

    void open_model_picker() {
        std::vector<render::PickerOption> options;
        options.reserve(model_choices.size());
        for (const auto& model : model_choices) {
            options.push_back(render::PickerOption{model, model, {}});
        }
        open_choice_picker(PickerKind::model, "Select model", std::move(options),
                           view.model);
    }

    void open_effort_picker() {
        std::vector<render::PickerOption> options;
        for (const std::string_view level : {"low", "medium", "high", "xhigh"}) {
            options.push_back(render::PickerOption{
                std::string(level), std::string(level), {}});
        }
        open_choice_picker(PickerKind::effort, "Select reasoning effort",
                           std::move(options), view.effort);
    }

    void open_mode_picker() {
        std::vector<render::PickerOption> options;
        for (const render::TurnMode mode :
             {render::TurnMode::build, render::TurnMode::accept_edits,
              render::TurnMode::auto_mode, render::TurnMode::plan}) {
            options.push_back(render::PickerOption{
                std::string(render::mode_id(mode)), std::string(render::mode_label(mode)),
                {}});
        }
        open_choice_picker(PickerKind::mode, "Select execution mode",
                           std::move(options), std::string(render::mode_id(view.mode)));
    }

    void open_resume_picker() {
        if (resume_list_pending) {
            append_notice("Session list is already loading.");
            return;
        }
        if (!backend->request_session_list()) {
            append_notice("Session listing is not supported by this backend.", true);
            return;
        }
        resume_list_pending = true;
        append_notice("Loading sessions...");
    }

    void open_agent_picker() {
        std::vector<render::PickerOption> options;
        for (const auto& agent : agent_choices) {
            options.push_back(render::PickerOption{agent, agent, {}});
        }
        open_choice_picker(PickerKind::agent, "Select agent", std::move(options),
                           opts.agent);
    }

    void close_picker() {
        picker.close();
        picker_kind = PickerKind::none;
        view.composer_focused = pending_perms.empty() && !palette_open;
        dirty = true;
    }

    void apply_picker_selection() {
        const render::PickerOption* option = picker.selected();
        if (option == nullptr) {
            return;
        }
        const std::string value = option->value;
        const PickerKind kind = picker_kind;
        close_picker();
        switch (kind) {
            case PickerKind::model:
                view.model = value;
                opts.model = value;
                (void)backend->set_model(value);
                append_notice("Model set to " + value + ".");
                break;
            case PickerKind::effort:
                view.effort = value;
                opts.effort = value;
                (void)backend->set_effort(value);
                append_notice("Effort set to " + value + ".");
                break;
            case PickerKind::mode:
                view.mode = render::mode_from_id(value);
                opts.mode = value;
                (void)backend->set_mode(value);
                append_notice("Mode set to " + value + ".");
                break;
            case PickerKind::resume:
                resume_target = value;
                view.session_title.clear();
                restart_backend(false, value);
                break;
            case PickerKind::agent:
                opts.agent = value;
                view.submode = value;
                append_notice("Agent set to " + value + "; restarting session.");
                restart_backend(false);
                break;
            case PickerKind::none:
            default:
                break;
        }
    }

    void restart_backend(bool resume_latest, const std::string& session_id = {}) {
        backend->stop();
        pending_perms.clear();
        queued_prompts.clear();
        busy = false;
        has_session_init = false;
        replay_done = false;
        awaiting_crash = false;
        active_session_id.clear();
        last_usage = {};
        view.session_title.clear();
        view.busy = false;
        view.permission = nullptr;
        resume_list_pending = false;
        completion.clear();
        completion_kind = CompletionKind::none;
        picker.close();
        picker_kind = PickerKind::none;
        if (!session_id.empty()) {
            opts.resume_session_id = session_id;
            opts.continue_latest = false;
        } else if (resume_latest) {
            opts.resume_session_id.clear();
            opts.continue_latest = true;
            resume_target.clear();
        } else {
            opts.resume_session_id.clear();
            opts.continue_latest = false;
            resume_target.clear();
        }
        std::string err;
        if (!start_backend(err)) {
            append_notice("Failed to restart Antigravity: " + err, true);
            awaiting_crash = true;
        } else {
            append_notice(resume_latest || !session_id.empty()
                              ? "Resuming session..."
                              : "Started a new session.");
        }
        dirty = true;
    }

    // ---- palette ------------------------------------------------------------
    void rebuild_palette() {
        palette.clear_entries();
        for (const auto mode : {render::TurnMode::build, render::TurnMode::accept_edits,
                                render::TurnMode::auto_mode, render::TurnMode::plan}) {
            palette.add(render::PaletteEntry{
                std::string("Switch mode: ") + std::string(render::mode_label(mode)),
                std::string(render::mode_id(mode)),
                std::string("mode:") + std::string(render::mode_id(mode)),
                "Modes"});
        }
        for (const std::string_view effort : {"low", "medium", "high", "xhigh", "max"}) {
            palette.add(render::PaletteEntry{
                "Set effort: " + std::string(effort),
                {},
                "effort:" + std::string(effort),
                "Effort"});
        }
        for (const auto& model : model_choices) {
            palette.add(render::PaletteEntry{
                "Switch model: " + model, {}, "model:" + model, "Models"});
        }
        palette.add(render::PaletteEntry{"Resume last session", "session/list + session/load",
                                         "action:resume", "Session"});
        palette.add(render::PaletteEntry{"New session", "session/new", "action:new",
                                         "Session"});
        palette.add(render::PaletteEntry{"Compact conversation", "/compact",
                                         "action:compact", "Session"});
        palette.add(render::PaletteEntry{"Show token usage", "ACP telemetry",
                                         "action:usage", "Session"});
        palette.add(render::PaletteEntry{"Show context usage", "context window",
                                         "action:context", "Session"});
        palette.add(render::PaletteEntry{"Show workspace diff", "git diff --stat",
                                         "action:diff", "View"});
        palette.add(render::PaletteEntry{"List skills", ".agents/skills",
                                         "action:skills", "View"});
        palette.add(render::PaletteEntry{"Remote control: start", "agy remote-control start",
                                         "action:remote-start", "Remote"});
        palette.add(render::PaletteEntry{"Remote control: status", "agy remote-control status",
                                         "action:remote-status", "Remote"});
        palette.add(render::PaletteEntry{"Remote control: stop", "agy remote-control stop",
                                         "action:remote-stop", "Remote"});
        palette.add(render::PaletteEntry{"List MCP servers", "agy mcp list",
                                         "action:mcp", "Tools"});
        palette.add(render::PaletteEntry{"List plugins", "agy plugin list",
                                         "action:plugin", "Tools"});
        palette.add(render::PaletteEntry{"Toggle sidebar", "ctrl+b", "action:sidebar",
                                         "View"});
        palette.add(render::PaletteEntry{"Expand latest activity", "ctrl+o",
                                         "action:expand", "View"});
        palette.add(render::PaletteEntry{"Copy last response", "OSC 52",
                                         "action:copy", "View"});
        palette.add(render::PaletteEntry{"View logs", {}, "action:logs", "View"});
        palette.add(render::PaletteEntry{"Quit", "ctrl+c ctrl+c", "action:quit", "App"});
    }

    std::vector<std::string> model_choices;

    void open_palette() {
        rebuild_palette();
        palette.open();
        palette_open = true;
        completion.clear();
        completion_kind = CompletionKind::none;
        view.composer_focused = false;
        dirty = true;
    }

    void close_palette() {
        palette.close();
        palette_open = false;
        view.composer_focused = pending_perms.empty();
        refresh_completion();
        dirty = true;
    }

    // ---- transcript helpers -------------------------------------------------
    void remember_usage(const core::UsageInfo& usage) {
        last_usage = usage;
        if (usage.context_used > 0) {
            view.context_used = static_cast<std::size_t>(usage.context_used);
        }
        if (usage.context_size > 0) {
            view.context_size = static_cast<std::size_t>(usage.context_size);
        }
    }

    void handle_ui_event(const core::UiEvent& ev) {
        dirty = true;
        if (std::holds_alternative<core::SessionInit>(ev)) {
            const auto& init = std::get<core::SessionInit>(ev);
            has_session_init = true;
            active_session_id = init.session_id;
            if (!init.model.empty()) {
                view.model = init.model;
            }
            if (!init.mode.empty()) {
                view.mode = render::mode_from_id(init.mode);
            }
            model_choices = init.available_models;
            view.tier = init.tier;
            if (!init.agent_name.empty() && view.submode.empty()) {
                view.submode = init.agent_name;
            }
            rebuild_palette();
            if (!resume_target.empty() && !init.session_id.empty()) {
                append_notice("Resumed session " + resume_target + ".");
                resume_target.clear();
            }
            sync_terminal_title();
            refresh_completion();
            start_remote_control_if_requested();
            if (!initial_prompt_sent && !opts.initial_prompt.empty() &&
                opts.replay_path.empty()) {
                initial_prompt_sent = true;
                send_prompt(opts.initial_prompt);
            }
            return;
        }
        if (std::holds_alternative<core::SessionInfoUpdate>(ev)) {
            const auto& info = std::get<core::SessionInfoUpdate>(ev);
            if (!info.title.empty()) {
                view.session_title = core::sanitize_terminal_text(info.title);
                sync_terminal_title();
                dirty = true;
            }
            return;
        }
        if (std::holds_alternative<core::AvailableCommandsUpdate>(ev)) {
            server_commands.clear();
            for (const auto& command :
                 std::get<core::AvailableCommandsUpdate>(ev).commands) {
                core::ServerCommand sanitized;
                sanitized.name = core::sanitize_terminal_text(command.name);
                sanitized.description =
                    core::sanitize_terminal_text(command.description);
                if (!sanitized.name.empty()) {
                    server_commands.push_back(std::move(sanitized));
                }
            }
            refresh_completion();
            return;
        }
        if (std::holds_alternative<core::SessionListUpdate>(ev)) {
            const bool requested = resume_list_pending;
            resume_list_pending = false;
            if (!requested) {
                return;
            }
            const auto& sessions = std::get<core::SessionListUpdate>(ev).sessions;
            if (sessions.empty()) {
                append_notice("No resumable sessions found.", true);
                return;
            }
            std::vector<render::PickerOption> options;
            options.reserve(sessions.size());
            for (const auto& session : sessions) {
                if (session.session_id.empty()) {
                    continue;
                }
                options.push_back(render::PickerOption{
                    session.session_id,
                    session.title.empty() ? session.session_id : session.title,
                    session.session_id});
            }
            open_choice_picker(PickerKind::resume, "Resume session",
                               std::move(options), active_session_id);
            return;
        }
        if (std::holds_alternative<core::UserPrompt>(ev)) {
            const auto& p = std::get<core::UserPrompt>(ev);
            transcript.append_user(p.text);
            view.scroll_lines = 0;
            view.auto_follow = true;
            if (!busy) {
                busy = true;
                view.busy = true;
                turn_start = Clock::now();
                last_spinner = turn_start;
                turn_mode = view.mode;
                turn_model = view.model;
            }
            return;
        }
        if (std::holds_alternative<core::ThoughtDelta>(ev)) {
            transcript.begin_thought();
            transcript.append_thought_delta(std::get<core::ThoughtDelta>(ev).text);
            return;
        }
        if (std::holds_alternative<core::TextDelta>(ev)) {
            transcript.append_assistant_delta(std::get<core::TextDelta>(ev).text);
            return;
        }
        if (std::holds_alternative<core::ToolStart>(ev)) {
            transcript.add_tool_start(std::get<core::ToolStart>(ev));
            return;
        }
        if (std::holds_alternative<core::ToolUpdate>(ev)) {
            return;
        }
        if (std::holds_alternative<core::ToolDone>(ev)) {
            transcript.add_tool_done(std::get<core::ToolDone>(ev));
            return;
        }
        if (std::holds_alternative<core::UsageUpdate>(ev)) {
            remember_usage(std::get<core::UsageUpdate>(ev).usage);
            return;
        }
        if (std::holds_alternative<core::TurnComplete>(ev)) {
            const auto& tc = std::get<core::TurnComplete>(ev);
            const double elapsed =
                std::chrono::duration<double>(Clock::now() - turn_start).count();
            core::UsageInfo usage = tc.usage.value_or(last_usage);
            if (tc.usage.has_value()) {
                remember_usage(*tc.usage);
            }
            if (tc.stop_reason != "cancelled" && tc.final) {
                transcript.append_turn_footer(
                    turn_mode,
                    tc.model.empty() ? turn_model : tc.model,
                    elapsed,
                    usage);
            }
            if (!tc.error_message.empty()) {
                append_notice(tc.error_message, true);
            }
            if (!tc.final) {
                dirty = true;
                return;
            }
            busy = false;
            view.busy = false;
            view.scroll_lines = 0;
            view.auto_follow = true;
            if (!queued_prompts.empty()) {
                const std::string next = queued_prompts.front();
                queued_prompts.pop_front();
                send_prompt(next);
            }
            return;
        }
        if (std::holds_alternative<core::PermissionRequest>(ev)) {
            if (!opts.replay_path.empty()) {
                return;
            }
            view.composer_focused = false;
            const auto& req = std::get<core::PermissionRequest>(ev);
            if (stdin_closed) {
                backend->send_permission_reply(req.rpc_id, std::nullopt);
                append_notice("Cancelled permission (stdin closed).", true);
                return;
            }
            if (pending_perms.empty()) {
                permission_expanded = false;
            }
            pending_perms.push_back(req);
            view.permission = &pending_perms.front();
            view.permission_expanded = false;
            return;
        }
        if (std::holds_alternative<core::AuthRequired>(ev)) {
            append_notice(std::get<core::AuthRequired>(ev).message, true);
            exit_requested = true;
            exit_code = 2;
            return;
        }
        if (std::holds_alternative<core::AuthLogoutResult>(ev)) {
            const auto& result = std::get<core::AuthLogoutResult>(ev);
            append_notice(result.message, !result.ok);
            return;
        }
        if (std::holds_alternative<core::ProtocolWarning>(ev)) {
            append_notice(std::get<core::ProtocolWarning>(ev).message);
            return;
        }
        if (std::holds_alternative<core::SessionError>(ev)) {
            append_notice(std::get<core::SessionError>(ev).message, true);
            if (!has_session_init && opts.replay_path.empty()) {
                exit_requested = true;
                exit_code = 1;
            }
            return;
        }
        if (std::holds_alternative<core::BackendExited>(ev)) {
            const auto& be = std::get<core::BackendExited>(ev);
            busy = false;
            view.busy = false;
            pending_perms.clear();
            view.permission = nullptr;
            if (!opts.replay_path.empty()) {
                replay_done = true;
                return;
            }
            if (exit_requested) {
                return;
            }
            append_notice(
                "Antigravity backend exited (code " + std::to_string(be.exit_code) +
                    (be.signal_num != 0
                         ? ", signal " + std::to_string(be.signal_num)
                         : std::string()) +
                    ").",
                true);
            const auto errs = store.last_stderr_lines(6);
            if (!errs.empty()) {
                std::string joined;
                for (const auto& line : errs) {
                    if (!joined.empty()) {
                        joined.push_back('\n');
                    }
                    joined.append(line);
                }
                append_notice(joined);
            }
            awaiting_crash = true;
            view.composer_focused = false;
            append_notice("[r] Restart & resume  [q] Quit");
            return;
        }
    }

    // ---- prompt/editing -----------------------------------------------------
    void insert_text(std::string_view text) {
        if (view.prompt_cursor > view.prompt_text.size()) {
            view.prompt_cursor = view.prompt_text.size();
        }
        view.prompt_text.insert(view.prompt_cursor, text);
        view.prompt_cursor += text.size();
        on_prompt_edited();
    }

    void delete_backward() {
        if (view.prompt_cursor == 0) {
            return;
        }
        const std::size_t start = prev_codepoint(view.prompt_text, view.prompt_cursor);
        view.prompt_text.erase(start, view.prompt_cursor - start);
        view.prompt_cursor = start;
        on_prompt_edited();
    }

    void delete_forward() {
        if (view.prompt_cursor >= view.prompt_text.size()) {
            return;
        }
        const std::size_t end = next_codepoint(view.prompt_text, view.prompt_cursor);
        view.prompt_text.erase(view.prompt_cursor, end - view.prompt_cursor);
        on_prompt_edited();
    }

    std::size_t composer_width() const {
        const std::size_t cols = screen.cols();
        const std::size_t sidebar = view.sidebar_enabled &&
                                            render::sidebar_auto_visible(cols)
                                        ? render::sidebar_width(cols, true)
                                        : 0;
        const std::size_t left = cols - sidebar;
        return left > 4 ? left - 4 : 1;
    }

    void move_home() {
        const std::size_t nl = view.prompt_text.rfind('\n');
        view.prompt_cursor = (nl == std::string::npos) ? 0 : nl + 1;
        dirty = true;
    }

    void move_end() {
        const std::size_t nl = view.prompt_text.find('\n', view.prompt_cursor);
        view.prompt_cursor = (nl == std::string::npos) ? view.prompt_text.size() : nl;
        dirty = true;
    }

    void move_vertical(int direction) {
        const render::ComposerLayout layout =
            render::layout_composer(view.prompt_text, view.prompt_cursor, composer_width());
        if (layout.lines.empty()) {
            return;
        }
        std::size_t line = 0;
        for (std::size_t i = 0; i < layout.lines.size(); ++i) {
            if (layout.lines[i].start_byte <= view.prompt_cursor) {
                line = i;
            } else {
                break;
            }
        }
        if (direction < 0 && line == 0) {
            return;
        }
        if (direction > 0 && line + 1 >= layout.lines.size()) {
            return;
        }
        const std::size_t target = direction > 0 ? line + 1 : line - 1;
        const auto& target_line = layout.lines[target];
        std::size_t remaining = layout.cursor_col;
        std::size_t offset = 0;
        while (offset < target_line.text.size() && remaining > 0) {
            std::size_t probe = offset;
            (void)core::decode_utf8(target_line.text, probe);
            if (probe <= offset) {
                break;
            }
            offset = probe;
            --remaining;
        }
        view.prompt_cursor = target_line.start_byte + offset;
        dirty = true;
    }

    // ---- actions ------------------------------------------------------------
    void submit_prompt(std::string text) {
        text = trim_ascii(text);
        if (text.empty()) {
            return;
        }
        view.prompt_text.clear();
        view.prompt_cursor = 0;
        completion.clear();
        completion_kind = CompletionKind::none;
        completion_dismissed = false;
        if (text.front() == '!') {
            run_local_shell(trim_ascii(std::string_view(text).substr(1)));
            return;
        }
        if (text.front() == '/') {
            if (run_slash_command(text)) {
                return;
            }
        }
        send_prompt(text);
    }

    std::vector<core::PromptResource> collect_prompt_resources(std::string_view text) const {
        std::vector<core::PromptResource> resources;
        std::size_t pos = 0;
        while (pos < text.size() && resources.size() < 8) {
            if (text[pos] != '@') {
                ++pos;
                continue;
            }
            if (pos > 0 && !std::isspace(static_cast<unsigned char>(text[pos - 1]))) {
                ++pos;
                continue;
            }
            std::size_t end = pos + 1;
            while (end < text.size() &&
                   std::isspace(static_cast<unsigned char>(text[end])) == 0) {
                ++end;
            }
            if (end == pos + 1) {
                ++pos;
                continue;
            }
            std::string reference(text.substr(pos + 1, end - pos - 1));
            const std::size_t colon = reference.find(':');
            if (colon != std::string::npos) {
                reference = reference.substr(0, colon);
            }
            std::error_code ec;
            std::filesystem::path candidate(reference);
            if (candidate.is_relative()) {
                candidate = std::filesystem::path(opts.cwd) / candidate;
            }
            candidate = std::filesystem::weakly_canonical(candidate, ec);
            if (!ec && std::filesystem::is_regular_file(candidate, ec)) {
                std::error_code size_ec;
                const auto size = std::filesystem::file_size(candidate, size_ec);
                if (!size_ec && size <= 256U * 1024U) {
                    std::ifstream ifs(candidate, std::ios::binary);
                    if (ifs.is_open()) {
                        std::ostringstream buffer;
                        buffer << ifs.rdbuf();
                        core::PromptResource resource;
                        resource.uri = "file://" + candidate.string();
                        resource.mime_type = "text/plain";
                        resource.text = buffer.str();
                        resources.push_back(std::move(resource));
                    }
                }
            }
            pos = end;
        }
        return resources;
    }

    void send_prompt(const std::string& text) {
        const bool steering = busy;
        transcript.append_user(text);
        if (steering) {
            transcript.append_notice("\xE2\x86\xB3 Steering turn\xE2\x80\xA6");
        }
        view.scroll_lines = 0;
        view.auto_follow = true;
        if (!busy) {
            turn_start = Clock::now();
            last_spinner = turn_start;
            turn_mode = view.mode;
            turn_model = view.model;
        }
        busy = true;
        view.busy = true;
        const auto resources = collect_prompt_resources(text);
        backend->send_prompt_with_resources(text, resources);
        dirty = true;
    }

    void run_local_shell(const std::string& command) {
        if (command.empty()) {
            return;
        }
        int status = 0;
        const std::string output = run_capture(command + " 2>&1", &status);
        std::string body = "$ " + command;
        const std::string cleaned = core::sanitize_terminal_text(output);
        if (!cleaned.empty()) {
            body.push_back('\n');
            body.append(cleaned);
        }
        append_notice(body, status != 0);
    }

    transport::CommandCaptureResult run_agy_args(
        std::vector<std::string> args,
        int timeout_ms = 5000) const {
        transport::SpawnOptions spawn;
        spawn.executable = opts.agy_bin;
        spawn.cwd = opts.cwd;
        spawn.args = std::move(args);
        return transport::run_command_capture(spawn, timeout_ms);
    }

    static std::string combined_output(
        const transport::CommandCaptureResult& result) {
        std::string out = result.stdout_data;
        if (!result.stderr_data.empty()) {
            if (!out.empty() && out.back() != '\n') {
                out.push_back('\n');
            }
            out.append(result.stderr_data);
        }
        return out;
    }

    void run_bridged(std::vector<std::string> args, std::string_view label) {
        const transport::CommandCaptureResult result = run_agy_args(std::move(args));
        std::string body(label);
        if (result.timed_out) {
            body.append(" timed out after 5 seconds.");
            append_notice(body, true);
            return;
        }
        if (!result.spawned) {
            body.append(" failed: ");
            body.append(result.error.empty() ? "could not spawn agy" : result.error);
            append_notice(body, true);
            return;
        }
        const std::string cleaned =
            core::sanitize_terminal_text(combined_output(result));
        body.push_back('\n');
        body.append(cleaned.empty() ? "(no output)" : cleaned);
        append_notice(body, result.exit_code != 0);
    }

    void sync_terminal_title() {
        if (::isatty(STDOUT_FILENO) != 1) {
            return;
        }
        write_all(STDOUT_FILENO, core::make_osc_title(view.session_title));
    }

    void refresh_remote_status(bool announce) {
        const transport::CommandCaptureResult result =
            run_agy_args({"remote-control", "status"});
        const std::string output = combined_output(result);
        bool active = false;
        std::string instance;
        std::istringstream stream(output);
        std::string line;
        while (std::getline(stream, line)) {
            const std::string cleaned = trim_ascii(line);
            if (starts_with_ci(cleaned, "Daemon status:")) {
                const std::string value = trim_ascii(cleaned.substr(14));
                active = value == "active";
            } else if (starts_with_ci(cleaned, "Instance name:")) {
                instance = trim_ascii(cleaned.substr(14));
                if (starts_with_ci(instance, "not assigned")) {
                    instance.clear();
                }
            }
        }
        view.remote_control_active = active;
        view.remote_instance = instance;
        if (announce) {
            append_notice(core::sanitize_terminal_text(output), !result.spawned);
        } else {
            dirty = true;
        }
    }

    void start_remote_control_if_requested() {
        if (!opts.remote_control || remote_start_attempted) {
            return;
        }
        remote_start_attempted = true;
        const transport::CommandCaptureResult result =
            run_agy_args({"remote-control", "start"});
        if (result.timed_out || !result.spawned || result.exit_code != 0) {
            view.remote_control_active = false;
            append_notice("Remote control failed to start: " +
                              core::sanitize_terminal_text(combined_output(result)),
                          true);
            return;
        }
        refresh_remote_status(false);
        view.remote_control_active = true;
        append_notice("Remote control daemon started.");
    }

    void show_usage() {
        std::ostringstream out;
        out << "Usage telemetry\n";
        out << "  Tier: " << (view.tier.empty() ? "(unknown)" : view.tier) << '\n';
        const auto& usage = last_usage;
        if (usage.total_tokens == 0 && usage.input_tokens == 0 &&
            usage.output_tokens == 0 && !usage.has_context_usage &&
            !usage.has_token_breakdown) {
            out << "  No token telemetry received yet; send a prompt first.";
            append_notice(core::sanitize_terminal_text(out.str()));
            return;
        }
        if (usage.has_token_breakdown || usage.total_tokens > 0) {
            out << "  Input tokens:    " << usage.input_tokens << '\n';
            out << "  Output tokens:   " << usage.output_tokens << '\n';
            out << "  Thinking tokens: " << usage.thinking_tokens << '\n';
            out << "  Cache read:      " << usage.cache_read_tokens << '\n';
            out << "  Total tokens:    "
                << (usage.total_tokens > 0
                        ? usage.total_tokens
                        : usage.input_tokens + usage.output_tokens +
                              usage.thinking_tokens)
                << '\n';
        }
        if (usage.context_size > 0) {
            out << "  Context:         " << usage.context_used << " / "
                << usage.context_size << " ("
                << render::usage_percent(
                       static_cast<std::size_t>(usage.context_used),
                       static_cast<std::size_t>(usage.context_size))
                << "%)\n";
        } else if (view.context_size > 0) {
            out << "  Context:         " << view.context_used << " / "
                << view.context_size << " ("
                << render::usage_percent(view.context_used, view.context_size)
                << "%)\n";
        }
        if (usage.cost_amount > 0.0) {
            out << "  Cost:            " << usage.cost_amount << ' '
                << usage.cost_currency << '\n';
        }
        append_notice(core::sanitize_terminal_text(out.str()));
    }

    void show_context() {
        std::ostringstream out;
        out << "Context window\n";
        out << "  Used:  " << render::format_comma_tokens(view.context_used) << " tokens\n";
        out << "  Size:  "
            << (view.context_size == 0
                    ? std::string("(not reported)")
                    : render::format_comma_tokens(view.context_size) + " tokens")
            << '\n';
        out << "  Fill:  " << render::usage_percent(view.context_used, view.context_size)
            << "%\n";
        if (!view.tier.empty()) {
            out << "  Tier:  " << view.tier << '\n';
        }
        append_notice(core::sanitize_terminal_text(out.str()));
    }

    void show_permissions() {
        std::ostringstream out;
        out << "Permissions\n";
        out << "  Auto-approve: "
            << (opts.dangerously_skip_permissions ? "on" : "off (ask in the TUI)") << '\n';
        out << "  Pending requests: " << pending_perms.size() << '\n';
        out << "  Workspace: " << opts.cwd << '\n';
        for (const auto& dir : opts.add_dirs) {
            out << "  Extra dir: " << dir << '\n';
        }
        out << "  Use '/permissions allow-all on|off' to change auto-approve.";
        append_notice(core::sanitize_terminal_text(out.str()));
    }

    void list_skills() {
        namespace fs = std::filesystem;
        std::vector<std::string> roots;
        roots.push_back((fs::path(opts.cwd) / ".agents" / "skills").string());
        const char* home = std::getenv("HOME");
        if (home != nullptr && home[0] != '\0') {
            roots.push_back((fs::path(home) / ".agents" / "skills").string());
        }
        std::vector<std::string> skills;
        for (const auto& root : roots) {
            std::error_code ec;
            fs::directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
            if (ec) {
                continue;
            }
            for (const auto& entry : it) {
                std::error_code type_ec;
                if (!entry.is_directory(type_ec)) {
                    continue;
                }
                const fs::path skill_file = entry.path() / "SKILL.md";
                if (!fs::exists(skill_file)) {
                    continue;
                }
                std::string name = entry.path().filename().string();
                std::ifstream ifs(skill_file);
                std::string line;
                while (std::getline(ifs, line)) {
                    const std::string cleaned = trim_ascii(line);
                    if (cleaned.rfind("# ", 0) == 0) {
                        name = cleaned.substr(2) + " (" + name + ")";
                        break;
                    }
                }
                skills.push_back(std::move(name));
            }
        }
        std::sort(skills.begin(), skills.end());
        if (skills.empty()) {
            append_notice("No workspace skills found under .agents/skills.");
            return;
        }
        std::string body = "Skills (" + std::to_string(skills.size()) + ")\n";
        for (const auto& skill : skills) {
            body.append("  ");
            body.append(skill);
            body.push_back('\n');
        }
        append_notice(core::sanitize_terminal_text(body));
    }

    void show_diff() {
        const std::string inside = trim_ascii(run_capture(
            "git -C " + shell_quote(opts.cwd) +
            " rev-parse --is-inside-work-tree 2>/dev/null"));
        if (inside != "true") {
            append_notice("Workspace diff\n  (not a git repository)");
            return;
        }
        const std::string stat = run_capture(
            "git -C " + shell_quote(opts.cwd) + " diff --stat 2>&1");
        std::string body = "Workspace diff\n";
        const std::string cleaned = trim_ascii(stat);
        body.append(cleaned.empty() ? "  (no unstaged changes)" : cleaned);
        const std::string staged = run_capture(
            "git -C " + shell_quote(opts.cwd) + " diff --cached --stat 2>&1");
        const std::string staged_clean = trim_ascii(staged);
        if (!staged_clean.empty() && staged_clean.find("not a git repository") == std::string::npos) {
            body.append("\nStaged\n");
            body.append(staged_clean);
        }
        append_notice(core::sanitize_terminal_text(body));
    }

    void code_search(const std::string& query) {
        if (query.empty()) {
            append_notice("Usage: /codesearch <query>", true);
            return;
        }
        transport::SpawnOptions spawn;
        spawn.executable = "rg";
        spawn.cwd = opts.cwd;
        spawn.args = {"-n", "--max-count", "50", "--no-heading", "--color", "never",
                      query, "."};
        const transport::CommandCaptureResult result =
            transport::run_command_capture(spawn, 5000);
        if (result.spawned && !result.timed_out &&
            (result.exit_code == 0 || result.exit_code == 1)) {
            const std::string cleaned = core::sanitize_terminal_text(result.stdout_data);
            append_notice(cleaned.empty() ? "No matches." : cleaned);
            return;
        }
        // Filesystem fallback: scan the indexed workspace files directly.
        ensure_file_index();
        std::string out;
        std::size_t matches = 0;
        for (const auto& relative : file_index) {
            if (matches >= 50) {
                break;
            }
            std::ifstream ifs(std::filesystem::path(opts.cwd) / relative, std::ios::binary);
            if (!ifs.is_open()) {
                continue;
            }
            std::string line;
            std::size_t line_no = 0;
            while (std::getline(ifs, line) && matches < 50) {
                ++line_no;
                if (line.find(query) != std::string::npos) {
                    out.append(relative + ":" + std::to_string(line_no) + ":" + line + "\n");
                    ++matches;
                }
                if (line_no > 5000) {
                    break;
                }
            }
        }
        append_notice(out.empty() ? "No matches." : core::sanitize_terminal_text(out));
    }

    void run_btw(const std::string& query) {
        if (query.empty()) {
            append_notice("Usage: /btw <question>", true);
            return;
        }
        transport::BackendOptions side_opts;
        side_opts.agy_bin = opts.agy_bin;
        side_opts.cwd = opts.cwd;
        side_opts.model = view.model;
        side_opts.effort = view.effort;
        side_opts.mode = opts.mode.empty() ? std::string() : opts.mode;
        side_opts.agent = opts.agent;
        side_opts.sandbox = opts.sandbox;
        side_opts.add_dirs = opts.add_dirs;
        side_opts.disable_telemetry = opts.disable_telemetry;

        transport::AcpBackend side(std::move(side_opts));
        std::string err;
        if (!side.start(err)) {
            append_notice("Side session failed to start: " + err, true);
            return;
        }
        (void)side.send_prompt(query);

        std::string answer;
        std::string failure;
        bool done = false;
        auto emit = [&](const core::UiEvent& ev) {
            if (std::holds_alternative<core::TextDelta>(ev)) {
                answer.append(std::get<core::TextDelta>(ev).text);
            } else if (std::holds_alternative<core::PermissionRequest>(ev)) {
                const auto& req = std::get<core::PermissionRequest>(ev);
                (void)side.send_permission_reply(req.rpc_id, std::nullopt);
            } else if (std::holds_alternative<core::TurnComplete>(ev)) {
                const auto& tc = std::get<core::TurnComplete>(ev);
                if (!tc.error_message.empty()) {
                    failure = tc.error_message;
                }
                done = true;
            } else if (std::holds_alternative<core::AuthRequired>(ev)) {
                failure = std::get<core::AuthRequired>(ev).message;
                done = true;
            } else if (std::holds_alternative<core::SessionError>(ev)) {
                failure = std::get<core::SessionError>(ev).message;
                done = true;
            }
        };

        const auto deadline = Clock::now() + std::chrono::seconds(60);
        while (!done && Clock::now() < deadline) {
            std::vector<pollfd> fds;
            for (const int fd : side.poll_read_fds()) {
                if (fd >= 0) {
                    fds.push_back({fd, POLLIN, 0});
                }
            }
            const int write_fd = side.poll_write_fd();
            if (write_fd >= 0) {
                fds.push_back({write_fd, POLLOUT, 0});
            }
            const int rc = ::poll(
                fds.empty() ? nullptr : fds.data(),
                static_cast<nfds_t>(fds.size()),
                50);
            if (rc > 0) {
                for (const auto& pfd : fds) {
                    if (pfd.revents != 0) {
                        side.on_fd_ready(
                            pfd.fd, pfd.revents, emit, [](std::string_view) {});
                    }
                }
            }
            side.tick(emit);
        }
        if (!done) {
            (void)side.cancel_turn();
            failure = "Side question timed out after 60 seconds.";
        }
        side.stop();

        if (!failure.empty()) {
            append_notice("btw: " + failure, true);
            return;
        }
        std::string body = "btw \xE2\x86\x92 ";
        body.append(trim_ascii(answer));
        append_notice(core::sanitize_terminal_text(body));
    }

    void open_config_command(const std::string& arg) {
        const std::string path = config::default_config_path();
        if (arg.empty()) {
            append_notice("Config (" + path + ")\n" + config::format_config(opts.config));
            return;
        }
        std::istringstream iss(arg);
        std::string action;
        iss >> action;
        if (action != "set") {
            append_notice("Usage: /config | /config set <key> <value>", true);
            return;
        }
        std::string key;
        std::string value;
        iss >> key;
        std::getline(iss, value);
        value = trim_ascii(value);
        if (key.empty() || value.empty()) {
            append_notice("Usage: /config set <key> <value>", true);
            return;
        }
        std::string error;
        if (!config::save_config_key(path, key, value, error)) {
            append_notice("Config update failed: " + error, true);
            return;
        }
        if (key == "theme") {
            opts.config.theme = value;
        } else if (key == "max_preview_lines") {
            opts.config.max_preview_lines = std::atoi(value.c_str());
        } else if (key == "collapse_thinking") {
            opts.config.collapse_thinking = value == "true";
        } else if (key == "default_model") {
            opts.config.default_model = value;
        } else if (key == "default_effort") {
            opts.config.default_effort = value;
        } else if (key == "notify_on_complete") {
            opts.config.notify_on_complete = value == "true";
        } else if (key == "notify_threshold_sec") {
            opts.config.notify_threshold_sec = std::atoi(value.c_str());
        }
        append_notice("Saved " + key + " = " + value + " to " + path + ".");
    }

    void copy_last_response() {
        const render::TranscriptBlock* block = transcript.latest_assistant();
        if (block == nullptr || block->text.empty()) {
            append_notice("No assistant response to copy.");
            return;
        }
        const std::string payload = "\x1b]52;c;" + base64_encode(block->text) + "\x07";
        write_all(STDOUT_FILENO, payload);
        append_notice("Copied last response to the clipboard.");
    }

    void show_logs() {
        const auto lines = store.last_stderr_lines(20);
        if (lines.empty()) {
            append_notice("No backend log lines captured.");
            return;
        }
        std::string joined = "Backend logs:";
        for (const auto& line : lines) {
            joined.push_back('\n');
            joined.append(line);
        }
        append_notice(joined);
    }

    static std::vector<std::string> split_words(std::string_view text) {
        std::vector<std::string> out;
        std::istringstream iss{std::string(text)};
        std::string token;
        while (iss >> token) {
            out.push_back(std::move(token));
        }
        return out;
    }

    void remote_control_command(const std::string& arg) {
        std::vector<std::string> tokens = split_words(arg);
        std::string sub = "status";
        if (!tokens.empty()) {
            const std::string& first = tokens.front();
            if (first == "start" || first == "status" || first == "stop") {
                sub = first;
                tokens.erase(tokens.begin());
            } else if (first.rfind("--", 0) == 0) {
                sub = "start";
            } else {
                append_notice(
                    "Usage: /remote-control [start [--name N] [--session ID] | status | stop]",
                    true);
                return;
            }
        }
        std::vector<std::string> args{"remote-control", sub};
        for (auto& token : tokens) {
            args.push_back(std::move(token));
        }
        run_bridged(std::move(args), "agy remote-control " + sub);
        refresh_remote_status(false);
    }

    void mcp_command(const std::string& arg) {
        std::vector<std::string> args{"mcp"};
        const auto tokens = split_words(arg);
        if (tokens.empty()) {
            args.push_back("list");
        } else {
            for (const auto& token : tokens) {
                args.push_back(token);
            }
        }
        run_bridged(std::move(args), "agy mcp");
    }

    void plugin_command(const std::string& arg) {
        std::vector<std::string> args{"plugin"};
        const auto tokens = split_words(arg);
        if (tokens.empty()) {
            args.push_back("list");
        } else {
            for (const auto& token : tokens) {
                args.push_back(token);
            }
        }
        run_bridged(std::move(args), "agy plugin");
    }

    void list_models() {
        const transport::CommandCaptureResult result = run_agy_args({"models"});
        const std::string output = combined_output(result);
        std::vector<std::string> models;
        std::istringstream stream(output);
        std::string line;
        while (std::getline(stream, line)) {
            const std::string cleaned = trim_ascii(line);
            if (cleaned.empty()) {
                continue;
            }
            std::string slug = cleaned;
            const std::size_t tab = cleaned.find('\t');
            if (tab != std::string::npos) {
                slug = cleaned.substr(0, tab);
            } else {
                const std::size_t space = cleaned.find(' ');
                if (space != std::string::npos) {
                    slug = cleaned.substr(0, space);
                }
            }
            if (slug.empty() || starts_with_ci(slug, "model")) {
                continue;
            }
            if (std::find(models.begin(), models.end(), slug) == models.end()) {
                models.push_back(std::move(slug));
            }
        }
        if (!models.empty()) {
            model_choices = models;
            rebuild_palette();
        }
        std::string body = "agy models";
        if (result.timed_out) {
            body.append(" timed out after 5 seconds.");
            append_notice(body, true);
            return;
        }
        if (!result.spawned) {
            append_notice(body + " failed: " + result.error, true);
            return;
        }
        body.push_back('\n');
        body.append(core::sanitize_terminal_text(output));
        append_notice(body, result.exit_code != 0);
    }

    void conversations_command(const std::string& arg) {
        std::vector<std::string> args{"conversations"};
        const auto tokens = split_words(arg);
        if (tokens.empty()) {
            args.push_back("list");
        } else {
            for (const auto& token : tokens) {
                args.push_back(token);
            }
        }
        run_bridged(std::move(args), "agy conversations");
    }

    void changelog_command(const std::string& arg) {
        std::vector<std::string> args{"changelog"};
        for (auto& token : split_words(arg)) {
            args.push_back(std::move(token));
        }
        run_bridged(std::move(args), "agy changelog");
    }

    void interactive_login() {
        leave_screen();
        if (term_guard_ != nullptr) {
            term_guard_->restore();
        }
        const std::string command = shell_quote(opts.agy_bin) + " acp --login";
        const int status = std::system(command.c_str());
        if (term_guard_ != nullptr) {
            (void)term_guard_->enable_raw();
        }
        enter_screen();
        const bool ok = status == 0;
        append_notice(ok ? "Logged in successfully." : "Login failed; run 'agy acp --login'.",
                      !ok);
        if (ok) {
            const std::string resume = active_session_id;
            restart_backend(!resume.empty(), resume);
        }
    }

    void logout_command() {
        if (!backend->request_auth_logout()) {
            append_notice("Logout is not supported by this backend or session.", true);
            return;
        }
        append_notice("Requesting logout...");
    }

    void title_command(const std::string& arg) {
        if (arg.empty()) {
            append_notice("Session title: " +
                          (view.session_title.empty() ? std::string("(unnamed)")
                                                      : view.session_title));
            return;
        }
        view.session_title = core::sanitize_terminal_text(arg);
        sync_terminal_title();
        append_notice("Session title set to " + view.session_title + ".");
    }

    void add_dir_command(const std::string& arg) {
        if (arg.empty()) {
            append_notice("Usage: /add-dir <path>", true);
            return;
        }
        std::error_code ec;
        const std::filesystem::path path =
            std::filesystem::weakly_canonical(std::filesystem::path(arg), ec);
        if (ec || !std::filesystem::is_directory(path, ec)) {
            append_notice("Not a directory: " + arg, true);
            return;
        }
        const std::string dir = path.string();
        if (std::find(opts.add_dirs.begin(), opts.add_dirs.end(), dir) ==
            opts.add_dirs.end()) {
            opts.add_dirs.push_back(dir);
        }
        (void)backend->add_directory(dir);
        append_notice("Added workspace directory " + dir + ".");
    }

    void permissions_command(const std::string& arg) {
        const auto tokens = split_words(arg);
        if (tokens.size() == 2 && tokens[0] == "allow-all") {
            if (tokens[1] == "on") {
                opts.dangerously_skip_permissions = true;
                append_notice("Auto-approve enabled for the next session restart.");
            } else if (tokens[1] == "off") {
                opts.dangerously_skip_permissions = false;
                append_notice("Auto-approve disabled for the next session restart.");
            } else {
                append_notice("Usage: /permissions allow-all on|off", true);
            }
            return;
        }
        show_permissions();
    }

    void show_help() {
        std::vector<std::pair<std::string, std::string>> shortcuts{
            {"ctrl+p", "Open the command palette"},
            {"ctrl+b", "Toggle the sidebar"},
            {"ctrl+o", "Expand the latest activity"},
            {"shift+tab", "Cycle the execution mode"},
            {"pgup/pgdn", "Scroll the transcript"},
            {"alt+g", "Jump to the latest output"},
            {"ctrl+c", "Clear the prompt, or press twice to quit"},
            {"ctrl+d", "Quit agy-lite"},
            {"@path", "Complete workspace files with tab"},
        };

        std::vector<std::pair<std::string, std::string>> items;
        items.reserve(std::size(kLocalCommands) + server_commands.size());
        for (const auto& spec : kLocalCommands) {
            items.emplace_back(std::string(spec.label), std::string(spec.description));
        }
        for (const auto& command : server_commands) {
            items.emplace_back(slash_label(command.name), command.description);
        }

        const render::LayoutGeometry layout = render::compute_layout(
            screen.cols(), screen.rows(), view.sidebar_enabled, 1);
        const std::size_t total_width =
            layout.content_w > 2 ? layout.content_w : std::size_t{78};
        const std::size_t column_width = std::max<std::size_t>(24, total_width / 2);
        auto cell = [](const std::pair<std::string, std::string>& item,
                       std::size_t width) {
            std::string line = "  ";
            line.append(item.first);
            constexpr std::size_t kLabelWidth = 17;
            if (item.first.size() < kLabelWidth) {
                line.append(kLabelWidth - item.first.size(), ' ');
            }
            line.append(item.second);
            if (line.size() > width) {
                line.resize(width);
            }
            return line;
        };
        std::string text = "Keyboard shortcuts\n";
        auto append_columns = [&](const std::vector<std::pair<std::string, std::string>>& rows) {
            for (std::size_t i = 0; i < rows.size(); i += 2) {
                std::string line = cell(rows[i], column_width);
                if (i + 1 < rows.size()) {
                    if (line.size() < column_width) {
                        line.append(column_width - line.size(), ' ');
                    }
                    line.append(cell(rows[i + 1], column_width));
                }
                text.append(line);
                text.push_back('\n');
            }
        };

        append_columns(shortcuts);
        text.append("\nCommands\n");
        append_columns(items);
        scroll_to_bottom();
        append_notice(text);
    }

    void execute_palette_action(const std::string& action) {
        if (action.rfind("mode:", 0) == 0) {
            const std::string id = action.substr(5);
            view.mode = render::mode_from_id(id);
            opts.mode = id;
            (void)backend->set_mode(id);
            dirty = true;
            return;
        }
        if (action.rfind("effort:", 0) == 0) {
            const std::string level = action.substr(7);
            view.effort = level;
            opts.effort = level;
            (void)backend->set_effort(level);
            dirty = true;
            return;
        }
        if (action.rfind("model:", 0) == 0) {
            const std::string id = action.substr(6);
            view.model = id;
            opts.model = id;
            (void)backend->set_model(id);
            dirty = true;
            return;
        }
        if (action == "action:resume") {
            restart_backend(true);
            return;
        }
        if (action == "action:new") {
            restart_backend(false);
            return;
        }
        if (action == "action:compact") {
            send_prompt("/compact");
            return;
        }
        if (action == "action:usage") {
            show_usage();
            return;
        }
        if (action == "action:context") {
            show_context();
            return;
        }
        if (action == "action:diff") {
            show_diff();
            return;
        }
        if (action == "action:skills") {
            list_skills();
            return;
        }
        if (action == "action:remote-start") {
            remote_control_command("start");
            return;
        }
        if (action == "action:remote-status") {
            remote_control_command("status");
            return;
        }
        if (action == "action:remote-stop") {
            remote_control_command("stop");
            return;
        }
        if (action == "action:mcp") {
            mcp_command("");
            return;
        }
        if (action == "action:plugin") {
            plugin_command("");
            return;
        }
        if (action == "action:sidebar") {
            view.sidebar_enabled = !view.sidebar_enabled;
            dirty = true;
            return;
        }
        if (action == "action:expand") {
            transcript.toggle_latest_activity();
            dirty = true;
            return;
        }
        if (action == "action:copy") {
            copy_last_response();
            return;
        }
        if (action == "action:logs") {
            show_logs();
            return;
        }
        if (action == "action:quit") {
            exit_requested = true;
            exit_code = 0;
        }
    }

    bool run_slash_command(const std::string& text) {
        const std::size_t space = text.find_first_of(" \t\n");
        const std::string_view cmd =
            (space == std::string::npos) ? std::string_view(text)
                                         : std::string_view(text).substr(0, space);
        const std::string arg =
            (space == std::string::npos) ? std::string() : trim_ascii(text.substr(space + 1));
        if (cmd == "/quit" || cmd == "/exit") {
            exit_requested = true;
            exit_code = 0;
            return true;
        }
        if (cmd == "/clear") {
            transcript.clear();
            scroll_to_bottom();
            return true;
        }
        if (cmd == "/expand") {
            if (!arg.empty()) {
                try {
                    const std::size_t id = std::stoul(arg);
                    if (!transcript.expand_activity(id)) {
                        append_notice("No activity group #" + arg + ".");
                    }
                } catch (...) {
                    append_notice("Usage: /expand [id]");
                }
            } else {
                transcript.toggle_latest_activity();
            }
            dirty = true;
            return true;
        }
        if (cmd == "/model") {
            if (arg.empty()) {
                open_model_picker();
            } else {
                view.model = arg;
                opts.model = arg;
                (void)backend->set_model(arg);
                append_notice("Model set to " + arg + ".");
            }
            return true;
        }
        if (cmd == "/mode") {
            if (arg.empty()) {
                open_mode_picker();
                return true;
            }
            if (arg != "default" && arg != "accept-edits" && arg != "auto" &&
                arg != "plan") {
                append_notice("Usage: /mode [default|accept-edits|auto|plan]", true);
                return true;
            }
            view.mode = render::mode_from_id(arg);
            opts.mode = arg;
            (void)backend->set_mode(arg);
            append_notice("Mode set to " + arg + ".");
            return true;
        }
        if (cmd == "/effort") {
            if (arg.empty()) {
                open_effort_picker();
                return true;
            }
            if (arg != "low" && arg != "medium" && arg != "high" && arg != "xhigh") {
                append_notice("Usage: /effort [low|medium|high|xhigh]", true);
                return true;
            }
            view.effort = arg;
            opts.effort = arg;
            (void)backend->set_effort(arg);
            append_notice("Effort set to " + arg + ".");
            return true;
        }
        if (cmd == "/compact") {
            for (const auto& command : server_commands) {
                if (command.name == "compact") {
                    return false;  // Forward the server-advertised command verbatim.
                }
            }
            send_prompt("/compact");
            return true;
        }
        if (cmd == "/usage") {
            show_usage();
            return true;
        }
        if (cmd == "/logs") {
            show_logs();
            return true;
        }
        if (cmd == "/thinking") {
            if (arg == "on") {
                view.show_thoughts = true;
            } else if (arg == "off") {
                view.show_thoughts = false;
            } else if (arg.empty()) {
                view.show_thoughts = !view.show_thoughts;
            } else {
                append_notice("Usage: /thinking [on|off]", true);
                return true;
            }
            append_notice(view.show_thoughts ? "Thinking display: expanded"
                                             : "Thinking display: collapsed");
            return true;
        }
        if (cmd == "/sidebar") {
            view.sidebar_enabled = !view.sidebar_enabled;
            dirty = true;
            return true;
        }
        if (cmd == "/copy") {
            copy_last_response();
            return true;
        }
        if (cmd == "/resume") {
            if (arg.empty()) {
                open_resume_picker();
            } else {
                view.session_title.clear();
                restart_backend(false, arg);
            }
            return true;
        }
        if (cmd == "/agent" || cmd == "/agents") {
            if (arg.empty()) {
                if (agent_choices.empty()) {
                    const transport::CommandCaptureResult result =
                        run_agy_args({"agent"});
                    std::istringstream stream(combined_output(result));
                    std::string line;
                    while (std::getline(stream, line)) {
                        const std::string cleaned = trim_ascii(line);
                        if (!cleaned.empty() && cleaned.front() != '-' &&
                            !starts_with_ci(cleaned, "available agents")) {
                            agent_choices.push_back(cleaned);
                        }
                    }
                }
                if (agent_choices.empty()) {
                    append_notice("No agents reported by 'agy agent'.", true);
                    return true;
                }
                open_agent_picker();
            } else {
                opts.agent = arg;
                view.submode = arg;
                append_notice("Agent set to " + arg + "; restarting session.");
                restart_backend(false);
            }
            return true;
        }
        if (cmd == "/new") {
            restart_backend(false);
            return true;
        }
        if (cmd == "/usage" || cmd == "/credits" || cmd == "/quota") {
            show_usage();
            return true;
        }
        if (cmd == "/context") {
            show_context();
            return true;
        }
        if (cmd == "/diff") {
            show_diff();
            return true;
        }
        if (cmd == "/skills") {
            list_skills();
            return true;
        }
        if (cmd == "/permissions") {
            permissions_command(arg);
            return true;
        }
        if (cmd == "/config") {
            open_config_command(arg);
            return true;
        }
        if (cmd == "/codesearch") {
            code_search(arg);
            return true;
        }
        if (cmd == "/btw") {
            run_btw(arg);
            return true;
        }
        if (cmd == "/title") {
            title_command(arg);
            return true;
        }
        if (cmd == "/add-dir") {
            add_dir_command(arg);
            return true;
        }
        if (cmd == "/remote-control" || cmd == "/remote") {
            remote_control_command(arg);
            return true;
        }
        if (cmd == "/mcp") {
            mcp_command(arg);
            return true;
        }
        if (cmd == "/plugin" || cmd == "/plugins") {
            plugin_command(arg);
            return true;
        }
        if (cmd == "/models") {
            list_models();
            return true;
        }
        if (cmd == "/conversations") {
            conversations_command(arg);
            return true;
        }
        if (cmd == "/changelog") {
            changelog_command(arg);
            return true;
        }
        if (cmd == "/login") {
            interactive_login();
            return true;
        }
        if (cmd == "/logout") {
            logout_command();
            return true;
        }
        if (cmd == "/help") {
            show_help();
            return true;
        }
        return false;
    }

    // ---- permission ---------------------------------------------------------
    void advance_permission() {
        if (!pending_perms.empty()) {
            pending_perms.pop_front();
        }
        permission_expanded = false;
        view.permission_expanded = false;
        view.permission = pending_perms.empty() ? nullptr : &pending_perms.front();
        view.composer_focused = pending_perms.empty() && !palette_open;
        dirty = true;
    }

    void handle_permission_key(KeyKind kind, char ch) {
        if (pending_perms.empty()) {
            return;
        }
        const core::PermissionRequest req = pending_perms.front();
        if (kind == KeyKind::escape) {
            backend->send_permission_reply(req.rpc_id, std::nullopt);
            append_notice("Cancelled permission.", true);
            advance_permission();
            return;
        }
        if (ch == 'v' || ch == 'V') {
            permission_expanded = !permission_expanded;
            view.permission_expanded = permission_expanded;
            dirty = true;
            return;
        }
        if (ch == 'y' || ch == 'Y') {
            const auto opt = pick_option_id(req, "allow_once", "allow_always");
            backend->send_permission_reply(req.rpc_id, opt);
            append_notice(opt.has_value() ? "Allowed once." : "Cancelled.");
            advance_permission();
            return;
        }
        if (ch == 'a' || ch == 'A') {
            const auto opt = pick_option_id(req, "allow_always", "allow_once");
            backend->send_permission_reply(req.rpc_id, opt);
            append_notice(opt.has_value() ? "Allowed always." : "Cancelled.");
            advance_permission();
            return;
        }
        if (ch == 'n' || ch == 'N') {
            const auto opt = pick_option_id(req, "reject_once", "reject_always");
            backend->send_permission_reply(req.rpc_id, opt);
            append_notice("Denied.", true);
            advance_permission();
        }
    }

    // ---- scrolling ----------------------------------------------------------
    void scroll_by(int delta) {
        if (delta > 0) {
            const std::size_t amount = static_cast<std::size_t>(delta);
            view.scroll_lines = std::min(view.scroll_lines + amount, frame.max_scroll);
            view.auto_follow = false;
        } else {
            const std::size_t amount = static_cast<std::size_t>(-delta);
            view.scroll_lines = view.scroll_lines > amount ? view.scroll_lines - amount : 0;
            view.auto_follow = view.scroll_lines == 0;
        }
        dirty = true;
    }

    // ---- input --------------------------------------------------------------
    void handle_key(const KeyEvent& ev) {
        if (ev.kind == KeyKind::mouse_click && !ev.mouse_release) {
            if (palette_open && frame.palette_rect.contains(
                                     static_cast<std::size_t>(ev.mouse_x),
                                     static_cast<std::size_t>(ev.mouse_y))) {
                return;
            }
            if (frame.jump.visible &&
                static_cast<std::size_t>(ev.mouse_x) >= frame.jump.x &&
                static_cast<std::size_t>(ev.mouse_x) < frame.jump.x + frame.jump.w &&
                static_cast<std::size_t>(ev.mouse_y) == frame.jump.y) {
                view.scroll_lines = 0;
                view.auto_follow = true;
                dirty = true;
                return;
            }
            for (auto it = frame.activity_hits.rbegin(); it != frame.activity_hits.rend();
                 ++it) {
                if (static_cast<std::size_t>(ev.mouse_x) >= it->x &&
                    static_cast<std::size_t>(ev.mouse_x) < it->x + it->w &&
                    static_cast<std::size_t>(ev.mouse_y) == it->y) {
                    transcript.toggle_activity(it->activity_id);
                    dirty = true;
                    return;
                }
            }
            return;
        }
        if (ev.kind == KeyKind::mouse_wheel_up) {
            scroll_by(3);
            return;
        }
        if (ev.kind == KeyKind::mouse_wheel_down) {
            scroll_by(-3);
            return;
        }
        if (ev.kind == KeyKind::ctrl_b) {
            view.sidebar_enabled = !view.sidebar_enabled;
            dirty = true;
            return;
        }
        if (ev.kind == KeyKind::ctrl_l) {
            screen.invalidate();
            dirty = true;
            return;
        }
        if (ev.kind == KeyKind::ctrl_o && !palette_open) {
            transcript.toggle_latest_activity();
            dirty = true;
            return;
        }
        if (ev.kind == KeyKind::ctrl_p) {
            if (palette_open) {
                close_palette();
            } else {
                open_palette();
            }
            return;
        }
        if (picker.is_open()) {
            if (ev.kind == KeyKind::escape || ev.kind == KeyKind::ctrl_c) {
                close_picker();
            } else if (ev.kind == KeyKind::up) {
                picker.move_up();
                dirty = true;
            } else if (ev.kind == KeyKind::down) {
                picker.move_down();
                dirty = true;
            } else if (ev.kind == KeyKind::enter || ev.kind == KeyKind::tab) {
                apply_picker_selection();
            }
            return;
        }
        if (completion.is_open()) {
            if (ev.kind == KeyKind::escape) {
                completion_dismissed = true;
                completion.clear();
                completion_kind = CompletionKind::none;
                dirty = true;
                return;
            }
            if (ev.kind == KeyKind::up) {
                completion.move_up();
                dirty = true;
                return;
            }
            if (ev.kind == KeyKind::down) {
                completion.move_down();
                dirty = true;
                return;
            }
            if (ev.kind == KeyKind::tab) {
                if (completion_kind == CompletionKind::slash) {
                    complete_slash_entry();
                } else if (completion_kind == CompletionKind::file) {
                    complete_file_entry();
                }
                return;
            }
            if (ev.kind == KeyKind::enter) {
                if (completion_kind == CompletionKind::slash) {
                    const render::CompletionEntry* entry = completion.selected();
                    const std::string label =
                        entry != nullptr ? entry->label : view.prompt_text;
                    completion.clear();
                    completion_kind = CompletionKind::none;
                    view.prompt_text.clear();
                    view.prompt_cursor = 0;
                    submit_prompt(label);
                } else if (completion_kind == CompletionKind::file) {
                    complete_file_entry();
                }
                return;
            }
        }
        if (palette_open) {
            if (ev.kind == KeyKind::escape) {
                close_palette();
            } else if (ev.kind == KeyKind::up) {
                palette.move_up();
                dirty = true;
            } else if (ev.kind == KeyKind::down) {
                palette.move_down();
                dirty = true;
            } else if (ev.kind == KeyKind::enter) {
                const render::PaletteEntry* entry = palette.selected();
                const std::string action = entry != nullptr ? entry->action_id : "";
                close_palette();
                if (!action.empty()) {
                    execute_palette_action(action);
                }
            } else if (ev.kind == KeyKind::backspace) {
                palette.backspace();
                dirty = true;
            } else if (ev.kind == KeyKind::text || ev.kind == KeyKind::paste) {
                palette.append_query(ev.text);
                dirty = true;
            } else if (ev.kind == KeyKind::page_up) {
                scroll_by(static_cast<int>(std::max<std::size_t>(1, frame.max_scroll)));
            } else if (ev.kind == KeyKind::page_down) {
                view.scroll_lines = 0;
                view.auto_follow = true;
                dirty = true;
            }
            return;
        }
        if (!pending_perms.empty()) {
            char ch = '\0';
            if (ev.kind == KeyKind::text && !ev.text.empty()) {
                ch = ev.text.front();
            }
            handle_permission_key(ev.kind, ch);
            return;
        }
        if (awaiting_crash) {
            if (ev.kind == KeyKind::text && !ev.text.empty()) {
                const char c = ev.text.front();
                if (c == 'r' || c == 'R') {
                    awaiting_crash = false;
                    restart_backend(!active_session_id.empty(), active_session_id);
                } else if (c == 'q' || c == 'Q') {
                    exit_requested = true;
                    exit_code = 1;
                }
            } else if (ev.kind == KeyKind::escape || ev.kind == KeyKind::ctrl_c) {
                exit_requested = true;
                exit_code = 1;
            }
            return;
        }
        if (ev.kind == KeyKind::shift_tab) {
            static constexpr std::array<render::TurnMode, 4> kModes{
                render::TurnMode::build,
                render::TurnMode::accept_edits,
                render::TurnMode::auto_mode,
                render::TurnMode::plan};
            std::size_t index = 0;
            for (std::size_t i = 0; i < kModes.size(); ++i) {
                if (kModes[i] == view.mode) {
                    index = i;
                    break;
                }
            }
            view.mode = kModes[(index + 1) % kModes.size()];
            opts.mode = std::string(render::mode_id(view.mode));
            (void)backend->set_mode(opts.mode);
            dirty = true;
            return;
        }
        if (ev.kind == KeyKind::page_up) {
            scroll_by(static_cast<int>(std::max<std::size_t>(
                1, frame.max_scroll == 0 ? 1 : screen.rows() / 2)));
            return;
        }
        if (ev.kind == KeyKind::page_down) {
            scroll_by(-static_cast<int>(std::max<std::size_t>(1, screen.rows() / 2)));
            return;
        }
        if (ev.kind == KeyKind::alt_up || ev.kind == KeyKind::up) {
            if (ev.kind == KeyKind::alt_up) {
                scroll_by(1);
            } else {
                move_vertical(-1);
            }
            return;
        }
        if (ev.kind == KeyKind::alt_down || ev.kind == KeyKind::down) {
            if (ev.kind == KeyKind::alt_down) {
                scroll_by(-1);
            } else {
                move_vertical(1);
            }
            return;
        }
        if (ev.kind == KeyKind::end || ev.kind == KeyKind::alt_g) {
            view.scroll_lines = 0;
            view.auto_follow = true;
            dirty = true;
            return;
        }
        if (ev.kind == KeyKind::left) {
            view.prompt_cursor = prev_codepoint(view.prompt_text, view.prompt_cursor);
            refresh_completion();
            dirty = true;
            return;
        }
        if (ev.kind == KeyKind::right) {
            view.prompt_cursor = next_codepoint(view.prompt_text, view.prompt_cursor);
            refresh_completion();
            dirty = true;
            return;
        }
        if (ev.kind == KeyKind::home) {
            move_home();
            refresh_completion();
            return;
        }
        if (ev.kind == KeyKind::delete_) {
            delete_forward();
            return;
        }
        if (ev.kind == KeyKind::backspace) {
            delete_backward();
            return;
        }
        if (ev.kind == KeyKind::ctrl_d) {
            if (view.prompt_text.empty()) {
                exit_requested = true;
                exit_code = 0;
            }
            return;
        }
        if (ev.kind == KeyKind::ctrl_c) {
            if (!view.prompt_text.empty()) {
                view.prompt_text.clear();
                view.prompt_cursor = 0;
                completion.clear();
                completion_kind = CompletionKind::none;
                dirty = true;
                return;
            }
            const auto now = Clock::now();
            if (has_last_sigint &&
                std::chrono::duration_cast<std::chrono::milliseconds>(now - last_sigint)
                        .count() <= 1500) {
                exit_requested = true;
                exit_code = 130;
            } else {
                has_last_sigint = true;
                last_sigint = now;
                append_notice("Press Ctrl+C again or use ctrl+p > Quit.");
                dirty = true;
            }
            return;
        }
        if (ev.kind == KeyKind::alt_enter) {
            insert_text("\n");
            return;
        }
        if (ev.kind == KeyKind::enter) {
            if (!view.prompt_text.empty() && view.prompt_text.back() == '\\') {
                view.prompt_text.pop_back();
                view.prompt_cursor = view.prompt_text.size();
                insert_text("\n");
                return;
            }
            submit_prompt(view.prompt_text);
            return;
        }
        if (replay_done && ev.kind == KeyKind::text && !ev.text.empty() &&
            (ev.text.front() == 'q' || ev.text.front() == 'Q')) {
            exit_requested = true;
            exit_code = 0;
            return;
        }
        if (ev.kind == KeyKind::text) {
            insert_text(ev.text);
            return;
        }
        if (ev.kind == KeyKind::paste) {
            const std::size_t newlines =
                static_cast<std::size_t>(std::count(ev.text.begin(), ev.text.end(), '\n'));
            if (newlines >= 5) {
                insert_text("[Pasted " + std::to_string(newlines + 1) + " lines]");
            } else {
                insert_text(ev.text);
            }
            return;
        }
        if (ev.kind == KeyKind::escape) {
            if (view.prompt_text.empty() && replay_done) {
                exit_requested = true;
                exit_code = 0;
            }
            return;
        }
    }

    void handle_signal(const SignalEvents& signals) {
        if (signals.sigterm) {
            exit_requested = true;
            exit_code = 143;
            return;
        }
        if (signals.sigtstp) {
            leave_screen();
            if (term_guard_ != nullptr) {
                term_guard_->restore();
            }
            view.composer_focused = false;
            ::raise(SIGSTOP);
            suspended = true;
        }
        if (signals.sigcont || suspended) {
            suspended = false;
            if (term_guard_ != nullptr) {
                (void)term_guard_->enable_raw();
            }
            enter_screen();
        }
        if (signals.sigwinch) {
            const std::size_t cols = opts.cols_override.value_or(
                query_terminal_cols(STDOUT_FILENO, 80));
            const std::size_t rows = query_terminal_rows(STDOUT_FILENO, 24);
            screen.resize(cols, rows);
            screen.invalidate();
            dirty = true;
        }
        if (signals.sigint) {
            if (!pending_perms.empty()) {
                const auto req = pending_perms.front();
                backend->send_permission_reply(req.rpc_id, std::nullopt);
                append_notice("Cancelled permission.", true);
                advance_permission();
                return;
            }
            if (busy) {
                backend->cancel_turn();
                busy = false;
                view.busy = false;
                append_notice("Cancelled turn.");
                dirty = true;
                return;
            }
            handle_key(KeyEvent{KeyKind::ctrl_c, {}});
        }
    }

    int run() {
        const bool stdin_tty = ::isatty(STDIN_FILENO) == 1;
        const bool stdout_tty = ::isatty(STDOUT_FILENO) == 1;
        const bool replay_tui = !opts.replay_path.empty();

        if (!stdout_tty && !replay_tui) {
            return 1;
        }

        std::string start_err;
        if (!start_backend(start_err)) {
            std::cerr << "agy-lite: " << start_err << '\n';
            return 1;
        }

        RawTermGuard term_guard(STDIN_FILENO);
        term_guard_ = &term_guard;
        if (stdin_tty) {
            term_guard.enable_raw();
        }
        SignalPipe sig_pipe;
        sig_pipe.install();

        const std::size_t cols = opts.cols_override.value_or(
            query_terminal_cols(STDOUT_FILENO, 80));
        const std::size_t rows = query_terminal_rows(STDOUT_FILENO, 24);
        screen.resize(cols, rows);
        view.git_branch = git_branch(opts.cwd);
        rebuild_palette();

        enter_screen();
        sync_terminal_title();
        render::FdOutputSink sink(STDOUT_FILENO);

        while (!exit_requested) {
            std::vector<struct pollfd> pfds;
            if (sig_pipe.read_fd() >= 0) {
                pfds.push_back({sig_pipe.read_fd(), POLLIN, 0});
            }
            for (int fd : backend->poll_read_fds()) {
                if (fd >= 0) {
                    pfds.push_back({fd, POLLIN, 0});
                }
            }
            const int wfd = backend->poll_write_fd();
            if (wfd >= 0) {
                pfds.push_back({wfd, POLLOUT, 0});
            }
            if (!stdin_closed) {
                pfds.push_back({STDIN_FILENO, POLLIN, 0});
            }

            int timeout_ms = busy ? 80 : 200;
            if (dirty) {
                timeout_ms = 0;
            }

            if (!pfds.empty() || timeout_ms > 0) {
                const int rc = ::poll(
                    pfds.empty() ? nullptr : pfds.data(),
                    static_cast<nfds_t>(pfds.size()),
                    timeout_ms);
                if (rc < 0 && errno != EINTR) {
                    exit_requested = true;
                    exit_code = 1;
                    break;
                }
                if (rc > 0) {
                    for (const auto& p : pfds) {
                        if (p.revents == 0) {
                            continue;
                        }
                        if (p.fd == sig_pipe.read_fd()) {
                            handle_signal(sig_pipe.drain());
                            continue;
                        }
                        if (p.fd == STDIN_FILENO) {
                            std::array<char, 4096> inbuf{};
                            const ssize_t n =
                                ::read(STDIN_FILENO, inbuf.data(), inbuf.size());
                            if (n > 0) {
                                const std::string_view chunk(
                                    inbuf.data(), static_cast<std::size_t>(n));
                                for (const auto& key : decoder.feed(chunk)) {
                                    handle_key(key);
                                }
                            } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
                                stdin_closed = true;
                                while (!pending_perms.empty()) {
                                    const auto req = pending_perms.front();
                                    pending_perms.pop_front();
                                    backend->send_permission_reply(req.rpc_id, std::nullopt);
                                }
                                view.permission = nullptr;
                                if (!busy || replay_tui) {
                                    exit_requested = true;
                                    exit_code = 0;
                                }
                            }
                            continue;
                        }
                        backend->on_fd_ready(
                            p.fd,
                            p.revents,
                            [&](const core::UiEvent& ev) { handle_ui_event(ev); },
                            [&](std::string_view line) { store.push_stderr_line(line); });
                    }
                }
            }

            backend->tick([&](const core::UiEvent& ev) { handle_ui_event(ev); });

            if (busy) {
                const auto now = Clock::now();
                if (std::chrono::duration_cast<std::chrono::milliseconds>(
                        now - last_spinner)
                        .count() >= 100) {
                    last_spinner = now;
                    ++view.spinner_index;
                    dirty = true;
                }
            }

            if (dirty) {
                frame = renderer.draw(screen, transcript, view, &palette,
                                      &completion, &picker);
                (void)screen.present(sink);
                dirty = false;
            }
        }

        leave_screen();
        write_all(STDOUT_FILENO, core::make_osc_title_reset());
        sink.flush();
        sig_pipe.uninstall();
        term_guard.restore();
        backend->stop();
        return exit_code;
    }
};

TuiApp::TuiApp(AppOptions opts) : impl_(std::make_unique<Impl>(std::move(opts))) {}
TuiApp::~TuiApp() = default;

int TuiApp::run() { return impl_->run(); }

}  // namespace agy::app
