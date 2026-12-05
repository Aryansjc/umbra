#pragma once

#include <cstdint>
#include <string_view>

#include "config.hpp"

namespace agy::config {

/// 8-bit-per-channel truecolor value used by the cell-grid renderer.
struct Rgb {
    std::uint8_t r{0};
    std::uint8_t g{0};
    std::uint8_t b{0};

    friend constexpr bool operator==(const Rgb& lhs, const Rgb& rhs) noexcept {
        return lhs.r == rhs.r && lhs.g == rhs.g && lhs.b == rhs.b;
    }
    friend constexpr bool operator!=(const Rgb& lhs, const Rgb& rhs) noexcept {
        return !(lhs == rhs);
    }
};

/// OpenCode pitch-black AMOLED palette shared by the TUI and inline renderer.
struct UiPalette {
    Rgb canvas{0, 0, 0};            // #000000
    Rgb sidebar{16, 16, 16};        // #101010
    Rgb card{22, 22, 22};           // #161616
    Rgb modal{24, 24, 24};          // #181818
    Rgb permission_card{26, 23, 16}; // #1a1710
    Rgb prose{228, 228, 231};       // #e4e4e7
    Rgb muted{115, 115, 115};       // #737373
    Rgb border{42, 42, 42};         // #2a2a2a
    Rgb build{122, 162, 247};       // #7aa2f7
    Rgb accept_edits{126, 198, 153};// #7ec699
    Rgb auto_mode{125, 207, 255};   // #7dcfff
    Rgb plan{187, 154, 247};        // #bb9af7
    Rgb emerald{126, 198, 153};     // #7ec699
    Rgb coral{224, 122, 95};        // #e07a5f
    Rgb amber{229, 165, 75};        // #e5a54b
    Rgb diff_add_bg{22, 43, 31};    // #162b1f
    Rgb diff_del_bg{46, 23, 28};    // #2e171c
    Rgb diff_add_fg{126, 198, 153}; // #7ec699
    Rgb diff_del_fg{243, 139, 168}; // #f38ba8
    Rgb error{243, 139, 168};       // #f38ba8
    Rgb code_surface{18, 18, 18};   // #121212
    Rgb white{255, 255, 255};

    /// Accent color for an ACP mode id.
    Rgb mode_color(std::string_view mode) const noexcept;
};

UiPalette make_ui_palette() noexcept;

/// Semantic palette with strict luminance tiers:
///   Tier 1 (prose/prompt/tool verbs)  -> high contrast
///   Tier 2 (accents/success/error/...) -> semantic color
///   Tier 3 (thinking/tool bodies/...)  -> recessed dim
struct Theme {
    std::string_view reset;
    std::string_view bold;
    std::string_view dim;
    std::string_view italic;
    std::string_view accent;
    std::string_view muted;
    std::string_view gutter;
    std::string_view border;
    std::string_view success;
    std::string_view warning;
    std::string_view error;
    std::string_view info;
    std::string_view heading;
    std::string_view code_fg;
    std::string_view diff_add;
    std::string_view diff_del;

    // Tier 1: primary content
    std::string_view prose;
    std::string_view answer_dot;

    // Tier 2: semantic accentuations
    std::string_view prompt_surface;
    std::string_view code_pill;
    std::string_view link;
    std::string_view permission;

    // Tier 3: recessed metadata
    std::string_view tool_summary;
    std::string_view footer;

    bool ansi_enabled{false};
};

Theme make_theme(ThemeId id);
Theme make_theme(std::string_view name, bool no_color);

}  // namespace agy::config
