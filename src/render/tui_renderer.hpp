#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "command_palette.hpp"
#include "events.hpp"
#include "screen_buffer.hpp"
#include "theme.hpp"
#include "transcript.hpp"
#include "tui_layout.hpp"
#include "tui_overlay.hpp"

namespace agy::render {

struct TuiViewState {
    std::string cwd;
    std::string git_branch;
    std::string session_title;
    std::string tier;
    bool remote_control_active{false};
    std::string remote_instance;

    TurnMode mode{TurnMode::build};
    std::string submode;
    std::string model;
    std::string provider{"Antigravity"};
    std::string effort{"high"};

    std::string prompt_text;
    std::size_t prompt_cursor{0};
    bool composer_focused{true};

    /// Number of visual transcript rows scrolled up from the bottom.
    std::size_t scroll_lines{0};
    /// True while the transcript follows new output at the bottom.
    bool auto_follow{true};
    bool show_thoughts{true};

    std::size_t context_used{0};
    std::size_t context_size{0};
    std::size_t spinner_index{0};

    bool sidebar_enabled{true};
    bool busy{false};

    const core::PermissionRequest* permission{nullptr};
    bool permission_expanded{false};
};

struct HitRegion {
    std::size_t x{0};
    std::size_t y{0};
    std::size_t w{0};
    std::size_t activity_id{0};
};

struct JumpRegion {
    std::size_t x{0};
    std::size_t y{0};
    std::size_t w{0};
    bool visible{false};
};

struct ComposerLine {
    std::string text;
    std::size_t start_byte{0};
};

struct ComposerLayout {
    std::vector<ComposerLine> lines;
    std::size_t cursor_line{0};
    std::size_t cursor_col{0};
    std::size_t text_rows{1};
};

struct TuiFrameInfo {
    std::size_t total_lines{0};
    std::size_t max_scroll{0};
    std::size_t composer_text_rows{1};
    std::vector<HitRegion> activity_hits;
    JumpRegion jump;
    Rect palette_rect;
    Rect completion_rect;
};

std::string format_comma_tokens(std::size_t value);
std::string format_compact_tokens(std::size_t value);
int usage_percent(std::size_t used, std::size_t size) noexcept;
double tokens_per_second(std::size_t output_tokens, double elapsed_s) noexcept;
std::string shorten_cwd(std::string_view cwd, std::string_view home);

/// Composer hard-wrap (character boundaries) with cursor mapping.
ComposerLayout layout_composer(
    std::string_view text,
    std::size_t cursor_byte,
    std::size_t width);

class TuiRenderer {
public:
    explicit TuiRenderer(config::UiPalette palette = config::make_ui_palette());

    const config::UiPalette& palette() const noexcept { return palette_; }

    TuiFrameInfo draw(
        ScreenBuffer& screen,
        const Transcript& transcript,
        const TuiViewState& state,
        const CommandPalette* palette = nullptr,
        const CompletionMenu* completion = nullptr,
        const Picker* picker = nullptr);

private:
    struct Span {
        std::string text;
        Style style;
    };
    struct Line {
        std::vector<Span> spans;
        Style bg{};
        std::size_t activity_id{0};
        bool activity_header{false};
    };

    void build_lines(
        const Transcript& transcript,
        const TuiViewState& state,
        std::size_t width);
    void build_user(const TranscriptBlock& block, std::size_t width);
    void build_assistant(const TranscriptBlock& block, std::size_t width);
    void build_activity(
        const TranscriptBlock& block,
        const TuiViewState& state,
        std::size_t width);
    void build_footer(const TranscriptBlock& block, std::size_t width);
    void build_notice(const TranscriptBlock& block, std::size_t width);
    void build_markdown(std::string_view text, std::size_t width);
    void build_markdown_line(std::string_view line, std::size_t width, bool& in_fence,
                             std::string& fence_lang);
    void append_wrapped(
        std::vector<Span> spans,
        std::size_t width,
        const std::vector<Span>& first_prefix,
        const std::vector<Span>& cont_prefix,
        const Style& bg,
        std::size_t activity_id = 0,
        bool activity_header = false);
    void append_plain_line(
        std::string_view text,
        const Style& style,
        std::size_t width,
        const std::vector<Span>& first_prefix = {},
        const std::vector<Span>& cont_prefix = {},
        const Style& bg = Style{});
    void append_diff(const core::ToolDiff& diff, std::size_t width, const Style& base_bg);
    void draw_sidebar(
        ScreenBuffer& screen,
        const LayoutGeometry& layout,
        const Transcript& transcript,
        const TuiViewState& state);
    void draw_status_bar(
        ScreenBuffer& screen,
        const LayoutGeometry& layout,
        const TuiViewState& state);
    void draw_composer(
        ScreenBuffer& screen,
        const LayoutGeometry& layout,
        const TuiViewState& state,
        TuiFrameInfo& info);
    void draw_permission(
        ScreenBuffer& screen,
        const LayoutGeometry& layout,
        const TuiViewState& state);
    void draw_palette(
        ScreenBuffer& screen,
        const TuiViewState& state,
        const CommandPalette& palette,
        TuiFrameInfo& info);
    void draw_completion(
        ScreenBuffer& screen,
        const LayoutGeometry& layout,
        const CompletionMenu* completion,
        TuiFrameInfo& info);
    void draw_picker(ScreenBuffer& screen, const Picker* picker);
    void draw_jump(
        ScreenBuffer& screen,
        const LayoutGeometry& layout,
        std::size_t scroll,
        TuiFrameInfo& info);
    std::string session_title(const Transcript& transcript, const TuiViewState& state) const;

    config::UiPalette palette_;
    std::vector<Line> lines_;
};

}  // namespace agy::render
