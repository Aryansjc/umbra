#include "markdown_stream.hpp"

#include <algorithm>
#include <cctype>

#include "utf8_width.hpp"

namespace agy::render {

namespace {

std::size_t expected_utf8_len(unsigned char lead) noexcept {
    if (lead < 0x80U) return 1;
    if (lead >= 0xC2U && lead <= 0xDFU) return 2;
    if (lead >= 0xE0U && lead <= 0xEFU) return 3;
    if (lead >= 0xF0U && lead <= 0xF4U) return 4;
    return 0;
}

bool is_word_char(char c) noexcept {
    return std::isalnum(static_cast<unsigned char>(c)) != 0;
}

bool is_horizontal_rule(std::string_view line) noexcept {
    std::size_t i = 0;
    while (i < line.size() && line[i] == ' ') ++i;
    if (i >= line.size()) return false;
    const char marker = line[i];
    if (marker != '-' && marker != '*' && marker != '_') return false;
    std::size_t count = 0;
    for (; i < line.size(); ++i) {
        if (line[i] == marker) {
            ++count;
        } else if (line[i] != ' ') {
            return false;
        }
    }
    return count >= 3;
}

bool parse_fence_open(
    std::string_view line,
    char& ch_out,
    std::size_t& len_out,
    std::string_view& lang_out) noexcept {
    std::size_t i = 0;
    while (i < line.size() && i < 3 && line[i] == ' ') ++i;
    if (i >= line.size() || (line[i] != '`' && line[i] != '~')) {
        return false;
    }
    const char fc = line[i];
    std::size_t count = 0;
    while (i < line.size() && line[i] == fc) {
        ++count;
        ++i;
    }
    if (count < 3) {
        return false;
    }
    while (i < line.size() && line[i] == ' ') ++i;
    std::size_t end = line.size();
    while (end > i && line[end - 1] == ' ') --end;
    if (fc == '`') {
        for (std::size_t k = i; k < end; ++k) {
            if (line[k] == '`') return false;
        }
    }
    ch_out = fc;
    len_out = count;
    lang_out = line.substr(i, end - i);
    return true;
}

bool is_fence_close(std::string_view line, char fc, std::size_t min_len) noexcept {
    std::size_t i = 0;
    while (i < line.size() && i < 3 && line[i] == ' ') ++i;
    std::size_t count = 0;
    while (i < line.size() && line[i] == fc) {
        ++count;
        ++i;
    }
    if (count < min_len) return false;
    while (i < line.size()) {
        if (line[i] != ' ' && line[i] != '\t') return false;
        ++i;
    }
    return true;
}

/// URL safe for OSC 8 emission, or empty when it contains bytes that could
/// break out of the escape sequence.
std::string sanitize_link_url(std::string_view url) {
    std::size_t begin = 0;
    std::size_t end = url.size();
    while (begin < end && url[begin] == ' ') ++begin;
    while (end > begin && url[end - 1] == ' ') --end;
    url = url.substr(begin, end - begin);
    if (url.empty()) {
        return {};
    }
    for (const char ch : url) {
        const auto uc = static_cast<unsigned char>(ch);
        if (uc < 0x20U || uc == 0x7FU || ch == '\x07') {
            return {};
        }
    }
    return std::string(url);
}

std::string clip_plain(std::string_view text, std::size_t max_cols) {
    if (core::utf8_display_width(text) <= max_cols) {
        return std::string(text);
    }
    if (max_cols == 0) {
        return {};
    }
    std::string clipped = core::truncate_to_columns(text, max_cols - 1);
    clipped.append("\xE2\x80\xA6");  // …
    return clipped;
}

std::string spaces(std::size_t count) {
    // Braces would pick initializer_list<char> and narrow the count.
    // NOLINTNEXTLINE(modernize-return-braced-init-list)
    return std::string(count, ' ');
}

std::string_view trim_right(std::string_view s) noexcept {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
        s.remove_suffix(1);
    }
    return s;
}

}  // namespace

MarkdownStream::MarkdownStream(const config::Theme& theme, std::size_t term_cols)
    : theme_(theme), term_cols_(std::max<std::size_t>(4, term_cols)) {}

void MarkdownStream::set_term_cols(std::size_t cols) noexcept {
    term_cols_ = std::max<std::size_t>(4, cols);
}

std::size_t MarkdownStream::prose_cols() const noexcept {
    return std::min<std::size_t>(term_cols_, 100);
}

void MarkdownStream::reset() {
    utf8_carry_.clear();
    current_line_.clear();
    in_fence_ = false;
    fence_char_ = '`';
    fence_len_ = 0;
    lane_started_ = false;
    last_line_blank_ = true;
}

