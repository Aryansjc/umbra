#include "screen_buffer.hpp"

#include <algorithm>
#include <cstring>

#include "utf8_width.hpp"

namespace agy::render {

namespace {

std::size_t clamp_index(std::size_t value, std::size_t limit) noexcept {
    return limit == 0 ? 0 : std::min(value, limit - 1);
}

bool glyph_bytes_equal(const Cell& a, const Cell& b) noexcept {
    if (a.len != b.len) {
        return false;
    }
    return a.len == 0 || std::memcmp(a.utf8, b.utf8, a.len) == 0;
}

}  // namespace

ScreenBuffer::ScreenBuffer(std::size_t cols, std::size_t rows)
    : cols_(std::max<std::size_t>(1, cols)), rows_(std::max<std::size_t>(1, rows)) {
    front_.resize(cols_ * rows_);
    back_.resize(cols_ * rows_);
    clear();
}

void ScreenBuffer::resize(std::size_t cols, std::size_t rows) {
    cols_ = std::max<std::size_t>(1, cols);
    rows_ = std::max<std::size_t>(1, rows);
    front_.assign(cols_ * rows_, Cell{});
    back_.assign(cols_ * rows_, Cell{});
    for (auto& c : front_) {
        c.style = Style{};
        c.len = 0;
        c.width = 1;
    }
    for (auto& c : back_) {
        c.style = Style{};
        c.len = 0;
        c.width = 1;
    }
    cursor_.x = std::clamp(cursor_.x, 0, static_cast<int>(cols_) - 1);
    cursor_.y = std::clamp(cursor_.y, 0, static_cast<int>(rows_) - 1);
    invalidate();
}

void ScreenBuffer::reset_cell(Cell& c, const Style& style) noexcept {
    std::memset(c.utf8, 0, sizeof(c.utf8));
    c.len = 0;
    c.width = 1;
    c.style = style;
}

void ScreenBuffer::clear(const Style& style) {
    for (auto& c : back_) {
        reset_cell(c, style);
    }
    cursor_.visible = false;
}

Cell& ScreenBuffer::cell(std::size_t x, std::size_t y) {
    return back_.at(clamp_index(y, rows_) * cols_ + clamp_index(x, cols_));
}

const Cell& ScreenBuffer::cell(std::size_t x, std::size_t y) const {
    return back_.at(clamp_index(y, rows_) * cols_ + clamp_index(x, cols_));
}

void ScreenBuffer::clear_at(std::size_t x, std::size_t y) noexcept {
    if (y >= rows_) {
        return;
    }
    if (x >= cols_) {
        return;
    }
    const std::size_t row_off = y * cols_;
    Cell& target = back_[row_off + x];
    if (target.width == 0 && x > 0) {
        reset_cell(back_[row_off + x - 1], back_[row_off + x - 1].style);
    } else if (target.width == 2 && x + 1 < cols_) {
        reset_cell(back_[row_off + x + 1], back_[row_off + x + 1].style);
    }
    reset_cell(target, target.style);
}

void ScreenBuffer::fill_rect(
    std::size_t x,
    std::size_t y,
    std::size_t w,
    std::size_t h,
    const Style& style) {
    if (x >= cols_ || y >= rows_) {
        return;
    }
    const std::size_t x_end = std::min(cols_, x + w);
    const std::size_t y_end = std::min(rows_, y + h);
    for (std::size_t row = y; row < y_end; ++row) {
        const std::size_t row_off = row * cols_;
        for (std::size_t col = x; col < x_end; ++col) {
            Cell& c = back_[row_off + col];
            if (c.width == 0 && col > 0) {
                reset_cell(back_[row_off + col - 1], style);
            }
            reset_cell(c, style);
        }
    }
}

void ScreenBuffer::paint(std::size_t x, std::size_t y, const Style& style) {
    if (x >= cols_ || y >= rows_) {
        return;
    }
    back_[y * cols_ + x].style = style;
}

std::size_t ScreenBuffer::put_text(
    std::size_t x,
    std::size_t y,
    std::string_view text,
    const Style& style) {
    if (y >= rows_ || cols_ == 0) {
        return x;
    }
    const std::size_t row_off = y * cols_;
    std::size_t pos = 0;
    while (pos < text.size()) {
        if (x >= cols_) {
            break;
        }
        const unsigned char byte = static_cast<unsigned char>(text[pos]);
        if (byte == 0x1BU) {
            const std::size_t esc_len = core::ansi_escape_length(text, pos);
            if (esc_len > 0) {
                pos += esc_len;
                continue;
            }
            ++pos;
            continue;
        }
        if (byte == '\n' || byte == '\r') {
            break;
        }
        if (byte < 0x20U || byte == 0x7FU) {
            // Tabs and other C0 controls are rendered as a single space.
            clear_at(x, y);
            Cell& c = back_[row_off + x];
            reset_cell(c, style);
            c.utf8[0] = ' ';
            c.len = 1;
            c.width = 1;
            ++x;
            ++pos;
            continue;
        }

        const std::size_t start = pos;
        const char32_t cp = core::decode_utf8(text, pos);
        if (pos == start) {
            ++pos;
            continue;
        }
        const std::size_t bytes = pos - start;
        const int display = core::codepoint_display_width(cp);
        if (display == 0) {
            // Combining mark: append to the preceding base glyph if it fits.
            if (x > 0) {
                Cell& prev = back_[row_off + x - 1];
                if (prev.width != 0 && prev.len > 0 && prev.len + bytes <= sizeof(prev.utf8)) {
                    std::memcpy(prev.utf8 + prev.len, text.data() + start, bytes);
                    prev.len = static_cast<std::uint8_t>(prev.len + bytes);
                }
            }
            continue;
        }
        const std::size_t width = (display >= 2) ? 2 : 1;
        if (width == 2 && x + 1 >= cols_) {
            // A wide glyph cannot straddle the right margin: render a space.
            clear_at(x, y);
            Cell& c = back_[row_off + x];
            reset_cell(c, style);
            c.utf8[0] = ' ';
            c.len = 1;
            c.width = 1;
            ++x;
            continue;
        }

        clear_at(x, y);
        if (width == 2) {
            clear_at(x + 1, y);
        }
        Cell& c = back_[row_off + x];
        reset_cell(c, style);
        const std::size_t copy_len = std::min<std::size_t>(bytes, sizeof(c.utf8) - 1);
        std::memcpy(c.utf8, text.data() + start, copy_len);
        c.len = static_cast<std::uint8_t>(copy_len);
        c.width = static_cast<std::uint8_t>(width);
        if (width == 2) {
            Cell& cont = back_[row_off + x + 1];
            reset_cell(cont, style);
            cont.width = 0;
            cont.len = 0;
        }
        x += width;
    }
    return x;
}

void ScreenBuffer::set_cursor(int x, int y, bool visible) {
    cursor_.x = std::clamp(x, 0, static_cast<int>(cols_) - 1);
    cursor_.y = std::clamp(y, 0, static_cast<int>(rows_) - 1);
    cursor_.visible = visible;
}

void ScreenBuffer::hide_cursor() { cursor_.visible = false; }

void ScreenBuffer::invalidate() { full_repaint_ = true; }

bool ScreenBuffer::same_cell(const Cell& a, const Cell& b) noexcept {
    return a.width == b.width && a.style == b.style && glyph_bytes_equal(a, b);
}

bool ScreenBuffer::has_pending_changes() const {
    if (full_repaint_) {
        return true;
    }
    if (cursor_ != last_cursor_) {
        return true;
    }
    return !std::equal(
        front_.begin(), front_.end(), back_.begin(),
        [](const Cell& a, const Cell& b) { return same_cell(a, b); });
}

void ScreenBuffer::write_cell_glyph(std::string& out, const Cell& c) const {
    if (c.len > 0) {
        out.append(c.utf8, c.len);
    } else if (c.width != 0) {
        out.push_back(' ');
    }
}

void ScreenBuffer::write_style(std::string& out, const Style& style) const {
    out.append("\x1b[0;38;2;");
    out.append(std::to_string(style.fg.r));
    out.push_back(';');
    out.append(std::to_string(style.fg.g));
    out.push_back(';');
    out.append(std::to_string(style.fg.b));
    out.append(";48;2;");
    out.append(std::to_string(style.bg.r));
    out.push_back(';');
    out.append(std::to_string(style.bg.g));
    out.push_back(';');
    out.append(std::to_string(style.bg.b));
    if ((style.attrs & kAttrBold) != 0) {
        out.append(";1");
    }
    if ((style.attrs & kAttrDim) != 0) {
        out.append(";2");
    }
    if ((style.attrs & kAttrItalic) != 0) {
        out.append(";3");
    }
    if ((style.attrs & kAttrUnderline) != 0) {
        out.append(";4");
    }
    if ((style.attrs & kAttrReverse) != 0) {
        out.append(";7");
    }
    out.push_back('m');
}

std::size_t ScreenBuffer::present(IOutputSink& sink) {
    if (!has_pending_changes()) {
        return 0;
    }

    std::string out;
    out.reserve(cols_ * 4 + rows_ * 16);
    out.append("\x1b[?2026h");

    for (std::size_t y = 0; y < rows_; ++y) {
        const std::size_t row_off = y * cols_;
        std::size_t first = cols_;
        std::size_t last = 0;
        bool row_changed = false;
        for (std::size_t x = 0; x < cols_; ++x) {
            if (full_repaint_ || !same_cell(front_[row_off + x], back_[row_off + x])) {
                row_changed = true;
                first = std::min(first, x);
                last = x;
            }
        }
        if (!row_changed) {
            continue;
        }

        // Never begin inside the continuation half of a wide glyph.
        if (back_[row_off + first].width == 0 && first > 0) {
            --first;
        }
        if (full_repaint_) {
            // Trim trailing untouched canvas cells to keep full repaints compact.
            while (last > first && back_[row_off + last].blank() &&
                   back_[row_off + last].style == Style{} &&
                   back_[row_off + last].width == 1) {
                --last;
            }
        }

        out.append("\x1b[");
        out.append(std::to_string(y + 1));
        out.push_back(';');
        out.append(std::to_string(first + 1));
        out.push_back('H');

        Style current{};
        bool have_style = false;
        std::size_t x = first;
        while (x <= last) {
            const Cell& c = back_[row_off + x];
            if (c.width == 0) {
                ++x;
                continue;
            }
            if (!have_style || c.style != current) {
                write_style(out, c.style);
                current = c.style;
                have_style = true;
            }
            write_cell_glyph(out, c);
            x += (c.width == 0) ? 1 : c.width;
        }
        if (have_style) {
            out.append("\x1b[0m");
        }
    }

    const bool cursor_changed = full_repaint_ || cursor_ != last_cursor_;
    if (cursor_.visible) {
        if (cursor_changed || !present_ever_) {
            out.append("\x1b[");
            out.append(std::to_string(cursor_.y + 1));
            out.push_back(';');
            out.append(std::to_string(cursor_.x + 1));
            out.push_back('H');
        }
        if (!last_cursor_.visible || cursor_changed || !present_ever_) {
            out.append("\x1b[?25h");
        }
    } else if (cursor_changed) {
        out.append("\x1b[?25l");
    }

    out.append("\x1b[?2026l");
    sink.write(out);
    sink.flush();

    front_ = back_;
    last_cursor_ = cursor_;
    full_repaint_ = false;
    present_ever_ = true;
    return out.size();
}

}  // namespace agy::render
