#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "theme.hpp"

namespace agy::render {

/// Byte-incremental streaming Markdown renderer with a 4-byte UTF-8 carry buffer.
///
/// Determinism invariant: feeding 1 byte at a time yields identical finalized
/// output to feeding the whole document in one chunk.
///
/// Assistant prose lives in a 2-column lane. The first emitted line carries a
/// bright "● " anchor; every following line is indented by two spaces. Prose
/// wraps to min(term_cols, 100) so wide terminals stay readable while every
/// physical line remains <= term_cols.
class MarkdownStream {
public:
    MarkdownStream(const config::Theme& theme, std::size_t term_cols);

    void set_theme(const config::Theme& theme) noexcept { theme_ = theme; }
    void set_term_cols(std::size_t cols) noexcept;

    /// Feed an arbitrary byte chunk; returns newly finalized, newline-terminated lines.
    std::string feed(std::string_view chunk);

    /// Flush an incomplete line and auto-close any open fenced code block.
    std::string flush_turn();

    /// Preview of the current un-terminated line (empty if none / inside carry).
    std::string transient_preview() const;

    /// Reset parser state for a new turn.
    void reset();

    std::size_t pending_utf8_len() const noexcept { return utf8_carry_.size(); }
    bool in_code_fence() const noexcept { return in_fence_; }
    bool lane_started() const noexcept { return lane_started_; }
    std::size_t prose_cols() const noexcept;

private:
    std::string render_completed_line(std::string_view line);
    std::string render_inline(std::string_view text) const;
    std::string take_lane_prefix();
    std::string take_structural_prefix();
    std::string emit_wrapped(
        std::string_view styled,
        std::string_view first_tail,
        std::string_view cont_prefix);
    std::string render_heading(std::string_view title);
    std::string render_bullet(std::string_view item, std::string_view marker, bool ordered);
    std::string clip_code_line(std::string_view line) const;

    config::Theme theme_;
    std::size_t term_cols_{80};
    std::string utf8_carry_;
    std::string current_line_;
    bool in_fence_{false};
    char fence_char_{'`'};
    std::size_t fence_len_{0};
    bool lane_started_{false};
    bool last_line_blank_{true};
};

}  // namespace agy::render
