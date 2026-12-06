#include "renderer.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <iomanip>
#include <sstream>

#include "diff_formatter.hpp"
#include "utf8_width.hpp"

namespace agy::render {

namespace {

constexpr std::array<std::string_view, 10> kSpinnerFrames{
    "⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};

std::string format_elapsed_tenths(std::int64_t ms) {
    const double secs =
        static_cast<double>(std::max<std::int64_t>(0, ms)) / 1000.0;
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(1) << secs << 's';
    return oss.str();
}

std::string format_compact(std::int64_t value) {
    if (value < 0) {
        return std::to_string(value);
    }
    if (value < 1000) {
        return std::to_string(value);
    }
    const bool millions = value >= 1000000;
    const double scaled = millions ? (static_cast<double>(value) / 1000000.0)
                                   : (static_cast<double>(value) / 1000.0);
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(1) << scaled;
    std::string text = oss.str();
    while (!text.empty() && text.back() == '0') {
        text.pop_back();
    }
    if (!text.empty() && text.back() == '.') {
        text.pop_back();
    }
    text.append(millions ? "M" : "k");
    return text;
}

std::string clip_plain(std::string_view text, std::size_t max_cols) {
    if (max_cols == 0) {
        return {};
    }
    if (core::utf8_display_width(text) <= max_cols) {
        return std::string(text);
    }
    std::string clipped = core::truncate_to_columns(text, max_cols - 1);
    clipped.append("\xE2\x80\xA6");
    return clipped;
}

std::vector<std::string> split_lines_view(std::string_view s) {
    std::vector<std::string> out;
    if (s.empty()) {
        return out;
    }
    std::size_t pos = 0;
    while (pos < s.size()) {
        const std::size_t nl = s.find('\n', pos);
        if (nl == std::string_view::npos) {
            std::string ln(s.substr(pos));
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            out.push_back(std::move(ln));
            break;
        }
        std::string ln(s.substr(pos, nl - pos));
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        out.push_back(std::move(ln));
        pos = nl + 1;
    }
    return out;
}

bool is_exit_status_line(std::string_view line) noexcept;

/// Collect the first `max_keep` non-exit-status lines while counting every
/// meaningful line, so truncation math does not double-count filtered lines.
std::vector<std::string> meaningful_preview_lines(
    std::string_view s,
    std::size_t max_keep,
    std::size_t& total_lines_out) {
    std::vector<std::string> preview;
    total_lines_out = 0;
    if (s.empty()) {
        return preview;
    }
    preview.reserve(max_keep);
    std::size_t pos = 0;
    while (pos < s.size()) {
        const std::size_t nl = s.find('\n', pos);
        const std::size_t end = (nl == std::string_view::npos) ? s.size() : nl;
        std::string_view raw = s.substr(pos, end - pos);
        if (!raw.empty() && raw.back() == '\r') {
            raw.remove_suffix(1);
        }
        if (!is_exit_status_line(raw)) {
            ++total_lines_out;
            if (preview.size() < max_keep) {
                preview.push_back(core::sanitize_terminal_text(raw));
            }
        }
        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }
    return preview;
}

std::string_view trim_view(std::string_view s) noexcept {
    while (!s.empty() &&
           std::isspace(static_cast<unsigned char>(s.front())) != 0) {
        s.remove_prefix(1);
    }
    while (!s.empty() &&
           std::isspace(static_cast<unsigned char>(s.back())) != 0) {
        s.remove_suffix(1);
    }
    return s;
}

bool is_exit_status_line(std::string_view line) noexcept {
    line = trim_view(line);
    for (const std::string_view prefix :
         {"exit status ", "exit code ", "exited with status ", "exited with code "}) {
        if (line.rfind(prefix, 0) == 0) {
            const std::string_view rest = line.substr(prefix.size());
            return !rest.empty() &&
                   std::all_of(rest.begin(), rest.end(), [](unsigned char c) {
                       return std::isdigit(c) != 0;
                   });
        }
    }
    return false;
}

core::ToolDiff sanitize_diff(const core::ToolDiff& d) {
    core::ToolDiff out;
    out.path = core::sanitize_terminal_text(d.path);
    out.old_text = core::sanitize_terminal_text(d.old_text);
    out.new_text = core::sanitize_terminal_text(d.new_text);
    out.has_old_text = d.has_old_text;
    return out;
}

std::string safe_tool_text(std::string_view s) {
    return core::sanitize_terminal_text(s);
}

}  // namespace

Renderer::Renderer(
    IOutputSink& sink,
    core::SessionStore& store,
    config::Config cfg,
    std::size_t term_cols,
    bool ansi_enabled)
    : store_(&store),
      cfg_(std::move(cfg)),
      theme_(config::make_theme(cfg_.theme, !ansi_enabled || cfg_.no_color)),
      region_(sink, term_cols, ansi_enabled && !cfg_.no_color),
      md_(theme_, term_cols),
      active_model_(cfg_.default_model) {}

void Renderer::set_term_cols(std::size_t cols) noexcept {
    region_.set_term_cols(cols);
    md_.set_term_cols(cols);
}

void Renderer::clear_transient() { region_.clear_transient(); }

const char* Renderer::block_gap(LastBlock kind, bool always) {
    if (!any_block_emitted_) {
        return "";
    }
    if (last_block_ == LastBlock::answer && answer_trailing_blank_) {
        answer_trailing_blank_ = false;
        return "";
    }
    if (!always && last_block_ == kind) {
        return "";
    }
    return "\n";
}

void Renderer::commit_spaced(const std::string& text, LastBlock kind, bool always) {
    if (text.empty()) {
        return;
    }
    std::string out = block_gap(kind, always);
    out.append(text);
    region_.commit_block(out);
    any_block_emitted_ = true;
    last_block_ = kind;
}

void Renderer::commit_answer(std::string text) {
    if (text.empty()) {
        return;
    }
    std::string out;
    if (last_block_ != LastBlock::answer) {
        out = block_gap(LastBlock::answer);
    }
    out.append(text);
    region_.commit_block(out);
    any_block_emitted_ = true;
    last_block_ = LastBlock::answer;

    bool only_newlines = true;
    for (const char ch : text) {
        if (ch != '\n') {
            only_newlines = false;
            break;
        }
    }
    const bool ends_with_blank =
        only_newlines ||
        (text.size() >= 2 && text[text.size() - 1] == '\n' &&
         text[text.size() - 2] == '\n');
    answer_trailing_blank_ = ends_with_blank;
}

void Renderer::flush_answer() {
    const std::string tail = md_.flush_turn();
    commit_answer(tail);
}

void Renderer::begin_turn(std::string_view user_prompt) {
    finalize_thought_if_active();
    flush_answer();
    md_.reset();

    in_turn_ = true;
    turn_start_ = std::chrono::steady_clock::now();
    turn_start_ts_ms_.reset();
    turn_tool_count_ = 0;
    has_usage_ = false;
    last_usage_ = core::UsageInfo{};
    turn_had_thought_block_ = false;
    tool_running_ = false;
    active_tool_label_.clear();
    active_tool_target_.clear();
    active_tool_verb_ = ToolVerb::other;

    const std::size_t cols = region_.term_cols();
    const std::string clean_prompt = safe_tool_text(user_prompt);
    std::string block = block_gap(LastBlock::prompt);
    answer_trailing_blank_ = false;

    if (theme_.ansi_enabled) {
        const std::string first_prefix = " ❯ ";
        const auto lines =
            core::wrap_to_columns(clean_prompt, cols, "   ", first_prefix);
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const std::string& line = lines[i];
            block.append(theme_.prompt_surface);
            if (i == 0 && line.rfind(first_prefix, 0) == 0) {
                block.push_back(' ');
                block.append(theme_.bold);
                block.append("❯");
                block.append(theme_.reset);
                block.append(theme_.prompt_surface);
                block.push_back(' ');
                block.append(line.substr(first_prefix.size()));
            } else {
                block.append(line);
            }
            const std::size_t width = core::utf8_display_width(line);
            if (width < cols) {
                block.append(cols - width, ' ');
            }
            block.append(theme_.reset);
            block.push_back('\n');
        }
    } else {
        const auto lines =
            core::wrap_to_columns(clean_prompt, cols, "  ", "❯ ");
        for (const auto& line : lines) {
            block.append(line);
            block.push_back('\n');
        }
    }

