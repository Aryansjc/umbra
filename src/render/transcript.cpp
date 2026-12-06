#include "transcript.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>

#include "diff_formatter.hpp"
#include "tool_format.hpp"
#include "utf8_width.hpp"

namespace agy::render {

namespace {

std::string sanitized(std::string_view text) {
    return core::sanitize_terminal_text(text);
}

std::size_t block_bytes(const TranscriptBlock& block) {
    std::size_t bytes = block.text.size() + 64;
    for (const auto& item : block.items) {
        bytes += item.verb.size() + item.target.size() + item.body.size() +
                 item.title.size() + 64;
        for (const auto& diff : item.diffs) {
            bytes += diff.path.size() + diff.old_text.size() + diff.new_text.size() + 32;
        }
    }
    return bytes;
}

std::string plural(std::size_t count, std::string_view singular) {
    std::string out = std::to_string(count);
    out.push_back(' ');
    out.append(singular);
    if (count != 1) {
        out.push_back('s');
    }
    return out;
}

}  // namespace

std::string_view mode_id(TurnMode mode) noexcept {
    switch (mode) {
        case TurnMode::accept_edits: return "accept-edits";
        case TurnMode::auto_mode: return "auto";
        case TurnMode::plan: return "plan";
        case TurnMode::build:
        default: return "default";
    }
}

std::string_view mode_label(TurnMode mode) noexcept {
    switch (mode) {
        case TurnMode::accept_edits: return "Accept edits";
        case TurnMode::auto_mode: return "Auto";
        case TurnMode::plan: return "Plan";
        case TurnMode::build:
        default: return "Build";
    }
}

TurnMode mode_from_id(std::string_view id) noexcept {
    if (id == "accept-edits") return TurnMode::accept_edits;
    if (id == "auto") return TurnMode::auto_mode;
    if (id == "plan") return TurnMode::plan;
    return TurnMode::build;
}

std::string format_activity_counts(const ActivityCounts& counts) {
    std::vector<std::string> parts;
    if (counts.commands > 0) {
        parts.push_back(plural(counts.commands, "command"));
    }
    if (counts.edits > 0) {
        parts.push_back(plural(counts.edits, "edit"));
    }
    if (counts.thoughts > 0) {
        parts.push_back(plural(counts.thoughts, "thought"));
    }
    if (counts.tools > 0) {
        parts.push_back(plural(counts.tools, "tool"));
    }
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) {
            out.append(", ");
        }
        out.append(parts[i]);
    }
    return out;
}

ActivityCounts TranscriptBlock::counts() const noexcept {
    ActivityCounts c;
    for (const auto& item : items) {
        switch (item.kind) {
            case ActivityKind::thought: ++c.thoughts; break;
            case ActivityKind::command: ++c.commands; break;
            case ActivityKind::edit: ++c.edits; break;
            case ActivityKind::tool: ++c.tools; break;
        }
    }
    return c;
}

Transcript::Transcript(std::string cwd) : cwd_(std::move(cwd)) {}

void Transcript::clear() {
    blocks_.clear();
    modified_files_.clear();
    next_id_ = 1;
    total_bytes_ = 0;
    turn_count_ = 0;
    activity_open_ = false;
    assistant_open_ = false;
    thought_open_ = false;
    thought_block_id_ = 0;
    thought_item_index_ = 0;
}

void Transcript::push_block(TranscriptBlock block) {
    block.id = next_id_++;
    total_bytes_ += block_bytes(block);
    blocks_.push_back(std::move(block));
    enforce_caps();
}

void Transcript::enforce_caps() {
    while (blocks_.size() > kMaxBlocks ||
           (total_bytes_ > kMaxBytes && blocks_.size() > 1)) {
        total_bytes_ = total_bytes_ > block_bytes(blocks_.front())
                           ? total_bytes_ - block_bytes(blocks_.front())
                           : 0;
        blocks_.pop_front();
    }
    if (thought_open_ && blocks_.empty()) {
        thought_open_ = false;
        thought_block_id_ = 0;
    }
}

TranscriptBlock& Transcript::open_activity() {
    if (!activity_open_ || blocks_.empty() ||
        blocks_.back().kind != TranscriptBlock::Kind::activity) {
        TranscriptBlock block;
        block.kind = TranscriptBlock::Kind::activity;
        push_block(std::move(block));
        activity_open_ = true;
    }
    return blocks_.back();
}

