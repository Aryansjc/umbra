#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace agy::core {

/// Return terminal display column width (0, 1, or 2) of a Unicode codepoint.
int codepoint_display_width(char32_t cp) noexcept;

/// Decode next UTF-8 codepoint starting at `pos`; advances `pos` by 1..4 bytes.
/// Returns 0xFFFD on malformed sequences and advances past the invalid byte.
char32_t decode_utf8(std::string_view s, std::size_t& pos) noexcept;

/// Return number of bytes consumed if `pos` starts an ANSI CSI/OSC/ESC sequence (0 otherwise).
std::size_t ansi_escape_length(std::string_view s, std::size_t pos) noexcept;

/// Strip all ANSI escape sequences from `s`.
std::string strip_ansi(std::string_view s);

/// Strip ANSI escapes and unsafe C0/C1 control chars (preserving '\t' and '\n').
std::string sanitize_terminal_text(std::string_view s);

/// Compute display column width of `s` ignoring ANSI escape sequences and expanding tabs.
std::size_t utf8_display_width(std::string_view s, std::size_t tab_width = 8) noexcept;

/// Compute exact physical terminal row count when rendering `s` on a terminal of `term_cols` width.
std::size_t wrapped_row_count(std::string_view s, std::size_t term_cols, std::size_t tab_width = 8) noexcept;

/// Word-wrap `s` into lines each with display width <= `term_cols` (preserving ANSI SGR sequences).
/// `first_prefix` is prepended to the very first line; `cont_prefix` to continuation lines.
std::vector<std::string> wrap_to_columns(
    std::string_view s,
    std::size_t term_cols,
    std::string_view cont_prefix = "",
    std::string_view first_prefix = "");

/// Truncate `s` cleanly without breaking ANSI escapes or multi-byte UTF-8 so display width <= `max_cols`.
std::string truncate_to_columns(std::string_view s, std::size_t max_cols);

}  // namespace agy::core