    region_.commit_block(block);
    any_block_emitted_ = true;
    last_block_ = LastBlock::prompt;
}

std::string Renderer::format_spinner_line() const {
    const std::string_view frame =
        kSpinnerFrames.at(spinner_idx_ % kSpinnerFrames.size());
    if (in_thought_) {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - thought_start_)
                            .count();
        std::string line;
        line.append(theme_.info);
        line.append(frame);
        line.push_back(' ');
        line.append(theme_.dim);
        line.append("Thinking… ");
        line.append(format_elapsed_tenths(ms));

        std::string_view buf = thought_buf_;
        while (!buf.empty() && (buf.back() == '\n' || buf.back() == '\r')) {
            buf.remove_suffix(1);
        }
        const std::size_t nl = buf.rfind('\n');
        if (nl != std::string_view::npos) {
            buf = buf.substr(nl + 1);
        }
        buf = trim_view(buf);
        if (!buf.empty()) {
            line.append(theme_.gutter);
            line.append("  │ ");
            line.append(theme_.muted);
            const std::size_t avail = region_.term_cols() > 16
                                          ? region_.term_cols() - 16
                                          : 8;
            line.append(clip_plain(buf, avail));
        }
        line.append(theme_.reset);
        return core::truncate_to_columns(line, region_.term_cols());
    }
    if (tool_running_) {
        ToolDisplay display;
        display.verb = active_tool_verb_;
        display.verb_label = active_tool_label_;
        display.target = active_tool_target_;
        return tool_header_line(display, true, true);
    }
    return {};
}

