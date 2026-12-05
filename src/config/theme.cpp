#include "theme.hpp"

namespace agy::config {

Rgb UiPalette::mode_color(std::string_view mode) const noexcept {
    if (mode == "accept-edits") {
        return accept_edits;
    }
    if (mode == "auto") {
        return auto_mode;
    }
    if (mode == "plan") {
        return plan;
    }
    return build;
}

UiPalette make_ui_palette() noexcept { return UiPalette{}; }

Theme make_theme(ThemeId id) {
    if (id == ThemeId::none) {
        return Theme{};
    }
    if (id == ThemeId::opencode_amoled) {
        Theme t;
        t.reset = "\x1b[0m";
        t.bold = "\x1b[1m";
        t.dim = "\x1b[2m";
        t.italic = "\x1b[3m";
        t.accent = "\x1b[38;2;122;162;247m";
        t.muted = "\x1b[38;2;115;115;115m";
        t.gutter = "\x1b[38;2;75;75;75m";
        t.border = "\x1b[38;2;42;42;42m";
        t.success = "\x1b[38;2;126;198;153m";
        t.warning = "\x1b[38;2;229;165;75m";
        t.error = "\x1b[38;2;243;139;168m";
        t.info = "\x1b[38;2;125;207;255m";
        t.heading = "\x1b[1;38;2;228;228;231m";
        t.code_fg = "\x1b[38;2;126;198;153m";
        t.diff_add = "\x1b[38;2;126;198;153m\x1b[48;2;22;43;31m";
        t.diff_del = "\x1b[38;2;243;139;168m\x1b[48;2;46;23;28m";
        t.prose = "\x1b[38;2;228;228;231m";
        t.answer_dot = "\x1b[1;38;2;228;228;231m";
        t.prompt_surface = "\x1b[48;2;22;22;22m";
        t.code_pill = "\x1b[38;2;126;198;153m";
        t.link = "\x1b[4;38;2;125;207;255m";
        t.permission = "\x1b[38;2;229;165;75m";
        t.tool_summary = "\x1b[38;2;115;115;115m";
        t.footer = "\x1b[38;2;115;115;115m";
        t.ansi_enabled = true;
        return t;
    }
    if (id == ThemeId::ansi16) {
        Theme t;
        t.reset = "\x1b[0m";
        t.bold = "\x1b[1m";
        t.dim = "\x1b[2m";
        t.italic = "\x1b[3m";
        t.accent = "\x1b[35m";
        t.muted = "\x1b[90m";
        t.gutter = "\x1b[90m";
        t.border = "\x1b[90m";
        t.success = "\x1b[32m";
        t.warning = "\x1b[33m";
        t.error = "\x1b[31m";
        t.info = "\x1b[36m";
        t.heading = "\x1b[1;36m";
        t.code_fg = "\x1b[33m";
        t.diff_add = "\x1b[32m";
        t.diff_del = "\x1b[31m";
        t.prose = "\x1b[97m";
        t.answer_dot = "\x1b[1;97m";
        t.prompt_surface = "\x1b[48;5;236m";
        t.code_pill = "\x1b[30;47m";
        t.link = "\x1b[4;36m";
        t.permission = "\x1b[33m";
        t.tool_summary = "\x1b[90m";
        t.footer = "\x1b[90m";
        t.ansi_enabled = true;
        return t;
    }
    if (id == ThemeId::tokyo_night) {
        Theme t;
        t.reset = "\x1b[0m";
        t.bold = "\x1b[1m";
        t.dim = "\x1b[2m";
        t.italic = "\x1b[3m";
        t.accent = "\x1b[38;2;122;162;247m";
        t.muted = "\x1b[38;2;86;95;137m";
        t.gutter = "\x1b[38;2;65;72;104m";
        t.border = "\x1b[38;2;59;66;97m";
        t.success = "\x1b[38;2;158;206;106m";
        t.warning = "\x1b[38;2;224;175;104m";
        t.error = "\x1b[38;2;247;118;142m";
        t.info = "\x1b[38;2;125;207;255m";
        t.heading = "\x1b[1;38;2;187;154;247m";
        t.code_fg = "\x1b[38;2;255;158;100m";
        t.diff_add = "\x1b[38;2;158;206;106m\x1b[48;2;32;48;42m";
        t.diff_del = "\x1b[38;2;247;118;142m\x1b[48;2;54;32;42m";
        t.prose = "\x1b[38;2;192;202;245m";
        t.answer_dot = "\x1b[1;38;2;192;202;245m";
        t.prompt_surface = "\x1b[48;2;36;40;59m";
        t.code_pill = "\x1b[38;2;255;158;100m\x1b[48;2;36;40;59m";
        t.link = "\x1b[4;38;2;125;207;255m";
        t.permission = "\x1b[38;2;224;175;104m";
        t.tool_summary = "\x1b[38;2;154;165;206m";
        t.footer = "\x1b[38;2;86;95;137m";
        t.ansi_enabled = true;
        return t;
    }
    // Default: catppuccin-mocha
    Theme t;
    t.reset = "\x1b[0m";
    t.bold = "\x1b[1m";
    t.dim = "\x1b[2m";
    t.italic = "\x1b[3m";
    t.accent = "\x1b[38;2;203;166;247m";
    t.muted = "\x1b[38;2;108;112;134m";
    t.gutter = "\x1b[38;2;88;91;112m";
    t.border = "\x1b[38;2;69;71;90m";
    t.success = "\x1b[38;2;166;227;161m";
    t.warning = "\x1b[38;2;249;226;175m";
    t.error = "\x1b[38;2;243;139;168m";
    t.info = "\x1b[38;2;137;180;250m";
    t.heading = "\x1b[1;38;2;180;190;254m";
    t.code_fg = "\x1b[38;2;250;179;135m";
    t.diff_add = "\x1b[38;2;166;227;161m\x1b[48;2;30;51;41m";
    t.diff_del = "\x1b[38;2;243;139;168m\x1b[48;2;56;32;38m";
    t.prose = "\x1b[38;2;205;214;244m";
    t.answer_dot = "\x1b[1;38;2;205;214;244m";
    t.prompt_surface = "\x1b[48;2;49;50;68m";
    t.code_pill = "\x1b[38;2;245;194;231m\x1b[48;2;49;50;68m";
    t.link = "\x1b[4;38;2;137;180;250m";
    t.permission = "\x1b[38;2;249;226;175m";
    t.tool_summary = "\x1b[38;2;127;132;156m";
    t.footer = "\x1b[38;2;108;112;134m";
    t.ansi_enabled = true;
    return t;
}

Theme make_theme(std::string_view name, bool no_color) {
    if (no_color) {
        return make_theme(ThemeId::none);
    }
    return make_theme(parse_theme_id(name));
}

}  // namespace agy::config
