#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "events.hpp"
#include "theme.hpp"

namespace agy::render {

struct DiffRenderOptions {
    std::size_t term_cols{80};
    std::size_t max_lines{40};
    std::size_t context_lines{3};
    std::size_t expand_step_id{0};
    std::string gutter_prefix{"│   "};
};

struct DiffStats {
    std::size_t added{0};
    std::size_t removed{0};
};

/// Build and render minimal Myers/LCS unified diff with 3-line context and optional line cap.
/// When stats_out is non-null, receives the total added/removed line counts.
std::string format_tool_diff(
    const core::ToolDiff& diff,
    const config::Theme& theme,
    const DiffRenderOptions& opts = {},
    DiffStats* stats_out = nullptr);

}  // namespace agy::render