std::string Renderer::tool_header_line(
    const ToolDisplay& display,
    bool ok,
    bool running) const {
    std::string line;
    if (running) {
        line.append(theme_.info);
        line.append(kSpinnerFrames.at(spinner_idx_ % kSpinnerFrames.size()));
    } else {
        line.append(ok ? theme_.success : theme_.error);
        line.append("●");
    }
    line.append(theme_.reset);
    line.push_back(' ');

    const std::string label =
        display.verb_label.empty() ? std::string("Tool") : display.verb_label;
    line.append(theme_.bold);
    line.append(label);
    line.append(theme_.reset);

    if (!display.target.empty()) {
        const std::size_t cols = region_.term_cols();
        const std::size_t used =
            2 + core::utf8_display_width(label) + 2 /* parens */;
        const std::size_t avail = cols > used ? cols - used : 1;
        const std::string target = clip_plain(display.target, avail);
        line.push_back('(');
        line.append(theme_.prose);
        line.append(target);
        line.append(theme_.reset);
        line.push_back(')');
    }
    return core::truncate_to_columns(line, region_.term_cols());
}

void Renderer::update_active_spinner() {
    if (!region_.ansi_enabled()) {
        return;
    }
    const std::string line = format_spinner_line();
    if (!line.empty()) {
        region_.update_transient(line);
    }
}

void Renderer::tick_spinner() {
    if (!region_.ansi_enabled() || (!in_thought_ && !tool_running_)) {
        return;
    }
    ++spinner_idx_;
    update_active_spinner();
}

void Renderer::finalize_thought_if_active(
    std::optional<std::int64_t> event_ts_ms) {
    if (!in_thought_) {
        return;
    }
    in_thought_ = false;
    std::int64_t ms = 0;
    if (thought_start_ts_ms_.has_value() && event_ts_ms.has_value()) {
        ms = std::max<std::int64_t>(0, *event_ts_ms - *thought_start_ts_ms_);
    } else {
        ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now() - thought_start_)
                 .count();
    }
    thought_start_ts_ms_.reset();

    const std::string elapsed = format_elapsed_tenths(ms);
    const std::string content = safe_tool_text(thought_buf_);
    std::size_t step_id = 0;
    if (!content.empty()) {
        step_id = store_->add_step(
            core::StepKind::thought, "Thought for " + elapsed, content);
    }

    std::string block = block_gap(LastBlock::thought);
    if (cfg_.collapse_thinking) {
        block.append(theme_.dim);
        block.append("∴ Thought for ");
        block.append(elapsed);
        if (step_id > 0) {
            block.append("  (Ctrl+O or /expand #");
            block.append(std::to_string(step_id));
            block.push_back(')');
        }
        block.append(theme_.reset);
        block.push_back('\n');
    } else {
        block.append(theme_.dim);
        block.append("∴ Thinking (");
        block.append(elapsed);
        block.push_back(')');
        block.append(theme_.reset);
        block.push_back('\n');
        if (!content.empty()) {
            std::string prefix = std::string(theme_.border) + "  │ " +
                                 std::string(theme_.reset) + std::string(theme_.prose);
            const auto lines = core::wrap_to_columns(
                content, region_.term_cols(), prefix, prefix);
            for (const auto& line : lines) {
                block.append(line);
                block.append(theme_.reset);
                block.push_back('\n');
            }
        }
    }
    thought_buf_.clear();
    region_.commit_block(block);
    any_block_emitted_ = true;
    last_block_ = LastBlock::thought;
    turn_had_thought_block_ = true;
}