std::string MarkdownStream::feed(std::string_view chunk) {
    std::string out;
    for (const char raw : chunk) {
        const auto byte = static_cast<unsigned char>(raw);

        if (!utf8_carry_.empty()) {
            if ((byte & 0xC0U) == 0x80U) {
                utf8_carry_.push_back(raw);
                const std::size_t need =
                    expected_utf8_len(static_cast<unsigned char>(utf8_carry_[0]));
                if (utf8_carry_.size() == need) {
                    current_line_.append(utf8_carry_);
                    utf8_carry_.clear();
                }
                continue;
            }
            current_line_.append("\xEF\xBF\xBD");
            utf8_carry_.clear();
        }

        if (byte >= 0x80U) {
            const std::size_t need = expected_utf8_len(byte);
            if (need >= 2) {
                utf8_carry_.push_back(raw);
            } else {
                current_line_.append("\xEF\xBF\xBD");
            }
            continue;
        }

        if (raw == '\n') {
            if (!current_line_.empty() && current_line_.back() == '\r') {
                current_line_.pop_back();
            }
            out.append(render_completed_line(current_line_));
            current_line_.clear();
        } else {
            current_line_.push_back(raw);
        }
    }
    return out;
}

std::string MarkdownStream::flush_turn() {
    std::string out;
    if (!utf8_carry_.empty()) {
        current_line_.append("\xEF\xBF\xBD");
        utf8_carry_.clear();
    }
    if (!current_line_.empty()) {
        if (current_line_.back() == '\r') {
            current_line_.pop_back();
        }
        out.append(render_completed_line(current_line_));
        current_line_.clear();
    }
    if (in_fence_) {
        out.append(theme_.border);
        out.append("  └─");
        out.append(theme_.reset);
        out.push_back('\n');
        in_fence_ = false;
    }
    return out;
}

std::string MarkdownStream::take_lane_prefix() {
    std::string out;
    if (!lane_started_) {
        out.append(theme_.answer_dot);
        out.append("● ");
        out.append(theme_.reset);
        lane_started_ = true;
    } else {
        out.append("  ");
    }
    out.append(theme_.prose);
    last_line_blank_ = false;
    return out;
}

std::string MarkdownStream::take_structural_prefix() {
    std::string out;
    if (!lane_started_) {
        out.append(theme_.answer_dot);
        out.append("●");
        out.append(theme_.reset);
        out.push_back('\n');
        lane_started_ = true;
    }
    out.append(theme_.border);
    out.append("  ");
    last_line_blank_ = false;
    return out;
}

std::string MarkdownStream::emit_wrapped(
    std::string_view styled,
    std::string_view first_tail,
    std::string_view cont_prefix) {
    std::string first_prefix = take_lane_prefix();
    first_prefix.append(first_tail);
    const auto lines =
        core::wrap_to_columns(styled, prose_cols(), cont_prefix, first_prefix);
    std::string out;
    for (const auto& line : lines) {
        out.append(line);
        out.append(theme_.reset);
        out.push_back('\n');
    }
    last_line_blank_ = false;
    return out;
}

std::string MarkdownStream::transient_preview() const {
    if (current_line_.empty()) {
        return {};
    }
    std::string_view line_view(current_line_);
    if (!line_view.empty() && line_view.back() == '\r') {
        line_view.remove_suffix(1);
    }
    if (in_fence_) {
        return core::truncate_to_columns(
            std::string(theme_.border) + "  │ " + std::string(theme_.reset) +
                clip_code_line(line_view),
            prose_cols());
    }

    std::string prefix;
    if (!lane_started_) {
        prefix.append(theme_.answer_dot);
        prefix.append("● ");
        prefix.append(theme_.reset);
    } else {
        prefix.append("  ");
    }
    prefix.append(theme_.prose);

    std::string styled = render_inline(line_view);
    if (!line_view.empty() && line_view[0] == '#') {
        std::size_t hashes = 0;
        while (hashes < line_view.size() && hashes < 6 && line_view[hashes] == '#') {
            ++hashes;
        }
        if (hashes < line_view.size() && line_view[hashes] == ' ') {
            prefix.append(theme_.heading);
            styled = render_inline(line_view.substr(hashes + 1));
        }
    } else {
        std::size_t indent = 0;
        while (indent < line_view.size() && line_view[indent] == ' ') ++indent;
        if (indent + 1 < line_view.size() &&
            (line_view[indent] == '-' || line_view[indent] == '*' ||
             line_view[indent] == '+') &&
            line_view[indent + 1] == ' ') {
            prefix.append(theme_.accent);
            prefix.append("• ");
            prefix.append(theme_.reset);
            prefix.append(theme_.prose);
            styled = render_inline(line_view.substr(indent + 2));
        }
    }

    std::string out = prefix;
    out.append(styled);
    out.append(theme_.reset);
    return core::truncate_to_columns(out, term_cols_);
}

