#include "tui_renderer.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <sstream>

#include "diff_formatter.hpp"
#include "syntax_highlight.hpp"
#include "utf8_width.hpp"

namespace agy::render {

namespace {

constexpr std::array<std::string_view, 10> kSpinnerFrames{
    "⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};

Style make_style(
    const config::Rgb& fg,
    const config::Rgb& bg,
    std::uint8_t attrs = 0) {
    Style s;
    s.fg = fg;
    s.bg = bg;
    s.attrs = attrs;
    return s;
}

std::string trim_copy(std::string_view text) {
    std::size_t begin = 0;
    while (begin < text.size() &&
           std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
        ++begin;
    }
    std::size_t end = text.size();
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

std::vector<std::string> split_lines(std::string_view text) {
    std::vector<std::string> out;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        const std::size_t nl = text.find('\n', pos);
        const std::size_t end = (nl == std::string_view::npos) ? text.size() : nl;
        std::string line(text.substr(pos, end - pos));
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        out.push_back(std::move(line));
        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }
    while (!out.empty() && out.back().empty()) {
        out.pop_back();
    }
    return out;
}

std::string clip_text(std::string_view text, std::size_t width) {
    if (width == 0) {
        return {};
    }
    if (core::utf8_display_width(text) <= width) {
        return std::string(text);
    }
    std::string out = core::truncate_to_columns(text, width > 1 ? width - 1 : 0);
    out.append("\xE2\x80\xA6");
    return out;
}

struct Glyph {
    std::string text;
    Style style;
    std::size_t width{1};
    bool space{false};
    bool newline{false};
};

std::vector<Glyph> glyphs_from_text(std::string_view text, const Style& style) {
    std::vector<Glyph> out;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const char c = text[pos];
        if (c == '\n') {
            Glyph g;
            g.newline = true;
            g.width = 0;
            g.style = style;
            g.text.push_back('\n');
            out.push_back(std::move(g));
            ++pos;
            continue;
        }
        if (c == '\r') {
            ++pos;
            continue;
        }
        if (c == '\t') {
            for (int i = 0; i < 4; ++i) {
                Glyph g;
                g.text = " ";
                g.style = style;
                g.width = 1;
                g.space = true;
                out.push_back(std::move(g));
            }
            ++pos;
            continue;
        }
        const unsigned char uc = static_cast<unsigned char>(c);
        if (uc < 0x20U || uc == 0x7FU) {
            Glyph g;
            g.text = " ";
            g.style = style;
            out.push_back(std::move(g));
            ++pos;
            continue;
        }
        const std::size_t start = pos;
        const char32_t cp = core::decode_utf8(text, pos);
        if (pos == start) {
            ++pos;
            continue;
        }
        const int display = core::codepoint_display_width(cp);
        if (display == 0) {
            if (!out.empty() && !out.back().newline) {
                out.back().text.append(text.substr(start, pos - start));
            }
            continue;
        }
        Glyph g;
        g.text = std::string(text.substr(start, pos - start));
        g.style = style;
        g.width = (display >= 2) ? 2 : 1;
        g.space = (cp == U' ');
        out.push_back(std::move(g));
    }
    return out;
}

std::size_t glyphs_width(const std::vector<Glyph>& glyphs, std::size_t begin, std::size_t end) {
    std::size_t width = 0;
    for (std::size_t i = begin; i < end && i < glyphs.size(); ++i) {
        width += glyphs[i].width;
    }
    return width;
}

}  // namespace

std::string format_comma_tokens(std::size_t value) {
    std::string digits = std::to_string(value);
    std::string out;
    int count = 0;
    for (auto it = digits.rbegin(); it != digits.rend(); ++it) {
        if (count > 0 && count % 3 == 0) {
            out.push_back(',');
        }
        out.push_back(*it);
        ++count;
    }
    std::reverse(out.begin(), out.end());
    return out;
}

std::string format_compact_tokens(std::size_t value) {
    if (value < 1000) {
        return std::to_string(value);
    }
    const bool millions = value >= 1000000;
    const double scaled = millions ? (static_cast<double>(value) / 1000000.0)
                                   : (static_cast<double>(value) / 1000.0);
    std::ostringstream oss;
    oss.setf(std::ios::fixed);
    oss.precision(1);
    oss << scaled;
    std::string text = oss.str();
    while (!text.empty() && text.back() == '0') {
        text.pop_back();
    }
    if (!text.empty() && text.back() == '.') {
        text.pop_back();
    }
    text.append(millions ? "M" : "K");
    return text;
}

int usage_percent(std::size_t used, std::size_t size) noexcept {
    if (size == 0) {
        return 0;
    }
    const double pct = (static_cast<double>(used) * 100.0) / static_cast<double>(size);
    return std::clamp(static_cast<int>(std::lround(pct)), 0, 100);
}

double tokens_per_second(std::size_t output_tokens, double elapsed_s) noexcept {
    if (output_tokens == 0 || elapsed_s <= 0.05) {
        return 0.0;
    }
    return static_cast<double>(output_tokens) / elapsed_s;
}

std::string shorten_cwd(std::string_view cwd, std::string_view home) {
    std::string path(cwd);
    if (!home.empty()) {
        if (path == home) {
            return "~";
        }
        if (path.size() > home.size() && path.compare(0, home.size(), home) == 0 &&
            path[home.size()] == '/') {
            path = "~" + path.substr(home.size());
        }
    }
    if (core::utf8_display_width(path) <= 56) {
        return path;
    }
    std::string clipped = core::truncate_to_columns(path, 55);
    return "\xE2\x80\xA6" + clipped;
}

ComposerLayout layout_composer(
    std::string_view text,
    std::size_t cursor_byte,
    std::size_t width) {
    ComposerLayout layout;
    layout.lines.push_back(ComposerLine{});
    const std::size_t safe_width = std::max<std::size_t>(1, width);
    const std::size_t cursor = std::min(cursor_byte, text.size());

    std::size_t pos = 0;
    std::size_t col = 0;
    bool captured = false;
    auto capture = [&]() {
        if (!captured && pos >= cursor) {
            layout.cursor_line = layout.lines.size() - 1;
            layout.cursor_col = col;
            captured = true;
        }
    };
    capture();
    while (pos < text.size()) {
        const std::size_t start = pos;
        const char c = text[pos];
        if (c == '\r') {
            ++pos;
            continue;
        }
        if (c == '\n') {
            ++pos;
            layout.lines.push_back(ComposerLine{});
            layout.lines.back().start_byte = pos;
            col = 0;
            capture();
            continue;
        }
        if (c == '\t') {
            for (int i = 0; i < 4; ++i) {
                if (col + 1 > safe_width) {
                    layout.lines.push_back(ComposerLine{});
                    layout.lines.back().start_byte = pos;
                    col = 0;
                }
                layout.lines.back().text.push_back(' ');
                ++col;
            }
            ++pos;
            capture();
            continue;
        }
        const char32_t cp = core::decode_utf8(text, pos);
        if (pos == start) {
            ++pos;
            continue;
        }
        const int display = core::codepoint_display_width(cp);
        const std::size_t glyph_width = display >= 2 ? 2 : (display == 0 ? 0 : 1);
        if (glyph_width > 0 && col + glyph_width > safe_width && col > 0) {
            layout.lines.push_back(ComposerLine{});
            layout.lines.back().start_byte = start;
            col = 0;
        }
        layout.lines.back().text.append(text.substr(start, pos - start));
        if (glyph_width > 0) {
            col += glyph_width;
        }
        capture();
    }
    if (!captured) {
        layout.cursor_line = layout.lines.size() - 1;
        layout.cursor_col = col;
    }
    layout.text_rows = layout.lines.size();
    return layout;
}

TuiRenderer::TuiRenderer(config::UiPalette palette) : palette_(palette) {}

void TuiRenderer::append_wrapped(
    std::vector<Span> spans,
    std::size_t width,
    const std::vector<Span>& first_prefix,
    const std::vector<Span>& cont_prefix,
    const Style& bg,
    std::size_t activity_id,
    bool activity_header) {
    const std::size_t safe_width = std::max<std::size_t>(1, width);
    std::vector<Glyph> glyphs;
    for (const auto& span : spans) {
        std::vector<Glyph> g = glyphs_from_text(span.text, span.style);
        glyphs.insert(glyphs.end(), std::make_move_iterator(g.begin()),
                      std::make_move_iterator(g.end()));
    }

    std::vector<Glyph> prefix;
    for (const auto& span : first_prefix) {
        std::vector<Glyph> g = glyphs_from_text(span.text, span.style);
        prefix.insert(prefix.end(), std::make_move_iterator(g.begin()),
                      std::make_move_iterator(g.end()));
    }
    std::vector<Glyph> cont;
    for (const auto& span : cont_prefix) {
        std::vector<Glyph> g = glyphs_from_text(span.text, span.style);
        cont.insert(cont.end(), std::make_move_iterator(g.begin()),
                    std::make_move_iterator(g.end()));
    }

    auto emit_line = [&](const std::vector<Glyph>& current, std::size_t base_len) {
        std::size_t end = current.size();
        while (end > base_len && current[end - 1].space) {
            --end;
        }
        Line line;
        line.bg = bg;
        line.activity_id = activity_id;
        line.activity_header = activity_header;
        Style active{};
        bool have_active = false;
        for (std::size_t i = 0; i < end; ++i) {
            if (!have_active || current[i].style != active) {
                line.spans.push_back(Span{"", current[i].style});
                active = current[i].style;
                have_active = true;
            }
            line.spans.back().text.append(current[i].text);
        }
        lines_.push_back(std::move(line));
    };

    std::vector<Glyph> current = prefix;
    std::size_t base_len = prefix.size();
    std::size_t current_width = glyphs_width(current, 0, current.size());
    std::size_t last_space = 0;
    bool last_space_valid = false;
    auto rescan_spaces = [&]() {
        last_space_valid = false;
        for (std::size_t i = base_len; i < current.size(); ++i) {
            if (current[i].space) {
                last_space = i;
                last_space_valid = true;
            }
        }
    };
    rescan_spaces();

    std::size_t index = 0;
    while (index < glyphs.size()) {
        Glyph& g = glyphs[index];
        if (g.newline) {
            emit_line(current, base_len);
            current = cont;
            base_len = cont.size();
            current_width = glyphs_width(current, 0, current.size());
            rescan_spaces();
            ++index;
            continue;
        }
        if (g.width == 0) {
            if (!current.empty()) {
                current.back().text.append(g.text);
            }
            ++index;
            continue;
        }
        if (current_width + g.width <= safe_width) {
            current.push_back(g);
            current_width += g.width;
            if (g.space) {
                last_space = current.size() - 1;
                last_space_valid = true;
            }
            ++index;
            continue;
        }

        if (last_space_valid && last_space >= base_len && current.size() > base_len) {
            std::size_t end = last_space;
            while (end > base_len && current[end - 1].space) {
                --end;
            }
            std::vector<Glyph> head(current.begin(), current.begin() + static_cast<std::ptrdiff_t>(end));
            emit_line(head, base_len);

            std::vector<Glyph> remainder;
            for (std::size_t i = last_space + 1; i < current.size(); ++i) {
                if (remainder.empty() && current[i].space) {
                    continue;
                }
                remainder.push_back(current[i]);
            }
            current = cont;
            base_len = cont.size();
            current.insert(current.end(), remainder.begin(), remainder.end());
            current_width = glyphs_width(current, 0, current.size());
            rescan_spaces();
            continue;
        }

        if (current.size() > base_len) {
            emit_line(current, base_len);
            current = cont;
            base_len = cont.size();
            current_width = glyphs_width(current, 0, current.size());
            rescan_spaces();
            continue;
        }
        // A single glyph wider than the line: drop it rather than overflow.
        ++index;
    }
    emit_line(current, base_len);
}

void TuiRenderer::append_plain_line(
    std::string_view text,
    const Style& style,
    std::size_t width,
    const std::vector<Span>& first_prefix,
    const std::vector<Span>& cont_prefix,
    const Style& bg) {
    append_wrapped({Span{std::string(text), style}}, width, first_prefix, cont_prefix, bg);
}

void TuiRenderer::build_user(const TranscriptBlock& block, std::size_t width) {
    const Style card{ palette_.prose, palette_.card };
    const Style bar{ palette_.build, palette_.card, kAttrBold };
    lines_.push_back(Line{{}, card});
    std::vector<Span> prefix = {Span{"\xE2\x96\x8E", bar}, Span{" ", card}};
    append_wrapped(
        {Span{block.text, card}},
        width,
        prefix,
        prefix,
        card);
    lines_.push_back(Line{{}, card});
}

void TuiRenderer::build_assistant(const TranscriptBlock& block, std::size_t width) {
    build_markdown(block.text, width);
}

void TuiRenderer::build_markdown(std::string_view text, std::size_t width) {
    bool in_fence = false;
    std::string fence_lang;
    for (const auto& line : split_lines(text)) {
        build_markdown_line(line, width, in_fence, fence_lang);
    }
}

void TuiRenderer::build_markdown_line(
    std::string_view line,
    std::size_t width,
    bool& in_fence,
    std::string& fence_lang) {
    const std::string trimmed = trim_copy(line);
    const Style prose = make_style(palette_.prose, palette_.canvas);

    if (in_fence) {
        if (trimmed.rfind("```", 0) == 0 || trimmed.rfind("~~~", 0) == 0) {
            in_fence = false;
            fence_lang.clear();
            lines_.push_back(Line{{}, Style{palette_.prose, palette_.code_surface}});
            return;
        }
        HighlightedLine tokens = highlight_syntax_line(line, fence_lang);
        std::vector<Span> spans;
        spans.push_back(Span{"  ", make_style(palette_.muted, palette_.code_surface)});
        for (const auto& tok : tokens) {
            spans.push_back(Span{
                tok.text,
                make_style(syntax_color(tok.cls, palette_), palette_.code_surface)});
        }
        append_wrapped(std::move(spans), width, {}, {},
                       Style{palette_.prose, palette_.code_surface});
        return;
    }

    if (trimmed.rfind("```", 0) == 0 || trimmed.rfind("~~~", 0) == 0) {
        in_fence = true;
        fence_lang = normalize_language(trimmed.substr(3));
        lines_.push_back(Line{{}, Style{palette_.prose, palette_.code_surface}});
        return;
    }
    if (trimmed.empty()) {
        lines_.push_back(Line{{}, Style{palette_.prose, palette_.canvas}});
        return;
    }

    std::size_t level = 0;
    while (level < trimmed.size() && trimmed[level] == '#') {
        ++level;
    }
    if (level >= 1 && level <= 6 && level < trimmed.size() &&
        trimmed[level] == ' ') {
        const std::string title = trim_copy(trimmed.substr(level + 1));
        Style heading = make_style(palette_.prose, palette_.canvas, kAttrBold);
        append_wrapped({Span{title, heading}}, width, {}, {},
                       Style{palette_.prose, palette_.canvas});
        return;
    }

    std::size_t indent = 0;
    while (indent < trimmed.size() && trimmed[indent] == ' ') {
        ++indent;
    }
    std::string_view body = std::string_view(trimmed).substr(indent);
    Style coral = make_style(palette_.coral, palette_.canvas);
    if (body.size() >= 2 && (body[0] == '-' || body[0] == '*' || body[0] == '+') &&
        body[1] == ' ') {
        const std::size_t pad = std::min<std::size_t>(indent, 6);
        std::string first(1 + pad, ' ');
        first[pad] = '-';
        first.push_back(' ');
        std::string cont(pad + 2, ' ');
        append_wrapped(
            {Span{std::string(body.substr(2)), prose}},
            width,
            {Span{first, coral}},
            {Span{cont, prose}},
            Style{palette_.prose, palette_.canvas});
        return;
    }
    std::size_t digits = 0;
    while (digits < body.size() &&
           std::isdigit(static_cast<unsigned char>(body[digits])) != 0) {
        ++digits;
    }
    if (digits > 0 && digits + 1 < body.size() && body[digits] == '.' &&
        body[digits + 1] == ' ') {
        const std::string marker = std::string(body.substr(0, digits + 2));
        const std::string cont(marker.size(), ' ');
        append_wrapped(
            {Span{std::string(body.substr(digits + 2)), prose}},
            width,
            {Span{marker, coral}},
            {Span{cont, prose}},
            Style{palette_.prose, palette_.canvas});
        return;
    }
    if (body.size() >= 2 && body[0] == '>' && body[1] == ' ') {
        append_wrapped(
            {Span{std::string(body.substr(2)), prose}},
            width,
            {Span{"\xE2\x94\x82 ", make_style(palette_.muted, palette_.canvas)}},
            {Span{"\xE2\x94\x82 ", make_style(palette_.muted, palette_.canvas)}},
            Style{palette_.prose, palette_.canvas});
        return;
    }

    // Inline Markdown: `code`, **bold**, *italic*, [label](url).
    std::vector<Span> spans;
    std::string plain;
    std::size_t i = 0;
    auto flush_plain = [&]() {
        if (!plain.empty()) {
            spans.push_back(Span{std::move(plain), prose});
            plain.clear();
        }
    };
    while (i < body.size()) {
        if (body[i] == '`') {
            const std::size_t end = body.find('`', i + 1);
            if (end == std::string_view::npos) {
                plain.push_back(body[i++]);
                continue;
            }
            flush_plain();
            spans.push_back(Span{
                std::string(body.substr(i + 1, end - i - 1)),
                make_style(palette_.emerald, palette_.canvas)});
            i = end + 1;
            continue;
        }
        if (i + 1 < body.size() && body[i] == '*' && body[i + 1] == '*') {
            const std::size_t end = body.find("**", i + 2);
            if (end == std::string_view::npos) {
                plain.append("**");
                i += 2;
                continue;
            }
            flush_plain();
            spans.push_back(Span{
                std::string(body.substr(i + 2, end - i - 2)),
                make_style(palette_.prose, palette_.canvas, kAttrBold)});
            i = end + 2;
            continue;
        }
        if (body[i] == '*' || body[i] == '_') {
            const char mark = body[i];
            const std::size_t end = body.find(mark, i + 1);
            if (end == std::string_view::npos || end == i + 1) {
                plain.push_back(body[i++]);
                continue;
            }
            flush_plain();
            spans.push_back(Span{
                std::string(body.substr(i + 1, end - i - 1)),
                make_style(palette_.prose, palette_.canvas, kAttrItalic)});
            i = end + 1;
            continue;
        }
        if (body[i] == '[') {
            const std::size_t close = body.find(']', i + 1);
            if (close != std::string_view::npos && close + 1 < body.size() &&
                body[close + 1] == '(') {
                const std::size_t paren = body.find(')', close + 2);
                if (paren != std::string_view::npos) {
                    flush_plain();
                    spans.push_back(Span{
                        std::string(body.substr(i + 1, close - i - 1)),
                        make_style(palette_.auto_mode, palette_.canvas, kAttrUnderline)});
                    i = paren + 1;
                    continue;
                }
            }
            plain.push_back(body[i++]);
            continue;
        }
        plain.push_back(body[i++]);
    }
    flush_plain();
    if (spans.empty()) {
        spans.push_back(Span{std::string(body), prose});
    }
    append_wrapped(std::move(spans), width, {}, {},
                   Style{palette_.prose, palette_.canvas});
}

void TuiRenderer::append_diff(const core::ToolDiff& diff, std::size_t width, const Style& base_bg) {
    DiffRenderOptions opts;
    opts.term_cols = std::max<std::size_t>(1, width);
    opts.max_lines = 40;
    opts.gutter_prefix.clear();
    const std::string formatted =
        format_tool_diff(diff, config::make_theme(config::ThemeId::none), opts);
    for (const auto& line : split_lines(formatted)) {
        Style style = make_style(palette_.muted, base_bg.bg);
        Style bg = base_bg;
        if (line.rfind("+++", 0) == 0 || line.rfind("---", 0) == 0) {
            style = make_style(palette_.muted, base_bg.bg);
        } else if (!line.empty() && line.front() == '+') {
            style = make_style(palette_.diff_add_fg, palette_.diff_add_bg);
            bg = Style{palette_.diff_add_fg, palette_.diff_add_bg};
        } else if (!line.empty() && line.front() == '-') {
            style = make_style(palette_.diff_del_fg, palette_.diff_del_bg);
            bg = Style{palette_.diff_del_fg, palette_.diff_del_bg};
        } else if (!line.empty() && line.front() == '@') {
            style = make_style(palette_.auto_mode, base_bg.bg);
        }
        append_plain_line(
            line,
            style,
            width,
            {Span{"  ", make_style(palette_.muted, bg.bg)}},
            {Span{"  ", make_style(palette_.muted, bg.bg)}},
            bg);
    }
}

void TuiRenderer::build_activity(
    const TranscriptBlock& block,
    const TuiViewState& state,
    std::size_t width) {
    const bool running = block.running;
    std::string summary = format_activity_counts(block.counts());
    if (summary.empty()) {
        summary = "activity";
    }

    std::vector<Span> header;
    if (block.expanded) {
        header.push_back(Span{"- ", make_style(palette_.muted, palette_.canvas)});
    } else if (running) {
        const std::string frame(kSpinnerFrames.at(
            state.spinner_index % kSpinnerFrames.size()));
        header.push_back(Span{frame + " ", make_style(palette_.build, palette_.canvas)});
    } else {
        header.push_back(Span{"+ ", make_style(palette_.muted, palette_.canvas)});
    }
    header.push_back(Span{summary, make_style(palette_.muted, palette_.canvas)});
    append_wrapped(
        std::move(header), width, {}, {},
        Style{palette_.prose, palette_.canvas}, block.id, true);

    if (!block.expanded) {
        return;
    }

    for (const auto& item : block.items) {
        if (item.kind == ActivityKind::thought) {
            if (!state.show_thoughts) {
                continue;
            }
            const std::string body = trim_copy(item.body);
            if (body.empty()) {
                continue;
            }
            append_wrapped(
                {Span{body, make_style(palette_.muted, palette_.canvas, kAttrItalic)}},
                width,
                {Span{"  \xE2\x94\x82 ", make_style(palette_.border, palette_.canvas)}},
                {Span{"    ", make_style(palette_.border, palette_.canvas)}},
                Style{palette_.prose, palette_.canvas});
            continue;
        }

        std::vector<Span> title;
        title.push_back(Span{"  " + item.verb, make_style(palette_.prose, palette_.canvas)});
        if (!item.target.empty()) {
            title.push_back(Span{"(" + item.target + ")",
                                 make_style(palette_.muted, palette_.canvas)});
        }
        if (item.kind == ActivityKind::edit) {
            title.push_back(Span{
                " +" + std::to_string(item.added) + " -" + std::to_string(item.removed),
                make_style(item.ok ? palette_.emerald : palette_.error, palette_.canvas)});
        } else if (item.lines > 0) {
            title.push_back(Span{
                " \xC2\xB7 " + std::to_string(item.lines) +
                    (item.lines == 1 ? " line" : " lines"),
                make_style(palette_.muted, palette_.canvas)});
        }
        append_wrapped(std::move(title), width, {}, {},
                       Style{palette_.prose, palette_.canvas});

        if (item.kind == ActivityKind::edit && !item.diffs.empty()) {
            for (const auto& diff : item.diffs) {
                append_diff(diff, width, Style{palette_.prose, palette_.canvas});
            }
        } else if (item.kind == ActivityKind::command) {
            const auto body_lines = split_lines(item.body);
            const std::size_t cap = std::min<std::size_t>(body_lines.size(), 4);
            for (std::size_t i = 0; i < cap; ++i) {
                append_plain_line(
                    clip_text(body_lines[i], width),
                    make_style(palette_.muted, palette_.canvas),
                    width,
                    {Span{"    ", make_style(palette_.border, palette_.canvas)}},
                    {Span{"    ", make_style(palette_.border, palette_.canvas)}},
                    Style{palette_.prose, palette_.canvas});
            }
        } else if (!item.body.empty()) {
            const auto body_lines = split_lines(item.body);
            const std::size_t cap = std::min<std::size_t>(body_lines.size(), 2);
            for (std::size_t i = 0; i < cap; ++i) {
                append_plain_line(
                    clip_text(body_lines[i], width),
                    make_style(palette_.muted, palette_.canvas),
                    width,
                    {Span{"    ", make_style(palette_.border, palette_.canvas)}},
                    {Span{"    ", make_style(palette_.border, palette_.canvas)}},
                    Style{palette_.prose, palette_.canvas});
            }
        }
    }
}

void TuiRenderer::build_footer(const TranscriptBlock& block, std::size_t width) {
    std::vector<Span> spans;
    const std::string mode = std::string(mode_id(block.mode));
    spans.push_back(Span{
        std::string(mode_label(block.mode)),
        make_style(palette_.mode_color(mode), palette_.canvas, kAttrBold)});
    if (!block.model.empty()) {
        spans.push_back(Span{" \xC2\xB7 ", make_style(palette_.muted, palette_.canvas)});
        spans.push_back(Span{block.model, make_style(palette_.prose, palette_.canvas)});
    }
    std::ostringstream elapsed;
    elapsed.setf(std::ios::fixed);
    elapsed.precision(1);
    elapsed << block.elapsed_s;
    spans.push_back(Span{" \xC2\xB7 ", make_style(palette_.muted, palette_.canvas)});
    spans.push_back(Span{elapsed.str() + "s", make_style(palette_.muted, palette_.canvas)});
    if (block.tok_per_sec > 0.0) {
        std::ostringstream tps;
        tps.setf(std::ios::fixed);
        tps.precision(1);
        tps << block.tok_per_sec;
        spans.push_back(Span{" \xC2\xB7 ", make_style(palette_.muted, palette_.canvas)});
        spans.push_back(Span{tps.str() + " tok/s",
                             make_style(palette_.muted, palette_.canvas)});
    }
    append_wrapped(std::move(spans), width, {}, {},
                   Style{palette_.prose, palette_.canvas});
}

void TuiRenderer::build_notice(const TranscriptBlock& block, std::size_t width) {
    const config::Rgb color = block.failed ? palette_.error : palette_.auto_mode;
    append_wrapped(
        {Span{block.text, make_style(color, palette_.canvas)}},
        width, {}, {}, Style{color, palette_.canvas});
}

void TuiRenderer::build_lines(
    const Transcript& transcript,
    const TuiViewState& state,
    std::size_t width) {
    lines_.clear();
    for (const auto& block : transcript.blocks()) {
        if (!lines_.empty()) {
            lines_.push_back(Line{{}, Style{palette_.prose, palette_.canvas}});
        }
        switch (block.kind) {
            case TranscriptBlock::Kind::user:
                build_user(block, width);
                break;
            case TranscriptBlock::Kind::assistant:
                build_assistant(block, width);
                break;
            case TranscriptBlock::Kind::activity:
                build_activity(block, state, width);
                break;
            case TranscriptBlock::Kind::footer:
                build_footer(block, width);
                break;
            case TranscriptBlock::Kind::notice:
                build_notice(block, width);
                break;
        }
    }
}

std::string TuiRenderer::session_title(
    const Transcript& transcript,
    const TuiViewState& state) const {
    if (!state.session_title.empty()) {
        return state.session_title;
    }
    for (const auto& block : transcript.blocks()) {
        if (block.kind != TranscriptBlock::Kind::user) {
            continue;
        }
        std::string title = trim_copy(block.text);
        const std::size_t nl = title.find('\n');
        if (nl != std::string::npos) {
            title.resize(nl);
        }
        if (!title.empty()) {
            return clip_text(title, 80);
        }
    }
    return "Untitled session";
}

void TuiRenderer::draw_sidebar(
    ScreenBuffer& screen,
    const LayoutGeometry& layout,
    const Transcript& transcript,
    const TuiViewState& state) {
    if (!layout.sidebar_visible || layout.sidebar_w == 0) {
        return;
    }
    const Style sidebar = make_style(palette_.prose, palette_.sidebar);
    screen.fill_rect(layout.left_w, 0, layout.sidebar_w, layout.rows, sidebar);
    const std::size_t x = layout.left_w + 2;
    const std::size_t width = std::max<std::size_t>(1, layout.sidebar_inner_w);
    std::size_t y = 1;

    const std::string title = session_title(transcript, state);
    const auto title_lines = core::wrap_to_columns(title, width);
    std::size_t title_rows = 0;
    for (const auto& line : title_lines) {
        if (title_rows >= 3 || y >= layout.rows) {
            break;
        }
        (void)screen.put_text(x, y, line,
                              make_style(palette_.prose, palette_.sidebar, kAttrBold));
        ++y;
        ++title_rows;
    }
    if (title_rows == 0) {
        ++y;
    }
    y += 1;
    if (y >= layout.rows) {
        return;
    }
    (void)screen.put_text(x, y, "Context",
                          make_style(palette_.prose, palette_.sidebar, kAttrBold));
    ++y;
    if (y < layout.rows) {
        (void)screen.put_text(
            x, y, format_comma_tokens(state.context_used) + " tokens",
            make_style(palette_.muted, palette_.sidebar));
        ++y;
    }
    if (y < layout.rows) {
        (void)screen.put_text(
            x, y, std::to_string(usage_percent(state.context_used, state.context_size)) +
                      "% used",
            make_style(palette_.muted, palette_.sidebar));
        ++y;
    }
    if (!state.tier.empty() && y < layout.rows) {
        (void)screen.put_text(x, y, "Tier",
                              make_style(palette_.prose, palette_.sidebar, kAttrBold));
        ++y;
        if (y < layout.rows) {
            (void)screen.put_text(x, y, clip_text(state.tier, width),
                                  make_style(palette_.muted, palette_.sidebar));
            ++y;
        }
    }
    if (state.remote_control_active && y < layout.rows) {
        (void)screen.put_text(x, y, "Remote control",
                              make_style(palette_.prose, palette_.sidebar, kAttrBold));
        ++y;
        if (y < layout.rows) {
            const std::string instance =
                state.remote_instance.empty() ? "active" : state.remote_instance;
            (void)screen.put_text(x, y, clip_text(instance, width),
                                  make_style(palette_.build, palette_.sidebar));
            ++y;
        }
    }

    if (transcript.modified_files().empty()) {
        return;
    }
    y += 1;
    if (y >= layout.rows) {
        return;
    }
    (void)screen.put_text(x, y, "Modified Files",
                          make_style(palette_.prose, palette_.sidebar, kAttrBold));
    ++y;
    for (const auto& file : transcript.modified_files()) {
        if (y >= layout.rows) {
            break;
        }
        const std::string suffix = " +" + std::to_string(file.added) + " -" +
                                   std::to_string(file.removed);
        const std::size_t suffix_w = core::utf8_display_width(suffix);
        const std::size_t path_w = width > suffix_w ? width - suffix_w : 1;
        const std::string path = clip_text(file.path, path_w);
        std::size_t col = screen.put_text(
            x, y, path, make_style(palette_.prose, palette_.sidebar));
        col = screen.put_text(
            col, y, " +" + std::to_string(file.added),
            make_style(palette_.diff_add_fg, palette_.sidebar));
        (void)screen.put_text(
            col, y, " -" + std::to_string(file.removed),
            make_style(palette_.diff_del_fg, palette_.sidebar));
        ++y;
    }
}

void TuiRenderer::draw_status_bar(
    ScreenBuffer& screen,
    const LayoutGeometry& layout,
    const TuiViewState& state) {
    const Style canvas = make_style(palette_.prose, palette_.canvas);
    screen.fill_rect(0, layout.status_row, layout.left_w, 1, canvas);
    const char* home = std::getenv("HOME");
    std::string left = shorten_cwd(state.cwd, home != nullptr ? home : "");
    if (!state.git_branch.empty()) {
        left += " (" + state.git_branch + ")";
    }
    std::string avatar = "\xE2\x97\x86 " + left;
    const std::size_t left_w = screen.put_text(
        1, layout.status_row, avatar,
        make_style(palette_.build, palette_.canvas));

    std::vector<Span> right;
    if (state.remote_control_active) {
        right.push_back(Span{"\xE2\x97\x8F RC", make_style(palette_.build, palette_.canvas, kAttrBold)});
        right.push_back(Span{"  ", make_style(palette_.muted, palette_.canvas)});
    }
    right.push_back(Span{
        format_compact_tokens(state.context_used) + " (" +
            std::to_string(usage_percent(state.context_used, state.context_size)) + "%)",
        make_style(palette_.muted, palette_.canvas)});
    right.push_back(Span{"  ", make_style(palette_.muted, palette_.canvas)});
    right.push_back(Span{"ctrl+p", make_style(palette_.prose, palette_.canvas, kAttrBold)});
    right.push_back(Span{" commands", make_style(palette_.muted, palette_.canvas)});

    std::size_t right_w = 0;
    for (const auto& span : right) {
        right_w += core::utf8_display_width(span.text);
    }
    const std::size_t target_w = layout.left_w > 2 ? layout.left_w - 2 : layout.left_w;
    if (right_w + 2 > target_w) {
        right.clear();
        right.push_back(Span{"ctrl+p", make_style(palette_.prose, palette_.canvas, kAttrBold)});
        right.push_back(Span{" commands", make_style(palette_.muted, palette_.canvas)});
        right_w = core::utf8_display_width("ctrl+p commands");
    }
    if (right_w + 2 <= target_w && left_w + right_w + 4 <= layout.left_w) {
        std::size_t x = layout.left_w - right_w - 1;
        for (const auto& span : right) {
            x = screen.put_text(x, layout.status_row, span.text, span.style);
        }
    }
}

void TuiRenderer::draw_jump(
    ScreenBuffer& screen,
    const LayoutGeometry& layout,
    std::size_t scroll,
    TuiFrameInfo& info) {
    info.jump = JumpRegion{};
    if (scroll == 0 || layout.viewport_rows == 0) {
        return;
    }
    const std::string text = "Jump to latest \xE2\x86\x93";
    const std::size_t w = core::utf8_display_width(text);
    if (w + layout.viewport_left_pad + layout.viewport_right_pad > layout.left_w) {
        return;
    }
    const std::size_t x = layout.left_w - layout.viewport_right_pad - w;
    const std::size_t y = layout.viewport_rows - 1;
    screen.fill_rect(x, y, w, 1, Style{palette_.prose, palette_.canvas});
    (void)screen.put_text(x, y, text, make_style(palette_.muted, palette_.canvas));
    info.jump = JumpRegion{x, y, w, true};
}

void TuiRenderer::draw_permission(
    ScreenBuffer& screen,
    const LayoutGeometry& layout,
    const TuiViewState& state) {
    if (state.permission == nullptr || layout.composer_top == 0) {
        return;
    }
    const core::PermissionRequest& req = *state.permission;
    const std::size_t h = std::min<std::size_t>(
        state.permission_expanded ? 14 : 6, layout.composer_top);
    const std::size_t top = layout.composer_top - h;
    const Style card = make_style(palette_.prose, palette_.permission_card);
    screen.fill_rect(0, top, layout.left_w, h, card);
    for (std::size_t y = top; y < top + h; ++y) {
        (void)screen.put_text(0, y, "\xE2\x96\x8E",
                              make_style(palette_.amber, palette_.permission_card, kAttrBold));
    }
    const std::size_t x = 2;
    const std::size_t width = layout.left_w > 4 ? layout.left_w - 4 : 1;
    std::string title = core::sanitize_terminal_text(req.tool_title);
    if (title.empty()) {
        title = core::sanitize_terminal_text(req.tool_kind);
    }
    (void)screen.put_text(x, top, clip_text(title, width),
                          make_style(palette_.amber, palette_.permission_card, kAttrBold));

    std::size_t y = top + 1;
    const std::size_t preview_cap = state.permission_expanded ? 9 : 2;
    if (!req.diffs.empty()) {
        for (const auto& raw : req.diffs) {
            if (y >= top + h - 1) {
                break;
            }
            core::ToolDiff diff;
            diff.path = core::sanitize_terminal_text(raw.path);
            diff.old_text = core::sanitize_terminal_text(raw.old_text);
            diff.new_text = core::sanitize_terminal_text(raw.new_text);
            diff.has_old_text = raw.has_old_text;
            DiffRenderOptions opts;
            opts.term_cols = width;
            opts.max_lines = preview_cap;
            opts.gutter_prefix.clear();
            const std::string formatted =
                format_tool_diff(diff, config::make_theme(config::ThemeId::none), opts);
            for (const auto& line : split_lines(formatted)) {
                if (y >= top + h - 1) {
                    break;
                }
                Style style = make_style(palette_.muted, palette_.permission_card);
                if (!line.empty() && line.front() == '+') {
                    style = make_style(palette_.diff_add_fg, palette_.diff_add_bg);
                    screen.fill_rect(x, y, width, 1,
                                     Style{palette_.diff_add_fg, palette_.diff_add_bg});
                } else if (!line.empty() && line.front() == '-') {
                    style = make_style(palette_.diff_del_fg, palette_.diff_del_bg);
                    screen.fill_rect(x, y, width, 1,
                                     Style{palette_.diff_del_fg, palette_.diff_del_bg});
                }
                (void)screen.put_text(x, y, clip_text(line, width), style);
                ++y;
            }
        }
    } else {
        const auto preview_lines = split_lines(core::sanitize_terminal_text(req.preview));
        std::size_t shown = 0;
        for (const auto& line : preview_lines) {
            if (shown >= preview_cap || y >= top + h - 1) {
                break;
            }
            (void)screen.put_text(x, y, clip_text(line, width),
                                  make_style(palette_.muted, palette_.permission_card));
            ++y;
            ++shown;
        }
    }

    const std::string keys =
        "[y] Allow once  [a] Allow always  [n] Deny  [v] Full preview  [Esc] Cancel";
    const std::size_t key_y = top + h - 1;
    (void)screen.put_text(x, key_y, clip_text(keys, width),
                          make_style(palette_.amber, palette_.permission_card));
}

void TuiRenderer::draw_composer(
    ScreenBuffer& screen,
    const LayoutGeometry& layout,
    const TuiViewState& state,
    TuiFrameInfo& info) {
    const Style card = make_style(palette_.prose, palette_.card);
    screen.fill_rect(0, layout.composer_top, layout.left_w, layout.composer_h, card);
    const config::Rgb accent = palette_.mode_color(mode_id(state.mode));
    for (std::size_t y = layout.composer_top; y < layout.composer_top + layout.composer_h;
         ++y) {
        (void)screen.put_text(0, y, "\xE2\x96\x8E", make_style(accent, palette_.card));
    }

    const std::size_t width = layout.left_w > 4 ? layout.left_w - 4 : 1;
    const ComposerLayout comp =
        layout_composer(state.prompt_text, state.prompt_cursor, width);
    info.composer_text_rows = std::min<std::size_t>(comp.text_rows, 6);

    const std::size_t visible_rows =
        layout.composer_h > 2 ? layout.composer_h - 2 : 1;
    std::size_t start_row = 0;
    if (comp.cursor_line >= visible_rows) {
        start_row = comp.cursor_line - visible_rows + 1;
    }
    const std::size_t max_rows = std::min<std::size_t>(visible_rows, comp.lines.size());
    for (std::size_t i = 0; i < max_rows; ++i) {
        const std::size_t line_idx = start_row + i;
        if (line_idx >= comp.lines.size()) {
            break;
        }
        const std::size_t y = layout.composer_top + i;
        (void)screen.put_text(2, y, comp.lines[line_idx].text,
                              make_style(palette_.prose, palette_.card));
    }

    const std::size_t meta_y = layout.composer_top + layout.composer_h - 1;
    std::size_t x = 2;
    x = screen.put_text(x, meta_y, std::string(mode_label(state.mode)),
                        make_style(accent, palette_.card, kAttrBold));
    if (!state.submode.empty()) {
        x = screen.put_text(x, meta_y, " " + state.submode,
                            make_style(palette_.muted, palette_.card));
    }
    x = screen.put_text(x, meta_y, " \xC2\xB7 ", make_style(palette_.muted, palette_.card));
    if (!state.model.empty()) {
        x = screen.put_text(x, meta_y, state.model,
                            make_style(palette_.white, palette_.card, kAttrBold));
        x = screen.put_text(x, meta_y, " " + state.provider,
                            make_style(palette_.muted, palette_.card));
        x = screen.put_text(x, meta_y, " \xC2\xB7 ",
                            make_style(palette_.muted, palette_.card));
    }
    (void)screen.put_text(x, meta_y, state.effort,
                          make_style(palette_.amber, palette_.card));

    if (state.composer_focused && comp.cursor_line >= start_row) {
        const std::size_t cursor_y =
            layout.composer_top + (comp.cursor_line - start_row);
        if (cursor_y < meta_y) {
            screen.set_cursor(
                static_cast<int>(2 + comp.cursor_col),
                static_cast<int>(cursor_y),
                true);
        }
    } else {
        screen.hide_cursor();
    }
}

void TuiRenderer::draw_palette(
    ScreenBuffer& screen,
    const TuiViewState& state,
    const CommandPalette& palette,
    TuiFrameInfo& info) {
    (void)state;
    if (!palette.is_open()) {
        info.palette_rect = Rect{};
        return;
    }
    const Rect rect = centered_modal(screen.cols(), screen.rows(), 64, 16);
    info.palette_rect = rect;
    const Style modal = make_style(palette_.prose, palette_.modal);
    screen.fill_rect(rect.x, rect.y, rect.w, rect.h, modal);
    const std::size_t x = rect.x + 2;
    const std::size_t width = rect.w > 4 ? rect.w - 4 : 1;

    (void)screen.put_text(x, rect.y + 1, "Commands",
                          make_style(palette_.prose, palette_.modal, kAttrBold));
    (void)screen.put_text(x, rect.y + 2, "\xE2\x9D\xAF ",
                          make_style(palette_.build, palette_.modal, kAttrBold));
    if (palette.query().empty()) {
        (void)screen.put_text(x + 2, rect.y + 2, "type to filter",
                              make_style(palette_.muted, palette_.modal));
    } else {
        (void)screen.put_text(x + 2, rect.y + 2,
                              clip_text(palette.query(), width - 2),
                              make_style(palette_.prose, palette_.modal));
    }
    if (rect.h > 5) {
        std::string rule;
        rule.reserve(width);
        for (std::size_t i = 0; i < width; ++i) {
            rule.append("\xE2\x94\x80");
        }
        (void)screen.put_text(x, rect.y + 3, rule,
                              make_style(palette_.border, palette_.modal));
    }

    const auto& filtered = palette.filtered();
    const std::size_t rows = rect.h > 6 ? rect.h - 6 : 1;
    std::size_t start = 0;
    if (palette.selected_index() >= rows) {
        start = palette.selected_index() - rows + 1;
    }
    for (std::size_t i = 0; i < rows; ++i) {
        const std::size_t index = start + i;
        if (index >= filtered.size()) {
            break;
        }
        const std::size_t y = rect.y + 4 + i;
        const bool selected = index == palette.selected_index();
        if (selected) {
            screen.fill_rect(rect.x + 1, y, rect.w > 2 ? rect.w - 2 : 1, 1,
                             Style{palette_.prose, config::Rgb{42, 42, 46}});
            (void)screen.put_text(rect.x + 1, y, "\xE2\x96\x8E",
                                  make_style(palette_.build,
                                             config::Rgb{42, 42, 46}, kAttrBold));
        }
        const auto& entry = filtered[index];
        Style label_style = make_style(
            selected ? palette_.white : palette_.prose,
            selected ? config::Rgb{42, 42, 46} : palette_.modal,
            selected ? kAttrBold : 0);
        const std::size_t label_w =
            screen.put_text(x, y, clip_text(entry.label, width), label_style);
        if (!entry.detail.empty() && label_w + 2 < x + width) {
            const std::size_t avail = x + width - label_w - 2;
            (void)screen.put_text(label_w + 2, y, clip_text(entry.detail, avail),
                                  make_style(palette_.muted, palette_.modal));
        }
    }

    const std::string footer =
        "\xE2\x86\x91\xE2\x86\x93 navigate   \xE2\x86\xB5 run   esc close";
    (void)screen.put_text(x, rect.y + rect.h - 2, clip_text(footer, width),
                          make_style(palette_.muted, palette_.modal));
    const std::size_t query_w = core::utf8_display_width(palette.query());
    screen.set_cursor(static_cast<int>(x + 2 + query_w),
                      static_cast<int>(rect.y + 2), true);
}

void TuiRenderer::draw_completion(
    ScreenBuffer& screen,
    const LayoutGeometry& layout,
    const CompletionMenu* completion,
    TuiFrameInfo& info) {
    info.completion_rect = Rect{};
    if (completion == nullptr || !completion->is_open() ||
        completion->entries().empty()) {
        return;
    }
    if (layout.left_w < 24 || layout.composer_top < 4) {
        return;
    }

    const std::size_t width =
        std::min<std::size_t>(76, layout.left_w > 4 ? layout.left_w - 4 : layout.left_w);
    const std::size_t max_visible = std::min<std::size_t>(
        24, layout.composer_top > 3 ? layout.composer_top - 3 : 0);
    if (max_visible == 0 || width < 12) {
        return;
    }
    const auto& entries = completion->entries();
    const std::size_t visible = std::min(entries.size(), max_visible);
    const std::size_t height = visible + 2;
    const std::size_t x = (layout.left_w - width) / 2;
    const std::size_t y = layout.composer_top - height;

    const Rect rect{x, y, width, height};
    info.completion_rect = rect;
    const Style modal = make_style(palette_.prose, palette_.modal);
    screen.fill_rect(rect.x, rect.y, rect.w, rect.h, modal);

    const std::size_t inner_x = rect.x + 2;
    const std::size_t inner_w = rect.w > 4 ? rect.w - 4 : 1;
    (void)screen.put_text(inner_x, rect.y, clip_text(completion->title(), inner_w),
                          make_style(palette_.muted, palette_.modal, kAttrBold));

    std::size_t start = 0;
    if (completion->selected_index() >= visible) {
        start = completion->selected_index() - visible + 1;
    }
    const config::Rgb selection_bg{42, 42, 46};
    for (std::size_t i = 0; i < visible; ++i) {
        const std::size_t index = start + i;
        if (index >= entries.size()) {
            break;
        }
        const std::size_t row_y = rect.y + 1 + i;
        const bool selected = index == completion->selected_index();
        if (selected) {
            screen.fill_rect(rect.x + 1, row_y, rect.w > 2 ? rect.w - 2 : 1, 1,
                             Style{palette_.prose, selection_bg});
            (void)screen.put_text(rect.x + 1, row_y, "\xE2\x96\x8E",
                                  make_style(palette_.build, selection_bg, kAttrBold));
        }
        const auto& entry = entries[index];
        const Style label_style = make_style(
            selected ? palette_.white : palette_.prose,
            selected ? selection_bg : palette_.modal,
            selected ? kAttrBold : 0);
        const std::size_t label_style_end =
            screen.put_text(inner_x, row_y, clip_text(entry.label, inner_w), label_style);

        config::Rgb tag_color = palette_.muted;
        if (entry.tag == "server") {
            tag_color = palette_.build;
        } else if (entry.tag == "file") {
            tag_color = palette_.amber;
        }
        const std::size_t tag_w = core::utf8_display_width(entry.tag);
        if (!entry.tag.empty() && tag_w + 2 < inner_w) {
            const std::size_t tag_x = rect.x + rect.w - 2 - tag_w;
            (void)screen.put_text(
                tag_x, row_y, entry.tag,
                make_style(tag_color, selected ? selection_bg : palette_.modal));
            const std::size_t detail_limit =
                tag_x > label_style_end + 2 ? tag_x - label_style_end - 2 : 0;
            if (!entry.detail.empty() && detail_limit > 1) {
                (void)screen.put_text(
                    label_style_end + 2, row_y, clip_text(entry.detail, detail_limit),
                    make_style(palette_.muted, selected ? selection_bg : palette_.modal));
            }
        } else if (!entry.detail.empty() && label_style_end + 2 < inner_x + inner_w) {
            const std::size_t avail = inner_x + inner_w - label_style_end - 2;
            (void)screen.put_text(
                label_style_end + 2, row_y, clip_text(entry.detail, avail),
                make_style(palette_.muted, selected ? selection_bg : palette_.modal));
        }
    }

    (void)screen.put_text(inner_x, rect.y + rect.h - 1,
                          clip_text(completion->hint(), inner_w),
                          make_style(palette_.muted, palette_.modal));
}

void TuiRenderer::draw_picker(ScreenBuffer& screen, const Picker* picker) {
    if (picker == nullptr || !picker->is_open() || picker->options().empty()) {
        return;
    }
    const auto& options = picker->options();
    const std::size_t preferred_h = std::min<std::size_t>(options.size() + 4, 18);
    const Rect rect = centered_modal(screen.cols(), screen.rows(), 60, preferred_h);
    if (rect.w < 12 || rect.h < 4) {
        return;
    }
    const Style modal = make_style(palette_.prose, palette_.modal);
    screen.fill_rect(rect.x, rect.y, rect.w, rect.h, modal);
    const std::size_t inner_x = rect.x + 2;
    const std::size_t inner_w = rect.w > 4 ? rect.w - 4 : 1;
    (void)screen.put_text(inner_x, rect.y + 1,
                          clip_text(picker->title(), inner_w),
                          make_style(palette_.prose, palette_.modal, kAttrBold));

    const std::size_t visible = rect.h > 4 ? rect.h - 4 : 1;
    std::size_t start = 0;
    if (picker->selected_index() >= visible) {
        start = picker->selected_index() - visible + 1;
    }
    const config::Rgb selection_bg{42, 42, 46};
    for (std::size_t i = 0; i < visible; ++i) {
        const std::size_t index = start + i;
        if (index >= options.size()) {
            break;
        }
        const std::size_t row_y = rect.y + 2 + i;
        const bool selected = index == picker->selected_index();
        const bool current = options[index].value == picker->current_value();
        if (selected) {
            screen.fill_rect(rect.x + 1, row_y, rect.w > 2 ? rect.w - 2 : 1, 1,
                             Style{palette_.prose, selection_bg});
            (void)screen.put_text(rect.x + 1, row_y, "\xE2\x96\x8E",
                                  make_style(palette_.build, selection_bg, kAttrBold));
        }
        const config::Rgb bg = selected ? selection_bg : palette_.modal;
        (void)screen.put_text(inner_x, row_y, current ? "\xE2\x9C\x93" : " ",
                              make_style(palette_.emerald, bg, kAttrBold));
        const std::size_t label_end = screen.put_text(
            inner_x + 2, row_y, clip_text(options[index].label, inner_w - 2),
            make_style(selected ? palette_.white : palette_.prose, bg,
                       selected ? kAttrBold : 0));
        if (!options[index].detail.empty() && label_end + 2 < inner_x + inner_w) {
            const std::size_t avail = inner_x + inner_w - label_end - 2;
            (void)screen.put_text(label_end + 2, row_y,
                                  clip_text(options[index].detail, avail),
                                  make_style(palette_.muted, bg));
        }
    }

    (void)screen.put_text(
        inner_x, rect.y + rect.h - 2,
        clip_text("\xE2\x86\x91\xE2\x86\x93 select   \xE2\x86\xB5 apply   esc cancel",
                  inner_w),
        make_style(palette_.muted, palette_.modal));
    screen.hide_cursor();
}

TuiFrameInfo TuiRenderer::draw(
    ScreenBuffer& screen,
    const Transcript& transcript,
    const TuiViewState& state,
    const CommandPalette* palette,
    const CompletionMenu* completion,
    const Picker* picker) {
    TuiFrameInfo info;
    const std::size_t cols = screen.cols();
    const std::size_t rows = screen.rows();

    const std::size_t preliminary_left = compute_layout(
        cols, rows, state.sidebar_enabled, 1).left_w;
    const std::size_t prompt_width = preliminary_left > 4 ? preliminary_left - 4 : 1;
    const ComposerLayout initial =
        layout_composer(state.prompt_text, state.prompt_cursor, prompt_width);
    info.composer_text_rows = std::min<std::size_t>(initial.text_rows, 6);

    LayoutGeometry layout =
        compute_layout(cols, rows, state.sidebar_enabled, info.composer_text_rows);
    const std::size_t width = layout.content_w;

    build_lines(transcript, state, width);

    screen.clear(Style{palette_.prose, palette_.canvas});
    const Style canvas = make_style(palette_.prose, palette_.canvas);
    screen.fill_rect(0, 0, layout.left_w, layout.rows, canvas);
    if (layout.sidebar_visible) {
        screen.fill_rect(layout.left_w, 0, layout.sidebar_w, layout.rows,
                         Style{palette_.prose, palette_.sidebar});
    }

    info.total_lines = lines_.size();
    info.max_scroll = layout.viewport_rows > 0 && info.total_lines > layout.viewport_rows
                          ? info.total_lines - layout.viewport_rows
                          : 0;
    const std::size_t scroll = std::min(state.scroll_lines, info.max_scroll);
    const std::size_t top = info.max_scroll - scroll;
    const std::size_t vh = layout.viewport_rows;

    for (std::size_t y = 0; y < vh; ++y) {
        const std::size_t index = top + y;
        if (index >= lines_.size()) {
            break;
        }
        const Line& line = lines_[index];
        screen.fill_rect(layout.viewport_left_pad, y, width, 1, line.bg);
        std::size_t x = layout.viewport_left_pad;
        for (const auto& span : line.spans) {
            x = screen.put_text(x, y, span.text, span.style);
        }
        if (line.activity_header && line.activity_id != 0) {
            info.activity_hits.push_back(
                HitRegion{layout.viewport_left_pad, y, width, line.activity_id});
        }
    }

    draw_jump(screen, layout, scroll, info);
    draw_sidebar(screen, layout, transcript, state);
    draw_status_bar(screen, layout, state);
    draw_permission(screen, layout, state);
    draw_composer(screen, layout, state, info);
    draw_completion(screen, layout, completion, info);
    if (palette != nullptr) {
        draw_palette(screen, state, *palette, info);
    }
    draw_picker(screen, picker);
    return info;
}

}  // namespace agy::render