void Renderer::handle_event(const core::UiEvent& ev) {
    if (std::holds_alternative<core::SessionInit>(ev)) {
        const auto& init = std::get<core::SessionInit>(ev);
        if (!init.model.empty()) {
            active_model_ = init.model;
        }
        if (!init.tier.empty()) {
            tier_ = init.tier;
        }
        return;
    }

    if (std::holds_alternative<core::AvailableCommandsUpdate>(ev)) {
        server_commands_ = std::get<core::AvailableCommandsUpdate>(ev).commands;
        return;
    }

    if (std::holds_alternative<core::UserPrompt>(ev)) {
        const auto& up = std::get<core::UserPrompt>(ev);
        begin_turn(up.text);
        turn_start_ts_ms_ = up.ts_ms;
        return;
    }

    if (std::holds_alternative<core::ThoughtDelta>(ev)) {
        const auto& td = std::get<core::ThoughtDelta>(ev);
        if (!turn_start_ts_ms_.has_value() && td.ts_ms.has_value()) {
            turn_start_ts_ms_ = td.ts_ms;
        }
        if (!in_thought_) {
            in_thought_ = true;
            thought_start_ = std::chrono::steady_clock::now();
            thought_start_ts_ms_ = td.ts_ms;
            thought_buf_.clear();
        }
        thought_buf_.append(safe_tool_text(td.text));
        update_active_spinner();
        return;
    }

    if (std::holds_alternative<core::TextDelta>(ev)) {
        const auto& td = std::get<core::TextDelta>(ev);
        if (!turn_start_ts_ms_.has_value() && td.ts_ms.has_value()) {
            turn_start_ts_ms_ = td.ts_ms;
        }
        finalize_thought_if_active(td.ts_ms);
        tool_running_ = false;
        const std::string clean_text = safe_tool_text(td.text);
        const std::string committed = md_.feed(clean_text);
        commit_answer(committed);
        if (region_.ansi_enabled()) {
            const std::string preview = md_.transient_preview();
            if (!preview.empty()) {
                region_.update_transient(preview);
            } else {
                region_.clear_transient();
            }
        }
        return;
    }

    if (std::holds_alternative<core::ToolStart>(ev)) {
        const auto& ts = std::get<core::ToolStart>(ev);
        if (!turn_start_ts_ms_.has_value() && ts.ts_ms.has_value()) {
            turn_start_ts_ms_ = ts.ts_ms;
        }
        finalize_thought_if_active(ts.ts_ms);
        flush_answer();
        md_.reset();

        ToolInfo info;
        info.name = safe_tool_text(ts.name);
        info.title = safe_tool_text(ts.title);
        info.kind = safe_tool_text(ts.kind);
        info.target = safe_tool_text(ts.target);
        const ToolDisplay display = format_tool_display(info, cwd_);
        active_tool_verb_ = display.verb;
        active_tool_label_ = display.verb_label;
        active_tool_target_ = display.target;
        tool_running_ = true;
        update_active_spinner();
        return;
    }

    if (std::holds_alternative<core::ToolUpdate>(ev)) {
        const auto& tu = std::get<core::ToolUpdate>(ev);
        ToolInfo info;
        info.name = "";
        info.title = safe_tool_text(tu.title);
        info.kind = safe_tool_text(tu.kind);
        info.target = safe_tool_text(tu.target);
        const ToolDisplay display = format_tool_display(info, cwd_);
        if (!display.verb_label.empty() && display.verb_label != "Tool") {
            active_tool_verb_ = display.verb;
            active_tool_label_ = display.verb_label;
            active_tool_target_ = display.target;
        }
        tool_running_ = true;
        update_active_spinner();
        return;
    }

    if (std::holds_alternative<core::ToolDone>(ev)) {
        const auto& td = std::get<core::ToolDone>(ev);
        finalize_thought_if_active();
        tool_running_ = false;
        ++turn_tool_count_;

        ToolInfo info;
        info.title = safe_tool_text(td.title);
        info.kind = safe_tool_text(td.kind);
        info.target = safe_tool_text(td.target);
        // The ACP "name" is not carried on ToolDone; the title is the fallback.
        ToolDisplay display = format_tool_display(info, cwd_);
        if (display.target.empty() && !td.target.empty()) {
            display.target = core::sanitize_terminal_text(td.target);
        }

        const bool ok = (td.status == "completed");
        const std::size_t cols = region_.term_cols();

        std::string block = block_gap(
            LastBlock::tool,
            !(last_block_ == LastBlock::tool &&
              last_tool_verb_ == ToolVerb::read &&
              display.verb == ToolVerb::read));
        block.append(tool_header_line(display, ok, false));
        block.push_back('\n');

        std::string content = safe_tool_text(td.output_text);
        if (content.empty() && !td.error_message.empty()) {
            content = safe_tool_text(td.error_message);
        }

        const std::string connector_plain = "  ⎿  ";
        const std::string cont_plain = "     ";
        const std::string connector =
            std::string(theme_.gutter) + connector_plain + std::string(theme_.reset);
        const std::string cont =
            std::string(theme_.gutter) + cont_plain + std::string(theme_.reset);

        const bool diff_verb =
            (display.verb == ToolVerb::edit || display.verb == ToolVerb::write);
        if (diff_verb && !td.diffs.empty()) {
            bool first = true;
            for (const auto& raw_d : td.diffs) {
                const core::ToolDiff d = sanitize_diff(raw_d);
                DiffRenderOptions full_opts;
                full_opts.term_cols = cols;
                full_opts.max_lines = 0;
                full_opts.gutter_prefix = "";
                const std::string full_diff = format_tool_diff(
                    d, config::make_theme(config::ThemeId::none), full_opts);
                store_->add_step(
                    core::StepKind::diff,
                    "Edit " + (d.path.empty() ? display.target : d.path),
                    full_diff);

                DiffRenderOptions preview_opts;
                preview_opts.term_cols = cols;
                preview_opts.max_lines = 40;
                preview_opts.expand_step_id = 0;
                preview_opts.gutter_prefix = cont_plain;
                DiffStats stats;
                const std::string preview =
                    format_tool_diff(d, theme_, preview_opts, &stats);

                std::string rel = clean_tool_target("", d.path, cwd_);
                if (rel.empty()) {
                    rel = display.target;
                }
                if (rel.empty()) {
                    rel = "file";
                }
                block.append(first ? connector : cont);
                block.append(theme_.tool_summary);
                block.append("Updated ");
                block.append(rel);
                block.append(" (+");
                block.append(std::to_string(stats.added));
                block.append(" -");
                block.append(std::to_string(stats.removed));
                block.push_back(')');
                block.append(theme_.reset);
                block.push_back('\n');
                block.append(preview);
                first = false;
            }
        } else if (display.verb == ToolVerb::read) {
            std::size_t step_id = 0;
            if (!content.empty()) {
                step_id = store_->add_step(
                    core::StepKind::tool, "Read " + display.target, content);
            }
            const std::size_t line_count = count_text_lines(content);
            block.append(connector);
            block.append(theme_.tool_summary);
            block.append("Read ");
            block.append(std::to_string(line_count));
            block.append(line_count == 1 ? " line" : " lines");
            if (step_id > 0) {
                block.append("  (Ctrl+O or /expand #");
                block.append(std::to_string(step_id));
                block.push_back(')');
            }
            block.append(theme_.reset);
            block.push_back('\n');
        } else if (display.verb == ToolVerb::search ||
                   display.verb == ToolVerb::list) {
            std::size_t step_id = 0;
            if (!content.empty()) {
                step_id = store_->add_step(
                    core::StepKind::tool,
                    display.verb_label + " " + display.target,
                    content);
            }
            const std::size_t found = count_text_lines(content);
            block.append(connector);
            block.append(theme_.tool_summary);
            block.append("Found ");
            block.append(std::to_string(found));
            block.append(" matches");
            if (step_id > 0) {
                block.append("  (Ctrl+O or /expand #");
                block.append(std::to_string(step_id));
                block.push_back(')');
            }
            block.append(theme_.reset);
            block.push_back('\n');
        } else {
            std::size_t step_id = 0;
            if (!content.empty()) {
                step_id = store_->add_step(
                    core::StepKind::tool,
                    display.verb_label + " " + display.target,
                    content);
            }
            const int exit_code = detect_exit_code(content);
            std::size_t total_lines = 0;
            const std::size_t cap = static_cast<std::size_t>(
                std::max(1, cfg_.max_preview_lines));
            std::vector<std::string> preview =
                meaningful_preview_lines(content, cap, total_lines);

            if (preview.empty() && exit_code < 0) {
                block.append(connector);
                block.append(theme_.tool_summary);
                block.append("Done");
                block.append(theme_.reset);
                block.push_back('\n');
            }
            for (std::size_t i = 0; i < preview.size(); ++i) {
                block.append(i == 0 ? connector : cont);
                block.append(theme_.muted);
                block.append(clip_plain(preview[i], cols > 5 ? cols - 5 : 1));
                block.append(theme_.reset);
                block.push_back('\n');
            }
            const std::size_t remaining =
                total_lines > preview.size() ? total_lines - preview.size() : 0;
            if (remaining > 0) {
                block.append(cont);
                block.append(theme_.muted);
                block.append("… +");
                block.append(std::to_string(remaining));
                block.append(" lines");
                if (step_id > 0) {
                    block.append(" (/expand #");
                    block.append(std::to_string(step_id));
                    block.push_back(')');
                }
                block.append(theme_.reset);
                block.push_back('\n');
            }
            if (exit_code >= 0) {
                block.append(preview.empty() ? connector : cont);
                block.append(theme_.error);
                block.append("exit ");
                block.append(std::to_string(exit_code));
                block.append(theme_.reset);
                block.push_back('\n');
            }
        }

        region_.commit_block(block);
        any_block_emitted_ = true;
        last_block_ = LastBlock::tool;
        last_tool_verb_ = display.verb;
        md_.reset();
        return;
    }

    if (std::holds_alternative<core::PlanUpdate>(ev)) {
        finalize_thought_if_active();
        flush_answer();
        const auto& pu = std::get<core::PlanUpdate>(ev);
        if (pu.entries.empty()) {
            return;
        }
        std::string block = block_gap(LastBlock::notice);
        block.append(theme_.dim);
        block.append("Plan");
        block.append(theme_.reset);
        block.push_back('\n');
        for (const auto& entry : pu.entries) {
            std::string_view mark = "○";
            std::string_view color = theme_.muted;
            if (entry.status == "completed") {
                mark = "●";
                color = theme_.success;
            } else if (entry.status == "in_progress") {
                mark = "◐";
                color = theme_.info;
            }
            std::string prefix = "  ";
            prefix.append(color);
            prefix.append(mark);
            prefix.push_back(' ');
            prefix.append(theme_.reset);
            prefix.append(theme_.prose);
            const auto lines = core::wrap_to_columns(
                safe_tool_text(entry.content),
                region_.term_cols(),
                "    ",
                prefix);
            for (const auto& line : lines) {
                block.append(line);
                block.append(theme_.reset);
                block.push_back('\n');
            }
        }
        region_.commit_block(block);
        any_block_emitted_ = true;
        last_block_ = LastBlock::notice;
        return;
    }

    if (std::holds_alternative<core::UsageUpdate>(ev)) {
        last_usage_ = std::get<core::UsageUpdate>(ev).usage;
        has_usage_ = true;
        return;
    }

    if (std::holds_alternative<core::TurnComplete>(ev)) {
        const auto& tc = std::get<core::TurnComplete>(ev);
        finalize_thought_if_active(tc.ts_ms);
        tool_running_ = false;
        flush_answer();

        if (!tc.model.empty()) {
            active_model_ = tc.model;
        }
        std::int64_t elapsed_ms = tc.elapsed_ms;
        if (elapsed_ms <= 0 && turn_start_ts_ms_.has_value() && tc.ts_ms.has_value()) {
            elapsed_ms = std::max<std::int64_t>(0, *tc.ts_ms - *turn_start_ts_ms_);
        } else if (elapsed_ms <= 0 && in_turn_) {
            elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - turn_start_)
                             .count();
        }
        in_turn_ = false;
        turn_start_ts_ms_.reset();

        core::UsageInfo u = last_usage_;
        bool show_usage = has_usage_;
        if (tc.usage.has_value()) {
            u = *tc.usage;
            last_usage_ = u;
            has_usage_ = true;
            show_usage = true;
        }

        if (!turn_had_thought_block_ && u.thinking_tokens > 0) {
            const std::string note = "Used " +
                std::to_string(u.thinking_tokens) +
                " thinking tokens (not streamed by server)";
            const std::size_t step_id =
                store_->add_step(core::StepKind::thought, note, "");
            std::string thought = block_gap(LastBlock::thought);
            thought.append(theme_.dim);
            if (cfg_.collapse_thinking) {
                thought.append("∴ Thought");
                if (step_id > 0) {
                    thought.append("  (Ctrl+O or /expand #");
                    thought.append(std::to_string(step_id));
                    thought.push_back(')');
                }
            } else {
                thought.append("∴ ");
                thought.append(note);
            }
            thought.append(theme_.reset);
            thought.push_back('\n');
            region_.commit_block(thought);
            any_block_emitted_ = true;
            last_block_ = LastBlock::thought;
            turn_had_thought_block_ = true;
        }

        const bool ok = (tc.stop_reason != "error" &&
                         tc.stop_reason != "cancelled" &&
                         tc.stop_reason != "refusal");
        std::string footer = block_gap(LastBlock::footer);
        footer.append("  ");
        footer.append(ok ? theme_.success : theme_.error);
        footer.append(ok ? "✓" : "✗");
        footer.append(theme_.reset);
        footer.append(theme_.dim);
        footer.push_back(' ');
        if (tc.stop_reason == "cancelled") {
            footer.append("Cancelled · ");
        } else if (tc.stop_reason == "error") {
            footer.append("Error · ");
        } else if (tc.stop_reason == "refusal") {
            footer.append("Refused · ");
        }
        footer.append(format_elapsed_tenths(elapsed_ms));
        footer.append(" · ");
        footer.append(std::to_string(turn_tool_count_));
        footer.append(turn_tool_count_ == 1 ? " tool" : " tools");

        if (show_usage && u.has_token_breakdown) {
            footer.append(" · ");
            footer.append(format_compact(u.input_tokens));
            footer.append(" in / ");
            footer.append(format_compact(u.output_tokens));
            footer.append(" out");
            if (u.cache_read_tokens > 0) {
                footer.append(" / ");
                footer.append(format_compact(u.cache_read_tokens));
                footer.append(" cache");
            }
        }
        if (u.thinking_tokens > 0) {
            footer.append(" · ");
            footer.append(format_compact(u.thinking_tokens));
            footer.append(" thought");
        }
        if (u.context_size > 0) {
            const double pct =
                (static_cast<double>(u.context_used) * 100.0) /
                static_cast<double>(u.context_size);
            std::ostringstream pct_ss;
            pct_ss << std::fixed << std::setprecision(1) << pct;
            footer.append(" · ctx ");
            footer.append(pct_ss.str());
            footer.push_back('%');
        }
        if (!active_model_.empty()) {
            footer.append(" · ");
            footer.append(safe_tool_text(active_model_));
        }
        footer.append(theme_.reset);
        footer.push_back('\n');

        if (!tc.error_message.empty() && tc.stop_reason == "error") {
            footer.append("  ");
            footer.append(theme_.error);
            footer.append(safe_tool_text(tc.error_message));
            footer.append(theme_.reset);
            footer.push_back('\n');
        }
        region_.commit_block(footer);
        any_block_emitted_ = true;
        last_block_ = LastBlock::footer;
        return;
    }

    if (std::holds_alternative<core::AuthRequired>(ev)) {
        finalize_thought_if_active();
        tool_running_ = false;
        flush_answer();
        render_notice(std::get<core::AuthRequired>(ev).message, true);
        return;
    }

    if (std::holds_alternative<core::ProtocolWarning>(ev)) {
        render_notice(
            "Protocol warning: " + std::get<core::ProtocolWarning>(ev).message,
            true);
        return;
    }

    if (std::holds_alternative<core::SessionError>(ev)) {
        finalize_thought_if_active();
        tool_running_ = false;
        flush_answer();
        render_notice("Session error: " + std::get<core::SessionError>(ev).message, true);
        return;
    }
}

