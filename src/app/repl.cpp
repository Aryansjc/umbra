#include "repl.hpp"

#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <deque>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "acp_backend.hpp"
#include "commands.hpp"
#include "line_editor.hpp"
#include "replay_backend.hpp"
#include "renderer.hpp"
#include "session_store.hpp"
#include "stream_json_backend.hpp"
#include "term_guard.hpp"
#include "theme.hpp"

namespace agy::app {

namespace {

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

}  // namespace

struct Repl::Impl {
    explicit Impl(AppOptions o) : opts(std::move(o)) {}

    std::unique_ptr<transport::IBackend> make_backend(transport::IEventTap* tap) {
        if (!opts.replay_path.empty()) {
            return std::make_unique<transport::ReplayBackend>(opts.replay_path, opts.replay_speed);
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
        bopts.initial_prompt = opts.initial_prompt;
        bopts.event_tap = tap;

        if (opts.print_mode && !opts.use_acp) {
            return std::make_unique<transport::StreamJsonBackend>(std::move(bopts));
        }
        return std::make_unique<transport::AcpBackend>(std::move(bopts));
    }

    AppOptions opts;
};

Repl::Repl(AppOptions opts) : impl_(std::make_unique<Impl>(std::move(opts))) {}
Repl::~Repl() = default;

int Repl::run() {
    auto& opts = impl_->opts;

    const bool stdout_tty = (::isatty(STDOUT_FILENO) == 1);
    const bool stdin_tty = (::isatty(STDIN_FILENO) == 1);
    const bool is_replay = !opts.replay_path.empty();
    const bool is_oneshot = opts.print_mode || is_replay;
    const bool interactive = !is_oneshot;

    if (opts.no_color_flag) {
        opts.config.no_color = true;
        opts.config.theme = "none";
    }
    const bool ansi_enabled = stdout_tty && !opts.config.no_color;
    const std::size_t initial_cols = opts.cols_override.has_value()
                                         ? *opts.cols_override
                                         : query_terminal_cols(STDOUT_FILENO, 80);

    std::unique_ptr<transport::FileEventTap> event_tap;
    if (!opts.dump_events_path.empty()) {
        event_tap = std::make_unique<transport::FileEventTap>(opts.dump_events_path);
        if (!event_tap->is_open()) {
            std::cerr << "agy-lite: " << event_tap->error() << '\n';
            return 1;
        }
    }

    std::unique_ptr<transport::IBackend> backend = impl_->make_backend(event_tap.get());
    std::string start_err;
    if (!backend->start(start_err)) {
        std::cerr << "agy-lite: " << start_err << '\n';
        return 1;
    }

    core::SessionStore store;
    render::FdOutputSink out_sink(STDOUT_FILENO);
    render::Renderer renderer(out_sink, store, opts.config, initial_cols, ansi_enabled);
    renderer.set_cwd(opts.cwd);

    RawTermGuard term_guard(STDIN_FILENO);
    if ((interactive || opts.print_mode) && stdin_tty) {
        term_guard.enable_raw();
    }

    SignalPipe sig_pipe;
    sig_pipe.install();

    LineEditor editor(
        opts.cwd,
        default_history_path(),
        config::make_theme(opts.config.theme, !ansi_enabled),
        initial_cols,
        interactive && stdin_tty,
        interactive && stdout_tty && ansi_enabled);

    bool turn_active = false;
    bool exit_requested = false;
    int exit_code = 0;
    bool stdin_closed = false;
    bool has_session_init = false;
    bool initial_prompt_sent = false;
    bool awaiting_crash_choice = false;
    std::string active_session_id;
    std::deque<core::PermissionRequest> pending_perms;
    bool perm_expanded = false;
    std::deque<EditorAction> queued_actions;

    bool has_last_sigint = false;
    std::chrono::steady_clock::time_point last_sigint{};

    if (opts.print_mode && !is_replay) {
        renderer.begin_turn(opts.initial_prompt);
        turn_active = true;
        if (opts.use_acp) {
            backend->send_prompt(opts.initial_prompt);
        }
    }

    auto process_editor_action = [&](const EditorAction& act) {
        if (act.kind == EditorActionKind::none) {
            return;
        }
        if (act.kind == EditorActionKind::eof_exit) {
            exit_requested = true;
            exit_code = 0;
            return;
        }
        if (act.kind == EditorActionKind::expand_latest) {
            if (auto st = store.latest_step()) {
                renderer.render_expanded_step(*st);
            } else {
                renderer.render_notice("No archived step to expand.");
            }
            return;
        }
        if (act.kind == EditorActionKind::sigint) {
            if (editor.has_text()) {
                editor.clear_buffer();
            } else {
                const auto now = std::chrono::steady_clock::now();
                if (has_last_sigint &&
                    std::chrono::duration_cast<std::chrono::milliseconds>(now - last_sigint).count() <= 1500) {
                    exit_requested = true;
                    exit_code = 130;
                } else {
                    has_last_sigint = true;
                    last_sigint = now;
                    renderer.render_notice("Press Ctrl+C again or /quit to exit.");
                }
            }
            return;
        }
        if (act.kind == EditorActionKind::submit) {
            if (act.text.empty()) {
                return;
            }
            if (act.text.front() == '/') {
                const SlashResult res = execute_slash_command(act.text, *backend, renderer, store);
                if (res.outcome == SlashOutcome::handled) {
                    // Sync /model back to opts for restart/resume persistence
                    if (act.text.rfind("/model ", 0) == 0 && !renderer.active_model().empty()) {
                        opts.model = renderer.active_model();
                    } else if (act.text.rfind("/effort ", 0) == 0) {
                        const auto sp = act.text.find(' ');
                        if (sp != std::string::npos) {
                            opts.effort = act.text.substr(sp + 1);
                        }
                    } else if (act.text.rfind("/mode ", 0) == 0) {
                        const auto sp = act.text.find(' ');
                        if (sp != std::string::npos) {
                            opts.mode = act.text.substr(sp + 1);
                        }
                    }
                    return;
                }
                if (res.outcome == SlashOutcome::quit) {
                    exit_requested = true;
                    exit_code = 0;
                    return;
                }
                if (res.outcome == SlashOutcome::resume_session) {
                    backend->stop();
                    opts.resume_session_id = res.argument;
                    has_session_init = false;
                    backend = impl_->make_backend(event_tap.get());
                    std::string err;
                    if (!backend->start(err)) {
                        renderer.render_notice("Failed to resume session: " + err, true);
                        exit_requested = true;
                        exit_code = 1;
                    } else {
                        renderer.render_notice("Resuming session " + res.argument + "...");
                    }
                    return;
                }
                // Unrecognized /command: forward verbatim to the server.
            }
            renderer.begin_turn(act.text);
            turn_active = true;
            backend->send_prompt(act.text);
        }
    };

    auto handle_permission_key = [&](char key) {
        if (pending_perms.empty()) {
            return;
        }
        const auto req = pending_perms.front();
        auto advance_perm_queue = [&]() {
            pending_perms.pop_front();
            perm_expanded = false;
            if (!pending_perms.empty()) {
                renderer.render_permission_prompt(pending_perms.front(), false);
            }
        };
        if (key == 'v' || key == 'V') {
            perm_expanded = !perm_expanded;
            renderer.render_permission_prompt(req, perm_expanded);
            return;
        }
        if (key == 'y' || key == 'Y') {
            const auto opt = pick_option_id(req, "allow_once", "allow_always");
            backend->send_permission_reply(req.rpc_id, opt);
            renderer.commit_permission_audit(
                opt.has_value() ? "✓ Allowed (once)" : "✗ Cancelled (option unavailable)");
            advance_perm_queue();
            return;
        }
        if (key == 'a' || key == 'A') {
            const auto opt = pick_option_id(req, "allow_always", "allow_once");
            backend->send_permission_reply(req.rpc_id, opt);
            renderer.commit_permission_audit(
                opt.has_value() ? "✓ Allowed (always)" : "✗ Cancelled (option unavailable)");
            advance_perm_queue();
            return;
        }
        if (key == 'n' || key == 'N') {
            const auto opt = pick_option_id(req, "reject_once", "reject_always");
            backend->send_permission_reply(req.rpc_id, opt);
            renderer.commit_permission_audit("✗ Denied");
            advance_perm_queue();
            return;
        }
        if (key == '\x1b' || key == 'c' || key == 'C' || key == '\x03') {
            backend->send_permission_reply(req.rpc_id, std::nullopt);
            renderer.commit_permission_audit("✗ Cancelled");
            advance_perm_queue();
            return;
        }
    };

    auto handle_ui_event = [&](const core::UiEvent& ev) {
        if (std::holds_alternative<core::SessionInit>(ev)) {
            has_session_init = true;
            active_session_id = std::get<core::SessionInit>(ev).session_id;
            renderer.handle_event(ev);
            if (!opts.print_mode && !is_replay && !opts.initial_prompt.empty() &&
                !initial_prompt_sent) {
                initial_prompt_sent = true;
                renderer.begin_turn(opts.initial_prompt);
                turn_active = true;
                backend->send_prompt(opts.initial_prompt);
            }
            if (interactive && !turn_active && pending_perms.empty() && !awaiting_crash_choice) {
                if (queued_actions.empty()) {
                    editor.set_active(true);
                }
            }
            return;
        }
        if (std::holds_alternative<core::AuthRequired>(ev)) {
            editor.hide_prompt();
            renderer.handle_event(ev);
            exit_requested = true;
            exit_code = 2;
            return;
        }
        if (std::holds_alternative<core::SessionError>(ev)) {
            renderer.handle_event(ev);
            if (!has_session_init || is_oneshot) {
                exit_requested = true;
                exit_code = 1;
            }
            return;
        }
        if (std::holds_alternative<core::PermissionRequest>(ev)) {
            if (is_replay) {
                return;
            }
            editor.set_active(false);
            const auto& req = std::get<core::PermissionRequest>(ev);
            if (stdin_closed) {
                // Fail-closed: stdin EOF cannot interactively approve; always cancel.
                backend->send_permission_reply(req.rpc_id, std::nullopt);
                renderer.commit_permission_audit("✗ Cancelled (non-interactive stdin closed)");
                return;
            }
            const bool was_empty = pending_perms.empty();
            pending_perms.push_back(req);
            if (was_empty) {
                perm_expanded = false;
                renderer.render_permission_prompt(pending_perms.front(), false);
            }
            return;
        }
        if (std::holds_alternative<core::TurnComplete>(ev)) {
            renderer.handle_event(ev);
            turn_active = false;
            const auto& tc = std::get<core::TurnComplete>(ev);
            if (is_oneshot) {
                if (!is_replay && !exit_requested) {
                    exit_requested = true;
                    if (tc.stop_reason == "cancelled") {
                        exit_code = 130;
                    } else if (tc.stop_reason == "error") {
                        exit_code = 1;
                    } else {
                        exit_code = 0;
                    }
                }
            } else if (!exit_requested && !awaiting_crash_choice) {
                while (!queued_actions.empty() && !turn_active && !exit_requested) {
                    const EditorAction next_act = std::move(queued_actions.front());
                    queued_actions.pop_front();
                    process_editor_action(next_act);
                }
                if (!turn_active && !exit_requested && !awaiting_crash_choice) {
                    if (stdin_closed) {
                        exit_requested = true;
                        exit_code = 0;
                    } else {
                        editor.set_active(true);
                    }
                }
            }
            return;
        }
        if (std::holds_alternative<core::BackendExited>(ev)) {
            const auto& be = std::get<core::BackendExited>(ev);
            if (is_replay) {
                exit_requested = true;
                exit_code = 0;
                return;
            }
            if (is_oneshot) {
                if (!exit_requested && turn_active) {
                    editor.hide_prompt();
                    renderer.clear_transient();
                    renderer.render_notice(
                        "Backend exited unexpectedly (code " + std::to_string(be.exit_code) + ").",
                        true);
                    const auto errs = store.last_stderr_lines(10);
                    if (!errs.empty()) {
                        renderer.render_logs(errs);
                    }
                    exit_requested = true;
                    exit_code = (be.exit_code != 0) ? 1 : 0;
                }
                return;
            }
            // Interactive unexpected child exit
            if (!exit_requested) {
                editor.set_active(false);
                renderer.clear_transient();
                turn_active = false;
                pending_perms.clear();
                renderer.render_notice(
                    "Antigravity backend exited (code " + std::to_string(be.exit_code) +
                        (be.signal_num != 0 ? (", signal " + std::to_string(be.signal_num)) : "") +
                        ").",
                    true);
                const auto errs = store.last_stderr_lines(10);
                if (!errs.empty()) {
                    renderer.render_logs(errs);
                }
                if (stdin_closed) {
                    exit_requested = true;
                    exit_code = 1;
                } else {
                    awaiting_crash_choice = true;
                    renderer.render_notice("[r] Restart & resume / [q] Quit");
                }
            }
            return;
        }
        renderer.handle_event(ev);
    };

    auto last_spinner_tick = std::chrono::steady_clock::now();

    while (!exit_requested) {
        if (interactive && !turn_active && pending_perms.empty() && !awaiting_crash_choice &&
            !queued_actions.empty()) {
            const EditorAction next_act = std::move(queued_actions.front());
            queued_actions.pop_front();
            process_editor_action(next_act);
            continue;
        }
        if (interactive && !turn_active && stdin_closed && queued_actions.empty() &&
            !awaiting_crash_choice) {
            exit_requested = true;
            exit_code = 0;
            break;
        }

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

        const bool watch_stdin =
            !stdin_closed && !is_replay &&
            (!pending_perms.empty() || awaiting_crash_choice || interactive);
        if (watch_stdin) {
            pfds.push_back({STDIN_FILENO, POLLIN, 0});
        }

        int timeout_ms = backend->poll_timeout_ms();
        if (turn_active && ansi_enabled && !is_replay) {
            const int spinner_ms = 100;
            timeout_ms = (timeout_ms < 0) ? spinner_ms : std::min(timeout_ms, spinner_ms);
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
                        const SignalEvents sev = sig_pipe.drain();
                        if (sev.sigwinch && !opts.cols_override.has_value()) {
                            const std::size_t new_cols = query_terminal_cols(STDOUT_FILENO, 80);
                            renderer.set_term_cols(new_cols);
                            editor.set_term_cols(new_cols);
                        }
                        if (sev.sigint) {
                            if (!pending_perms.empty()) {
                                handle_permission_key('\x1b');
                            } else if (turn_active) {
                                const auto now = std::chrono::steady_clock::now();
                                if (has_last_sigint &&
                                    std::chrono::duration_cast<std::chrono::milliseconds>(now - last_sigint).count() <= 1500) {
                                    turn_active = false;
                                    backend->cancel_turn();
                                    renderer.clear_transient();
                                    if (is_oneshot) {
                                        exit_requested = true;
                                        exit_code = 130;
                                    } else {
                                        awaiting_crash_choice = true;
                                        renderer.render_notice("Turn aborted by double Ctrl+C.", true);
                                        renderer.render_notice("[r] Restart & resume / [q] Quit");
                                    }
                                } else {
                                    has_last_sigint = true;
                                    last_sigint = now;
                                    backend->cancel_turn();
                                }
                            } else if (interactive) {
                                process_editor_action({EditorActionKind::sigint, {}});
                            } else {
                                exit_requested = true;
                                exit_code = 130;
                            }
                        }
                        continue;
                    }

                    if (p.fd == STDIN_FILENO) {
                        std::array<char, 256> inbuf{};
                        const ssize_t n = ::read(STDIN_FILENO, inbuf.data(), inbuf.size());
                        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
                            if (n == 0 && !stdin_tty) {
                                const EditorAction tail = editor.flush_piped_tail();
                                if (tail.kind != EditorActionKind::none) {
                                    if (turn_active) {
                                        queued_actions.push_back(tail);
                                    } else {
                                        process_editor_action(tail);
                                    }
                                }
                            }
                            stdin_closed = true;
                            while (!pending_perms.empty()) {
                                const auto req = pending_perms.front();
                                pending_perms.pop_front();
                                backend->send_permission_reply(req.rpc_id, std::nullopt);
                                renderer.commit_permission_audit("✗ Cancelled (stdin EOF)");
                            }
                            if (awaiting_crash_choice) {
                                exit_requested = true;
                                exit_code = 1;
                            } else if (interactive && !turn_active && queued_actions.empty()) {
                                exit_requested = true;
                                exit_code = 0;
                            }
                            continue;
                        }
                        if (n > 0) {
                            const std::string_view chunk(inbuf.data(), static_cast<std::size_t>(n));
                            for (std::size_t i = 0; i < chunk.size();) {
                                if (!pending_perms.empty()) {
                                    const char c = chunk[i++];
                                    // Avoid cancelling or leaking escape suffix on arrow/fn keys
                                    if (c == '\x1b' && i < chunk.size() &&
                                        (chunk[i] == '[' || chunk[i] == 'O')) {
                                        ++i;
                                        while (i < chunk.size()) {
                                            const auto uc = static_cast<unsigned char>(chunk[i++]);
                                            if (uc >= 0x40U && uc <= 0x7EU) {
                                                break;
                                            }
                                        }
                                        continue;
                                    }
                                    handle_permission_key(c);
                                    continue;
                                }
                                if (awaiting_crash_choice) {
                                    const char c = chunk[i++];
                                    if (c == 'r' || c == 'R') {
                                        awaiting_crash_choice = false;
                                        backend->stop();
                                        if (!active_session_id.empty()) {
                                            opts.resume_session_id = active_session_id;
                                        }
                                        has_session_init = false;
                                        backend = impl_->make_backend(event_tap.get());
                                        std::string err;
                                        if (!backend->start(err)) {
                                            renderer.render_notice("Restart failed: " + err, true);
                                            exit_requested = true;
                                            exit_code = 1;
                                        } else {
                                            renderer.render_notice("Restarting Antigravity session...");
                                        }
                                    } else if (c == 'q' || c == 'Q' || c == '\x04') {
                                        exit_requested = true;
                                        exit_code = 1;
                                    }
                                    continue;
                                }
                                // Feed remaining chunk to editor cleanly (draining multiple piped lines if present)
                                const std::string_view rem = chunk.substr(i);
                                i = chunk.size();
                                EditorAction act = editor.feed_bytes(rem);
                                while (act.kind != EditorActionKind::none) {
                                    if (turn_active) {
                                        queued_actions.push_back(act);
                                    } else {
                                        process_editor_action(act);
                                    }
                                    if (stdin_tty || !pending_perms.empty() ||
                                        awaiting_crash_choice || exit_requested) {
                                        break;
                                    }
                                    act = editor.feed_bytes({});
                                }
                            }
                        }
                        continue;
                    }

                    backend->on_fd_ready(
                        p.fd,
                        p.revents,
                        handle_ui_event,
                        [&](std::string_view line) { store.push_stderr_line(line); });
                }
            }
        }

        backend->tick(handle_ui_event);

        if (turn_active && ansi_enabled && !is_replay && pending_perms.empty()) {
            const auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_spinner_tick).count() >= 100) {
                last_spinner_tick = now;
                renderer.tick_spinner();
            }
        }
    }

    editor.hide_prompt();
    renderer.clear_transient();
    out_sink.flush();
    backend->stop();
    sig_pipe.uninstall();
    term_guard.restore();
    return exit_code;
}

}  // namespace agy::app