TranscriptBlock& Transcript::ensure_assistant() {
    if (!assistant_open_ || blocks_.empty() ||
        blocks_.back().kind != TranscriptBlock::Kind::assistant) {
        TranscriptBlock block;
        block.kind = TranscriptBlock::Kind::assistant;
        push_block(block);
        assistant_open_ = true;
    }
    return blocks_.back();
}

void Transcript::append_user(std::string_view prompt) {
    close_activity();
    assistant_open_ = false;
    thought_open_ = false;
    TranscriptBlock block;
    block.kind = TranscriptBlock::Kind::user;
    block.text = sanitized(prompt);
    push_block(std::move(block));
}

void Transcript::append_assistant_delta(std::string_view text) {
    close_activity();
    thought_open_ = false;
    TranscriptBlock& block = ensure_assistant();
    const std::string clean = sanitized(text);
    block.text.append(clean);
    total_bytes_ += clean.size();
}

void Transcript::append_notice(std::string_view text, bool failed) {
    close_activity();
    assistant_open_ = false;
    thought_open_ = false;
    TranscriptBlock block;
    block.kind = TranscriptBlock::Kind::notice;
    block.text = sanitized(text);
    block.failed = failed;
    push_block(std::move(block));
}

void Transcript::begin_thought() {
    if (thought_open_) {
        return;
    }
    assistant_open_ = false;
    TranscriptBlock& activity = open_activity();
    ActivityItem item;
    item.kind = ActivityKind::thought;
    item.verb = "Thought";
    item.title = "Thought";
    activity.items.push_back(std::move(item));
    thought_open_ = true;
    thought_block_id_ = activity.id;
    thought_item_index_ = activity.items.size() - 1;
    activity.running = true;
}

void Transcript::append_thought_delta(std::string_view text) {
    if (!thought_open_) {
        begin_thought();
    }
    TranscriptBlock* block = nullptr;
    for (auto& candidate : blocks_) {
        if (candidate.id == thought_block_id_) {
            block = &candidate;
            break;
        }
    }
    if (block == nullptr || thought_item_index_ >= block->items.size()) {
        begin_thought();
        return;
    }
    const std::string clean = sanitized(text);
    block->items[thought_item_index_].body.append(clean);
    total_bytes_ += clean.size();
}

void Transcript::end_thought() { thought_open_ = false; }

void Transcript::set_activity_running(bool running) {
    if (running) {
        open_activity().running = true;
        return;
    }
    if (!blocks_.empty() && blocks_.back().kind == TranscriptBlock::Kind::activity) {
        blocks_.back().running = false;
    }
}

void Transcript::close_activity() {
    if (activity_open_) {
        if (!blocks_.empty() && blocks_.back().kind == TranscriptBlock::Kind::activity) {
            blocks_.back().running = false;
        }
        activity_open_ = false;
    }
    thought_open_ = false;
}

std::string Transcript::display_target(
    std::string_view title,
    std::string_view target) const {
    std::string clean = clean_tool_target(title, target, cwd_);
    if (clean.empty()) {
        clean = clean_tool_target("", target, cwd_);
    }
    if (clean.empty()) {
        clean = std::string(target);
    }
    return clean;
}

void Transcript::add_tool_start(const core::ToolStart& start) {
    (void)start;
    assistant_open_ = false;
    set_activity_running(true);
}