void Renderer::render_permission_prompt(
    const core::PermissionRequest& req,
    bool expanded) {
    finalize_thought_if_active();
    tool_running_ = false;
    flush_answer();

    const std::size_t cols = region_.term_cols();
    const std::string bar =
        std::string(theme_.permission) + "┃" + std::string(theme_.reset);
    const std::string bar_prefix =
        bar + " " + std::string(theme_.prose);

    ToolInfo info;
    info.title = safe_tool_text(req.tool_title);
    info.kind = safe_tool_text(req.tool_kind);
    ToolDisplay display = format_tool_display(info, cwd_);

    std::string block = block_gap(LastBlock::permission);
    block.append(bar);
    block.push_back(' ');
    block.append(theme_.permission);
    block.append("Permission Required");
    block.append(theme_.reset);
    block.append(" · ");
    block.append(theme_.bold);
    block.append(display.verb_label.empty() ? "Tool" : display.verb_label);
    block.append(theme_.reset);
    if (!display.target.empty()) {
        block.push_back('(');
        block.append(theme_.prose);
        block.append(display.target);
        block.append(theme_.reset);
        block.push_back(')');
    }
    block.push_back('\n');

    if (!req.diffs.empty()) {
        for (const auto& raw_d : req.diffs) {
            const core::ToolDiff d = sanitize_diff(raw_d);
            DiffRenderOptions opts;
            opts.term_cols = cols;
            opts.max_lines = expanded ? 0 : 20;
            opts.gutter_prefix = bar + " ";
            block.append(format_tool_diff(d, theme_, opts));
        }
    } else if (!req.preview.empty()) {
        const auto lines = split_lines_view(safe_tool_text(req.preview));
        const std::size_t cap =
            expanded ? lines.size() : std::min<std::size_t>(lines.size(), 6);
        for (std::size_t i = 0; i < cap; ++i) {
            const auto wrapped = core::wrap_to_columns(
                lines[i], cols, bar_prefix, bar_prefix);
            for (const auto& w : wrapped) {
                block.append(w);
                block.append(theme_.reset);
                block.push_back('\n');
            }
        }
        if (!expanded && lines.size() > cap) {
            block.append(bar_prefix);
            block.append(theme_.muted);
            block.append("… +");
            block.append(std::to_string(lines.size() - cap));
            block.append(" lines (press [v] to expand)");
            block.append(theme_.reset);
            block.push_back('\n');
        }
    }

    const std::string keys =
        "[y] Allow once   [a] Allow always   [n] Deny   "
        "[v] Full preview   [Esc] Cancel";
    const auto key_lines =
        core::wrap_to_columns(keys, cols, bar_prefix, bar_prefix);
    for (const auto& line : key_lines) {
        block.append(line);
        block.append(theme_.reset);
        block.push_back('\n');
    }

    region_.commit_block(block);
    any_block_emitted_ = true;
    last_block_ = LastBlock::permission;
}