std::string MarkdownStream::render_inline(std::string_view text) const {
    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;

    while (i < text.size()) {
        // Markdown inline link: [label](url); label may contain balanced brackets.
        if (text[i] == '[') {
            std::size_t close = i + 1;
            int depth = 1;
            while (close < text.size()) {
                if (text[close] == '\\' && close + 1 < text.size()) {
                    close += 2;
                    continue;
                }
                if (text[close] == '[') {
                    ++depth;
                } else if (text[close] == ']') {
                    --depth;
                    if (depth == 0) {
                        break;
                    }
                }
                ++close;
            }
            if (close < text.size() && close + 1 < text.size() &&
                text[close + 1] == '(') {
                std::size_t url_end = close + 2;
                int parens = 1;
                while (url_end < text.size()) {
                    if (text[url_end] == '\\' && url_end + 1 < text.size()) {
                        url_end += 2;
                        continue;
                    }
                    if (text[url_end] == '(') {
                        ++parens;
                    } else if (text[url_end] == ')') {
                        --parens;
                        if (parens == 0) {
                            break;
                        }
                    }
                    ++url_end;
                }
                if (url_end < text.size() && url_end > close + 2) {
                    const std::string_view label =
                        text.substr(i + 1, close - (i + 1));
                    const std::string url = sanitize_link_url(
                        text.substr(close + 2, url_end - (close + 2)));
                    if (!label.empty()) {
                        const std::string styled_label = render_inline(label);
                        if (theme_.ansi_enabled && !url.empty()) {
                            out.append("\x1b]8;;");
                            out.append(url);
                            out.append("\x1b\\");
                            out.append(theme_.link);
                            out.append(styled_label);
                            out.append(theme_.reset);
                            out.append(theme_.prose);
                            out.append("\x1b]8;;\x1b\\");
                        } else {
                            out.append(styled_label);
                        }
                        i = url_end + 1;
                        continue;
                    }
                }
            }
        }

        // Inline code span `...`
        if (text[i] == '`') {
            std::size_t ticks = 0;
            while (i + ticks < text.size() && text[i + ticks] == '`') {
                ++ticks;
            }
            const std::string delim(ticks, '`');
            const std::size_t close = text.find(delim, i + ticks);
            if (close != std::string_view::npos) {
                std::string_view code =
                    text.substr(i + ticks, close - (i + ticks));
                if (code.size() >= 2 && code.front() == ' ' && code.back() == ' ') {
                    code.remove_prefix(1);
                    code.remove_suffix(1);
                }
                out.append(theme_.code_pill);
                out.append(code);
                out.append(theme_.reset);
                out.append(theme_.prose);
                i = close + ticks;
                continue;
            }
        }

        // Bold **...** or __...__
        if (i + 1 < text.size() &&
            ((text[i] == '*' && text[i + 1] == '*') ||
             (text[i] == '_' && text[i + 1] == '_'))) {
            const std::string_view delim = text.substr(i, 2);
            const std::size_t close = text.find(delim, i + 2);
            if (close != std::string_view::npos && close > i + 2) {
                out.append(theme_.bold);
                out.append(render_inline(text.substr(i + 2, close - (i + 2))));
                out.append(theme_.reset);
                out.append(theme_.prose);
                i = close + 2;
                continue;
            }
        }

        // Italic *...* or _..._ (avoid snake_case identifiers)
        if (text[i] == '*' || text[i] == '_') {
            const char marker = text[i];
            const bool left_ok =
                marker == '*' || i == 0 ||
                !is_word_char(text[i - 1]);
            std::size_t close = text.find(marker, i + 1);
            while (close != std::string_view::npos) {
                if (marker == '*' || close + 1 == text.size() ||
                    !is_word_char(text[close + 1])) {
                    break;
                }
                close = text.find(marker, close + 1);
            }
            if (left_ok && close != std::string_view::npos && close > i + 1 &&
                text[i + 1] != ' ' && text[close - 1] != ' ') {
                out.append(theme_.italic);
                out.append(render_inline(text.substr(i + 1, close - (i + 1))));
                out.append(theme_.reset);
                out.append(theme_.prose);
                i = close + 1;
                continue;
            }
        }

        out.push_back(text[i]);
        ++i;
    }
    return out;
}

