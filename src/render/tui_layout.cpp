#include "tui_layout.hpp"

#include <algorithm>

namespace agy::render {

bool sidebar_auto_visible(std::size_t cols) noexcept { return cols >= 100; }

std::size_t sidebar_width(std::size_t cols, bool visible) noexcept {
    if (!visible) {
        return 0;
    }
    const std::size_t scaled = (cols * 22U) / 100U;
    return std::clamp<std::size_t>(scaled, 24, 34);
}

std::size_t composer_height(std::size_t text_rows) noexcept {
    // One row is the metadata footer; one is breathing room around the text.
    const std::size_t wanted = std::max<std::size_t>(1, text_rows) + 2;
    return std::clamp<std::size_t>(wanted, 3, 8);
}

LayoutGeometry compute_layout(
    std::size_t cols,
    std::size_t rows,
    bool sidebar_enabled,
    std::size_t composer_text_rows) noexcept {
    LayoutGeometry g;
    g.cols = std::max<std::size_t>(1, cols);
    g.rows = std::max<std::size_t>(1, rows);
    g.sidebar_visible = sidebar_enabled && sidebar_auto_visible(g.cols);
    g.sidebar_w = sidebar_width(g.cols, g.sidebar_visible);
    g.left_w = g.cols - g.sidebar_w;
    if (g.left_w < 20) {
        g.sidebar_visible = false;
        g.sidebar_w = 0;
        g.left_w = g.cols;
    }

    const std::size_t max_composer = g.rows > 4 ? g.rows - 2 : 2;
    g.composer_h = std::min(composer_height(composer_text_rows), max_composer);
    g.composer_h = std::max<std::size_t>(g.composer_h, 1);
    g.status_row = g.rows - 1;
    g.composer_top = (g.rows > g.composer_h + 1) ? (g.rows - g.composer_h - 1) : 0;
    g.viewport_rows = g.composer_top;
    g.viewport_left_pad = g.left_w > 8 ? 2 : 0;
    g.viewport_right_pad = g.left_w > 8 ? 2 : 0;
    g.content_w = g.left_w > (g.viewport_left_pad + g.viewport_right_pad)
                      ? g.left_w - g.viewport_left_pad - g.viewport_right_pad
                      : g.left_w;
    g.sidebar_inner_w = g.sidebar_w > 4 ? g.sidebar_w - 4 : g.sidebar_w;
    return g;
}

Rect centered_modal(
    std::size_t cols,
    std::size_t rows,
    std::size_t preferred_w,
    std::size_t preferred_h) noexcept {
    const std::size_t w = std::min(preferred_w, cols > 4 ? cols - 4 : cols);
    const std::size_t h = std::min(preferred_h, rows > 4 ? rows - 4 : rows);
    Rect r;
    r.w = w;
    r.h = h;
    r.x = (cols > w) ? (cols - w) / 2 : 0;
    r.y = (rows > h) ? (rows - h) / 2 : 0;
    return r;
}

}  // namespace agy::render