void Renderer::commit_permission_audit(std::string_view summary_line) {
    const bool ok = summary_line.find("Allowed") != std::string_view::npos;
    std::string line;
    line.append(theme_.gutter);
    line.append("  ⎿  ");
    line.append(theme_.reset);
    line.append(ok ? theme_.success : theme_.error);
    line.append(safe_tool_text(summary_line));
    line.append(theme_.reset);
    line.push_back('\n');
    region_.commit_block(line);
    any_block_emitted_ = true;
    last_block_ = LastBlock::permission;
}

void Renderer::render_expanded_step(const core::ArchivedStep& step) {
    const std::size_t cols = region_.term_cols();
    const std::string title = safe_tool_text(step.title);
    std::string block = block_gap(LastBlock::notice);
    const bool thought = step.kind == core::StepKind::thought;
    if (thought) {
        block.append(theme_.dim);
        if (title.rfind("Thought for ", 0) == 0) {
            block.append("∴ Thinking (");
            block.append(title.substr(12));
            block.push_back(')');
        } else {
            block.append("∴ ");
            block.append(title);
        }
        block.append(theme_.reset);
        block.push_back('\n');
    } else {
        block.append(theme_.dim);
        block.append("▾ Step #");
        block.append(std::to_string(step.id));
        block.append(": ");
        block.append(theme_.reset);
        block.append(theme_.bold);
        block.append(title);
        block.append(theme_.reset);
        block.push_back('\n');
    }

    const std::string prefix = std::string(theme_.border) + "  │ " +
                               std::string(theme_.reset);
    const auto lines = split_lines_view(safe_tool_text(step.content));
    if (step.kind == core::StepKind::diff) {
        for (const auto& line : lines) {
            std::string styled = prefix;
            if (!line.empty() && line[0] == '+') {
                styled.append(theme_.diff_add);
            } else if (!line.empty() && line[0] == '-') {
                styled.append(theme_.diff_del);
            } else if (!line.empty() && line[0] == '@') {
                styled.append(theme_.info);
            } else {
                styled.append(theme_.muted);
            }
            styled.append(line);
            styled.append(theme_.reset);
            block.append(core::truncate_to_columns(styled, cols));
            block.push_back('\n');
        }
    } else {
        const std::string content_prefix =
            prefix + (thought ? std::string(theme_.prose) : std::string(theme_.muted));
        for (const auto& line : lines) {
            const auto wrapped =
                core::wrap_to_columns(line, cols, content_prefix, content_prefix);
            for (const auto& w : wrapped) {
                block.append(w);
                block.append(theme_.reset);
                block.push_back('\n');
            }
        }
    }
    region_.commit_block(block);
    any_block_emitted_ = true;
    last_block_ = LastBlock::notice;
}

