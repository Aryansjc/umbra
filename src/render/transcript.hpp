#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "events.hpp"
#include "theme.hpp"

namespace agy::render {

enum class TurnMode : std::uint8_t { build, accept_edits, auto_mode, plan };

std::string_view mode_id(TurnMode mode) noexcept;
std::string_view mode_label(TurnMode mode) noexcept;
TurnMode mode_from_id(std::string_view id) noexcept;

enum class ActivityKind : std::uint8_t { thought, command, edit, tool };

struct ActivityItem {
    ActivityKind kind{ActivityKind::tool};
    std::string verb;      ///< Read / List / Search / Bash / Edit / Write
    std::string target;    ///< relative path or command line
    std::string body;      ///< archived output / thought text
    std::string title;     ///< e.g. "Read(README.md)"
    std::vector<core::ToolDiff> diffs;
    std::size_t lines{0};
    std::size_t added{0};
    std::size_t removed{0};
    bool ok{true};
};

struct ActivityCounts {
    std::size_t commands{0};
    std::size_t edits{0};
    std::size_t thoughts{0};
    std::size_t tools{0};

    bool empty() const noexcept {
        return commands == 0 && edits == 0 && thoughts == 0 && tools == 0;
    }
};

/// Exact OpenCode-style pluralization: "2 commands, 1 edit, 3 thoughts, 1 tool".
std::string format_activity_counts(const ActivityCounts& counts);

struct TranscriptBlock {
    enum class Kind : std::uint8_t {
        user,
        assistant,
        activity,
        footer,
        notice
    };

    Kind kind{Kind::notice};
    std::size_t id{0};
    std::string text;
    std::vector<ActivityItem> items;
    bool expanded{false};
    bool running{false};
    bool failed{false};

    TurnMode mode{TurnMode::build};
    std::string model;
    double elapsed_s{0.0};
    double tok_per_sec{0.0};
    std::size_t output_tokens{0};

    ActivityCounts counts() const noexcept;
};

struct ModifiedFile {
    std::string path;
    std::size_t added{0};
    std::size_t removed{0};
};

/// Bounded structured conversation model. All payloads are sanitized at
/// ingestion so escape sequences from the backend can never reach the screen.
class Transcript {
public:
    static constexpr std::size_t kMaxBlocks = 400;
    static constexpr std::size_t kMaxBytes = 8U * 1024U * 1024U;

    explicit Transcript(std::string cwd = {});

    void clear();
    void set_cwd(std::string cwd) { cwd_ = std::move(cwd); }

    void append_user(std::string_view prompt);
    void append_assistant_delta(std::string_view text);
    void append_notice(std::string_view text, bool failed = false);

    void begin_thought();
    void append_thought_delta(std::string_view text);
    void end_thought();

    /// Mark the open activity group as running/settled.
    void set_activity_running(bool running);
    bool has_open_activity() const noexcept { return activity_open_; }

    /// Close the activity group so the next non-prose event starts a new one.
    void close_activity();

    void add_tool_done(const core::ToolDone& done);
    void add_tool_start(const core::ToolStart& start);

    void append_turn_footer(
        TurnMode mode,
        std::string model,
        double elapsed_s,
        const core::UsageInfo& usage);

    bool toggle_latest_activity();
    bool toggle_activity(std::size_t id, std::optional<bool> expanded = std::nullopt);
    bool expand_activity(std::size_t id) { return toggle_activity(id, true); }
    bool collapse_activity(std::size_t id) { return toggle_activity(id, false); }

    const std::deque<TranscriptBlock>& blocks() const noexcept { return blocks_; }
    const TranscriptBlock* find_block(std::size_t id) const;
    const TranscriptBlock* latest_assistant() const;
    const TranscriptBlock* latest_activity() const;
    const TranscriptBlock* latest_footer() const;

    const std::vector<ModifiedFile>& modified_files() const noexcept { return modified_files_; }
    std::size_t total_bytes() const noexcept { return total_bytes_; }
    std::size_t turn_count() const noexcept { return turn_count_; }

private:
    TranscriptBlock& open_activity();
    TranscriptBlock& ensure_assistant();
    void push_block(TranscriptBlock block);
    void enforce_caps();
    void record_modified_file(const core::ToolDiff& diff);
    std::string display_target(std::string_view title, std::string_view target) const;

    std::deque<TranscriptBlock> blocks_;
    std::vector<ModifiedFile> modified_files_;
    std::string cwd_;
    std::size_t next_id_{1};
    std::size_t total_bytes_{0};
    std::size_t turn_count_{0};
    bool activity_open_{false};
    bool assistant_open_{false};
    bool thought_open_{false};
    std::size_t thought_block_id_{0};
    std::size_t thought_item_index_{0};
};

}  // namespace agy::render
