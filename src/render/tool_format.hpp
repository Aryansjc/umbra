#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace agy::render {

/// Canonical Claude Code-style tool verbs.
enum class ToolVerb : std::uint8_t { read, edit, write, bash, search, list, other };

struct ToolInfo {
    std::string name;
    std::string title;
    std::string kind;
    std::string target;
};

struct ToolDisplay {
    ToolVerb verb{ToolVerb::other};
    std::string verb_label;
    std::string target;
};

/// Normalize a tool's raw ACP name/title/kind into a canonical verb.
ToolVerb classify_tool(std::string_view name, std::string_view title, std::string_view kind) noexcept;

/// Human-readable verb label ("Read", "Edit", "Write", "Bash", "Search", "List").
std::string_view tool_verb_label(ToolVerb verb);

/// Strip the session cwd prefix, collapse "./", and deduplicate against the title.
/// Returns an empty string when no meaningful target exists.
std::string clean_tool_target(
    std::string_view title,
    std::string_view target,
    std::string_view cwd);

/// Full header description: canonical verb + cleaned target.
ToolDisplay format_tool_display(const ToolInfo& info, std::string_view cwd);

/// Count physical lines in a tool output blob.
std::size_t count_text_lines(std::string_view text) noexcept;

/// Detect an exit status mentioned in a tool output/error message ("exit status 2").
/// Returns -1 when no status is present.
int detect_exit_code(std::string_view text) noexcept;

}  // namespace agy::render