void Renderer::render_logs(const std::vector<std::string>& lines) {
    if (lines.empty()) {
        render_notice("No stderr logs buffered.");
        return;
    }
    const std::size_t cols = region_.term_cols();
    std::string block = block_gap(LastBlock::notice);
    block.append(theme_.dim);
    block.append("▾ Buffered stderr (");
    block.append(std::to_string(lines.size()));
    block.append(" lines)");
    block.append(theme_.reset);
    block.push_back('\n');
    const std::string prefix = std::string(theme_.border) + "  │ " +
                               std::string(theme_.reset) + std::string(theme_.muted);
    for (const auto& ln : lines) {
        const auto wrapped = core::wrap_to_columns(
            safe_tool_text(ln), cols, prefix, prefix);
        for (const auto& w : wrapped) {
            block.append(w);
            block.append(theme_.reset);
            block.push_back('\n');
        }
    }
    region_.commit_block(block);
    any_block_emitted_ = true;
    last_block_ = LastBlock::notice;
}

void Renderer::render_notice(std::string_view text, bool is_error) {
    const std::size_t cols = region_.term_cols();
    const std::string clean = safe_tool_text(text);
    const auto lines = core::wrap_to_columns(clean, cols);
    std::string block = block_gap(LastBlock::notice);
    for (const auto& line : lines) {
        block.append(is_error ? theme_.error : theme_.info);
        block.append(line);
        block.append(theme_.reset);
        block.push_back('\n');
    }
    region_.commit_block(block);
    any_block_emitted_ = true;
    last_block_ = LastBlock::notice;
}

}  // namespace agy::render
