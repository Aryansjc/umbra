#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "theme.hpp"

namespace agy::render {

enum class SyntaxClass : std::uint8_t {
    text,
    keyword,
    type,
    function,
    string,
    property,
    number,
    constant,
    comment,
    preprocessor,
    operator_,
    added,
    removed,
    meta
};

struct StyledToken {
    std::string text;
    SyntaxClass cls{SyntaxClass::text};

    friend bool operator==(const StyledToken& a, const StyledToken& b) {
        return a.text == b.text && a.cls == b.cls;
    }
};

using HighlightedLine = std::vector<StyledToken>;

/// Canonical fence language (c, cpp, python, bash, rust, js, ts, json, toml,
/// cmake, diff). Unknown fence info strings return an empty string.
std::string normalize_language(std::string_view info);

/// Highlight one complete logical line. Concatenating every token's text
/// reproduces the input line exactly; the function is pure and therefore
/// byte-chunking independent.
HighlightedLine highlight_syntax_line(std::string_view line, std::string_view language);

/// Visible text of a highlighted line (tokens concatenated).
std::string highlighted_plain_text(const HighlightedLine& line);

/// ANSI SGR for the OpenCode syntax palette.
config::Rgb syntax_color(SyntaxClass cls, const config::UiPalette& palette);

}  // namespace agy::render
