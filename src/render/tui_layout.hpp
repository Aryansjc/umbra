#pragma once

#include <cstddef>

namespace agy::render {

struct Rect {
    std::size_t x{0};
    std::size_t y{0};
    std::size_t w{0};
    std::size_t h{0};

    bool contains(std::size_t px, std::size_t py) const noexcept {
        return px >= x && px < x + w && py >= y && py < y + h;
    }
};

/// Split-pane geometry for the full-screen OpenCode-style layout.
struct LayoutGeometry {
    std::size_t cols{80};
    std::size_t rows{24};
    bool sidebar_visible{false};
    std::size_t sidebar_w{0};
    std::size_t left_w{80};
    std::size_t composer_h{3};
    std::size_t composer_top{20};
    std::size_t viewport_rows{20};
    std::size_t status_row{23};
    std::size_t viewport_left_pad{2};
    std::size_t viewport_right_pad{2};
    std::size_t content_w{76};
    std::size_t sidebar_inner_w{0};

    Rect left_pane() const noexcept { return Rect{0, 0, left_w, rows}; }
    Rect sidebar() const noexcept {
        return Rect{left_w, 0, sidebar_w, rows};
    }
    Rect transcript() const noexcept {
        return Rect{0, 0, left_w, viewport_rows};
    }
    Rect composer() const noexcept {
        return Rect{0, composer_top, left_w, composer_h};
    }
    Rect status_bar() const noexcept {
        return Rect{0, status_row, left_w, 1};
    }
};

/// Sidebar is automatically hidden below 100 terminal columns.
bool sidebar_auto_visible(std::size_t cols) noexcept;

/// `sidebar_w = clamp(cols * 22 / 100, 24, 34)` when visible.
std::size_t sidebar_width(std::size_t cols, bool visible) noexcept;

/// Composer grows from 3 to 8 rows with multiline prompt text.
std::size_t composer_height(std::size_t text_rows) noexcept;

LayoutGeometry compute_layout(
    std::size_t cols,
    std::size_t rows,
    bool sidebar_enabled,
    std::size_t composer_text_rows = 1) noexcept;

/// Centered modal rectangle used by the Ctrl+P command palette.
Rect centered_modal(
    std::size_t cols,
    std::size_t rows,
    std::size_t preferred_w = 64,
    std::size_t preferred_h = 16) noexcept;

}  // namespace agy::render