std::string MarkdownStream::render_heading(std::string_view title) {
    std::string out;
    if (lane_started_ && !last_line_blank_) {
        out.push_back('\n');
        last_line_blank_ = true;
    }
    const std::string styled =
        std::string(theme_.heading) + render_inline(trim_right(title));
    out.append(emit_wrapped(styled, "", std::string("  ") + std::string(theme_.prose)));
    return out;
}

std::string MarkdownStream::render_bullet(
    std::string_view item,
    std::string_view marker,
    bool ordered) {
    const std::size_t marker_w = core::utf8_display_width(marker);
    std::string cont = "  ";
    cont.append(spaces(marker_w));
    cont.append(theme_.prose);

    std::string first_tail;
    first_tail.append(theme_.accent);
    first_tail.append(marker);
    first_tail.append(theme_.reset);
    first_tail.append(theme_.prose);

    (void)ordered;
    return emit_wrapped(render_inline(item), first_tail, cont);
}

std::string MarkdownStream::clip_code_line(std::string_view line) const {
    const std::size_t lane = prose_cols();
    const std::size_t avail = lane > 4 ? lane - 4 : 1;
    return clip_plain(line, avail);
}

std::string MarkdownStream::render_completed_line(std::string_view line) {
    if (in_fence_) {
        if (is_fence_close(line, fence_char_, fence_len_)) {
            in_fence_ = false;
            std::string out;
            out.append(theme_.border);
            out.append("  └─");
            out.append(theme_.reset);
            out.push_back('\n');
            last_line_blank_ = false;
            return out;
        }
        std::string out;
        out.append(theme_.border);
        out.append("  │ ");
        out.append(theme_.reset);
        out.append(theme_.prose);
        out.append(clip_code_line(line));
        out.append(theme_.reset);
        out.push_back('\n');
        last_line_blank_ = false;
        return out;
    }

    char fc = '`';
    std::size_t flen = 0;
    std::string_view lang;
    if (parse_fence_open(line, fc, flen, lang)) {
        std::string out = take_structural_prefix();
        out.append("┌─");
        if (!lang.empty()) {
            out.push_back(' ');
            out.append(theme_.info);
            out.append(lang);
            out.append(theme_.reset);
        }
        out.push_back('\n');
        in_fence_ = true;
        fence_char_ = fc;
        fence_len_ = flen;
        last_line_blank_ = false;
        return out;
    }

    if (line.empty()) {
        if (!lane_started_ || last_line_blank_) {
            return {};
        }
        last_line_blank_ = true;
        return "\n";
    }

    if (is_horizontal_rule(line)) {
        std::string out = take_lane_prefix();
        const std::size_t rule_w =
            std::min<std::size_t>(prose_cols() > 2 ? prose_cols() - 2 : 1, 40);
        out.append(theme_.dim);
        out.append(std::string(rule_w, '-'));
        out.append(theme_.reset);
        out.push_back('\n');
        last_line_blank_ = false;
        return out;
    }

    // Headings #..######
    if (line[0] == '#') {
        std::size_t hashes = 0;
        while (hashes < line.size() && hashes < 6 && line[hashes] == '#') {
            ++hashes;
        }
        if (hashes < line.size() && line[hashes] == ' ') {
            return render_heading(line.substr(hashes + 1));
        }
    }

    // Blockquote > ...
    if (line[0] == '>') {
        std::size_t pos = 1;
        if (pos < line.size() && line[pos] == ' ') ++pos;
        std::string first_tail;
        first_tail.append(theme_.border);
        first_tail.append("│ ");
        first_tail.append(theme_.reset);
        first_tail.append(theme_.prose);
        std::string cont = "    ";
        cont.append(theme_.prose);
        return emit_wrapped(render_inline(line.substr(pos)), first_tail, cont);
    }

    std::size_t indent = 0;
    while (indent < line.size() && line[indent] == ' ') ++indent;

    // Unordered list (- / * / +)
    if (indent + 1 < line.size() &&
        (line[indent] == '-' || line[indent] == '*' || line[indent] == '+') &&
        line[indent + 1] == ' ') {
        return render_bullet(line.substr(indent + 2), "• ", false);
    }

    // Ordered list (digits + ". ")
    std::size_t d_end = indent;
    while (d_end < line.size() &&
           std::isdigit(static_cast<unsigned char>(line[d_end])) != 0) {
        ++d_end;
    }
    if (d_end > indent && d_end + 1 < line.size() && line[d_end] == '.' &&
        line[d_end + 1] == ' ') {
        std::string marker(line.substr(indent, d_end - indent));
        marker.append(". ");
        return render_bullet(line.substr(d_end + 2), marker, true);
    }

    return emit_wrapped(
        render_inline(trim_right(line)),
        "",
        std::string("  ") + std::string(theme_.prose));
}

}  // namespace agy::render
