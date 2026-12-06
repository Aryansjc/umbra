#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "ansi_region.hpp"
#include "theme.hpp"

namespace agy::render {

/// Text attributes stored per cell.
inline constexpr std::uint8_t kAttrBold = 0x01;
inline constexpr std::uint8_t kAttrDim = 0x02;
inline constexpr std::uint8_t kAttrItalic = 0x04;
inline constexpr std::uint8_t kAttrUnderline = 0x08;
inline constexpr std::uint8_t kAttrReverse = 0x10;

struct Style {
    config::Rgb fg{228, 228, 231};
    config::Rgb bg{0, 0, 0};
    std::uint8_t attrs{0};

    friend constexpr bool operator==(const Style& a, const Style& b) noexcept {
        return a.fg == b.fg && a.bg == b.bg && a.attrs == b.attrs;
    }
    friend constexpr bool operator!=(const Style& a, const Style& b) noexcept {
        return !(a == b);
    }
};

/// One terminal cell. UTF-8 payloads are capped at 7 bytes plus NUL.
struct Cell {
    char utf8[8]{};
    std::uint8_t len{0};
    std::uint8_t width{1};  ///< 0 = continuation half of a wide glyph
    Style style{};

    bool blank() const noexcept { return len == 0 && width != 0; }
};

/// Deterministic `cols x rows` virtual framebuffer with front/back diffing.
///
/// `present()` emits synchronized-output wrapped, row-span diffed ANSI:
/// cursor addressing is only written for rows that actually changed and SGR
/// state is coalesced across style transitions. Presenting an identical frame
/// emits zero bytes.
class ScreenBuffer {
public:
    ScreenBuffer(std::size_t cols, std::size_t rows);

    void resize(std::size_t cols, std::size_t rows);
    std::size_t cols() const noexcept { return cols_; }
    std::size_t rows() const noexcept { return rows_; }

    /// Fill the back buffer and reset all cell contents.
    void clear(const Style& style = Style{});

    Cell& cell(std::size_t x, std::size_t y);
    const Cell& cell(std::size_t x, std::size_t y) const;

    /// Sanitized plain-text draw. Returns the column after the last glyph.
    /// ANSI escapes and control bytes are discarded; wide glyphs occupy two
    /// columns and never overlap adjacent cells.
    std::size_t put_text(std::size_t x, std::size_t y, std::string_view text, const Style& style);

    /// Fill a rectangle with a style (safe-clipped).
    void fill_rect(
        std::size_t x,
        std::size_t y,
        std::size_t w,
        std::size_t h,
        const Style& style);

    /// Paint a single cell, preserving its existing glyph.
    void paint(std::size_t x, std::size_t y, const Style& style);

    void set_cursor(int x, int y, bool visible);
    void hide_cursor();

    /// Force a complete repaint on the next `present()` (SIGWINCH/SIGCONT).
    void invalidate();

    /// Emit the minimal ANSI diff. Returns the number of bytes written.
    std::size_t present(IOutputSink& sink);

    bool has_pending_changes() const;

private:
    static bool same_cell(const Cell& a, const Cell& b) noexcept;
    void reset_cell(Cell& c, const Style& style) noexcept;
    void clear_at(std::size_t x, std::size_t y) noexcept;
    void write_cell_glyph(std::string& out, const Cell& c) const;
    void write_style(std::string& out, const Style& style) const;

    struct Cursor {
        int x{0};
        int y{0};
        bool visible{false};
        friend bool operator==(const Cursor& a, const Cursor& b) noexcept {
            return a.x == b.x && a.y == b.y && a.visible == b.visible;
        }
        friend bool operator!=(const Cursor& a, const Cursor& b) noexcept {
            return !(a == b);
        }
    };

    std::size_t cols_;
    std::size_t rows_;
    std::vector<Cell> front_;
    std::vector<Cell> back_;
    bool full_repaint_{true};
    Cursor cursor_{};
    Cursor last_cursor_{0, 0, false};
    bool present_ever_{false};
};

}  // namespace agy::render