void Transcript::add_tool_done(const core::ToolDone& done) {
    assistant_open_ = false;
    end_thought();

    ToolInfo info;
    info.title = sanitized(done.title);
    info.kind = sanitized(done.kind);
    info.target = sanitized(done.target);
    ToolDisplay display = format_tool_display(info, cwd_);
    std::string target = display_target(done.title, done.target);
    if (!done.diffs.empty() && !done.diffs.front().path.empty()) {
        const std::string diff_target = display_target("", done.diffs.front().path);
        if (!diff_target.empty()) {
            target = diff_target;
        }
    }
    if (target.empty()) {
        target = sanitized(done.title);
    }

    ActivityItem item;
    item.verb = display.verb_label;
    item.target = target;
    item.body = sanitized(done.output_text);
    if (item.body.empty() && !done.error_message.empty()) {
        item.body = sanitized(done.error_message);
    }
    item.lines = count_text_lines(item.body);
    item.ok = done.status == "completed";
    item.title = item.verb;
    if (!item.target.empty()) {
        item.title.push_back('(');
        item.title.append(item.target);
        item.title.push_back(')');
    }

    switch (display.verb) {
        case ToolVerb::bash:
            item.kind = ActivityKind::command;
            break;
        case ToolVerb::edit:
        case ToolVerb::write:
            item.kind = ActivityKind::edit;
            break;
        default:
            item.kind = ActivityKind::tool;
            break;
    }

    for (const auto& raw : done.diffs) {
        core::ToolDiff diff;
        diff.path = sanitized(raw.path);
        diff.old_text = sanitized(raw.old_text);
        diff.new_text = sanitized(raw.new_text);
        diff.has_old_text = raw.has_old_text;
        item.diffs.push_back(diff);
        if (item.target.empty() && !diff.path.empty()) {
            item.target = display_target("", diff.path);
        }
        if (item.kind == ActivityKind::edit) {
            DiffRenderOptions stats_opts;
            stats_opts.term_cols = 120;
            stats_opts.max_lines = 0;
            stats_opts.gutter_prefix.clear();
            DiffStats stats;
            (void)format_tool_diff(diff, config::make_theme(config::ThemeId::none),
                                   stats_opts, &stats);
            item.added += stats.added;
            item.removed += stats.removed;
            record_modified_file(diff);
        }
    }

    TranscriptBlock& activity = open_activity();
    activity.items.push_back(std::move(item));
    activity.running = false;
}

void Transcript::record_modified_file(const core::ToolDiff& diff) {
    if (diff.path.empty()) {
        return;
    }
    const std::string path = display_target("", diff.path);
    if (path.empty()) {
        return;
    }
    DiffRenderOptions opts;
    opts.term_cols = 120;
    opts.max_lines = 0;
    opts.gutter_prefix.clear();
    DiffStats stats;
    (void)format_tool_diff(diff, config::make_theme(config::ThemeId::none), opts, &stats);

    for (auto& file : modified_files_) {
        if (file.path == path) {
            file.added += stats.added;
            file.removed += stats.removed;
            return;
        }
    }
    modified_files_.push_back(ModifiedFile{path, stats.added, stats.removed});
}

void Transcript::append_turn_footer(
    TurnMode mode,
    std::string model,
    double elapsed_s,
    const core::UsageInfo& usage) {
    close_activity();
    assistant_open_ = false;
    thought_open_ = false;

    TranscriptBlock block;
    block.kind = TranscriptBlock::Kind::footer;
    block.mode = mode;
    block.model = sanitized(model);
    block.elapsed_s = std::max(0.0, elapsed_s);
    block.output_tokens = usage.output_tokens > 0
                              ? static_cast<std::size_t>(usage.output_tokens)
                              : 0;
    if (block.output_tokens > 0 && block.elapsed_s > 0.05) {
        block.tok_per_sec = static_cast<double>(block.output_tokens) / block.elapsed_s;
    }
    push_block(std::move(block));
    ++turn_count_;
}

bool Transcript::toggle_latest_activity() {
    for (auto it = blocks_.rbegin(); it != blocks_.rend(); ++it) {
        if (it->kind == TranscriptBlock::Kind::activity) {
            it->expanded = !it->expanded;
            return true;
        }
    }
    return false;
}

bool Transcript::toggle_activity(std::size_t id, std::optional<bool> expanded) {
    for (auto& block : blocks_) {
        if (block.id != id || block.kind != TranscriptBlock::Kind::activity) {
            continue;
        }
        block.expanded = expanded.value_or(!block.expanded);
        return true;
    }
    return false;
}

const TranscriptBlock* Transcript::find_block(std::size_t id) const {
    for (const auto& block : blocks_) {
        if (block.id == id) {
            return &block;
        }
    }
    return nullptr;
}

const TranscriptBlock* Transcript::latest_assistant() const {
    for (auto it = blocks_.rbegin(); it != blocks_.rend(); ++it) {
        if (it->kind == TranscriptBlock::Kind::assistant) {
            return &*it;
        }
    }
    return nullptr;
}

const TranscriptBlock* Transcript::latest_activity() const {
    for (auto it = blocks_.rbegin(); it != blocks_.rend(); ++it) {
        if (it->kind == TranscriptBlock::Kind::activity) {
            return &*it;
        }
    }
    return nullptr;
}

const TranscriptBlock* Transcript::latest_footer() const {
    for (auto it = blocks_.rbegin(); it != blocks_.rend(); ++it) {
        if (it->kind == TranscriptBlock::Kind::footer) {
            return &*it;
        }
    }
    return nullptr;
}

}  // namespace agy::render
