#include "utf8_width.hpp"

#include <algorithm>

namespace agy::core {

namespace {

bool is_wide_codepoint(char32_t cp) noexcept {
    if (cp < 0x1100U) {
        return false;
    }
    return (cp >= 0x1100U && cp <= 0x115FU) ||
           cp == 0x231AU || cp == 0x231BU ||
           cp == 0x2329U || cp == 0x232AU ||
           (cp >= 0x23E9U && cp <= 0x23ECU) ||
           cp == 0x23F0U || cp == 0x23F3U ||
           cp == 0x25FDU || cp == 0x25FEU ||
           cp == 0x2614U || cp == 0x2615U ||
           (cp >= 0x2648U && cp <= 0x2653U) ||
           cp == 0x267FU || cp == 0x2693U || cp == 0x26A1U ||
           cp == 0x26AAU || cp == 0x26ABU ||
           cp == 0x26BDU || cp == 0x26BEU ||
           cp == 0x26C4U || cp == 0x26C5U ||
           cp == 0x26CEU || cp == 0x26D4U || cp == 0x26EAU ||
           cp == 0x26F2U || cp == 0x26F3U || cp == 0x26F5U ||
           cp == 0x26FAU || cp == 0x26FDU ||
           cp == 0x2705U || cp == 0x270AU || cp == 0x270BU ||
           cp == 0x2728U || cp == 0x274CU || cp == 0x274EU ||
           (cp >= 0x2753U && cp <= 0x2755U) || cp == 0x2757U ||
           (cp >= 0x2795U && cp <= 0x2797U) ||
           cp == 0x27B0U || cp == 0x27BFU ||
           cp == 0x2B1BU || cp == 0x2B1CU ||
           cp == 0x2B50U || cp == 0x2B55U ||
           (cp >= 0x2E80U && cp <= 0x303EU) ||
           (cp >= 0x3040U && cp <= 0x32FFU) ||
           (cp >= 0x3300U && cp <= 0x4DBFU) ||
           (cp >= 0x4E00U && cp <= 0x9FFFU) ||
           (cp >= 0xA960U && cp <= 0xA97FU) ||
           (cp >= 0xAC00U && cp <= 0xD7A3U) ||
           (cp >= 0xF900U && cp <= 0xFAFFU) ||
           (cp >= 0xFE10U && cp <= 0xFE19U) ||
           (cp >= 0xFE30U && cp <= 0xFE6FU) ||
           (cp >= 0xFF01U && cp <= 0xFF60U) ||
           (cp >= 0xFFE0U && cp <= 0xFFE6U) ||
           cp == 0x1F004U || cp == 0x1F0CFU || cp == 0x1F18EU ||
           (cp >= 0x1F191U && cp <= 0x1F19AU) ||
           (cp >= 0x1F200U && cp <= 0x1F2FFU) ||
           (cp >= 0x1F300U && cp <= 0x1F64FU) ||
           (cp >= 0x1F680U && cp <= 0x1F6FFU) ||
           (cp >= 0x1F900U && cp <= 0x1FAFFU) ||
           (cp >= 0x20000U && cp <= 0x3FFFDU);
}

bool is_combining_or_zero_width(char32_t cp) noexcept {
    if (cp == 0 || cp < 0x20U || (cp >= 0x7FU && cp <= 0x9FU)) {
        return true;
    }
    return (cp >= 0x0300U && cp <= 0x036FU) ||
           (cp >= 0x0483U && cp <= 0x0489U) ||
           (cp >= 0x0591U && cp <= 0x05BDU) ||
           cp == 0x05BFU || cp == 0x05C1U || cp == 0x05C2U ||
           cp == 0x05C4U || cp == 0x05C5U || cp == 0x05C7U ||
           (cp >= 0x0610U && cp <= 0x061AU) ||
           (cp >= 0x064BU && cp <= 0x065FU) ||
           cp == 0x0670U ||
           (cp >= 0x06D6U && cp <= 0x06DCU) ||
           (cp >= 0x06DFU && cp <= 0x06E4U) ||
           cp == 0x06E7U || cp == 0x06E8U ||
           (cp >= 0x06EAU && cp <= 0x06EDU) ||
           (cp >= 0x1160U && cp <= 0x11FFU) ||
           (cp >= 0x1AB0U && cp <= 0x1AFFU) ||
           (cp >= 0x1DC0U && cp <= 0x1DFFU) ||
           (cp >= 0x200BU && cp <= 0x200FU) ||
           (cp >= 0x202AU && cp <= 0x202EU) ||
           (cp >= 0x2060U && cp <= 0x206FU) ||
           (cp >= 0x20D0U && cp <= 0x20FFU) ||
           (cp >= 0xD7B0U && cp <= 0xD7FFU) ||
           (cp >= 0xFE00U && cp <= 0xFE0FU) ||
           (cp >= 0xFE20U && cp <= 0xFE2FU) ||
           cp == 0xFEFFU ||
           (cp >= 0xE0100U && cp <= 0xE01EFU);
}

}  // namespace

int codepoint_display_width(char32_t cp) noexcept {
    if (is_combining_or_zero_width(cp)) {
        return 0;
    }
    if (is_wide_codepoint(cp)) {
        return 2;
    }
    return 1;
}

char32_t decode_utf8(std::string_view s, std::size_t& pos) noexcept {
    if (pos >= s.size()) {
        return 0xFFFD;
    }
    const auto b0 = static_cast<unsigned char>(s[pos]);
    if (b0 < 0x80U) {
        ++pos;
        return static_cast<char32_t>(b0);
    }
    if ((b0 & 0xE0U) == 0xC0U) {
        if (pos + 1 < s.size()) {
            const auto b1 = static_cast<unsigned char>(s[pos + 1]);
            if ((b1 & 0xC0U) == 0x80U) {
                const char32_t cp =
                    ((static_cast<char32_t>(b0) & 0x1FU) << 6U) |
                    (static_cast<char32_t>(b1) & 0x3FU);
                if (cp >= 0x80U) {
                    pos += 2;
                    return cp;
                }
            }
        }
        ++pos;
        return 0xFFFD;
    }
    if ((b0 & 0xF0U) == 0xE0U) {
        if (pos + 2 < s.size()) {
            const auto b1 = static_cast<unsigned char>(s[pos + 1]);
            const auto b2 = static_cast<unsigned char>(s[pos + 2]);
            if ((b1 & 0xC0U) == 0x80U && (b2 & 0xC0U) == 0x80U) {
                const char32_t cp =
                    ((static_cast<char32_t>(b0) & 0x0FU) << 12U) |
                    ((static_cast<char32_t>(b1) & 0x3FU) << 6U) |
                    (static_cast<char32_t>(b2) & 0x3FU);
                if (cp >= 0x800U && (cp < 0xD800U || cp > 0xDFFFU)) {
                    pos += 3;
                    return cp;
                }
            }
        }
        ++pos;
        return 0xFFFD;
    }
    if ((b0 & 0xF8U) == 0xF0U) {
        if (pos + 3 < s.size()) {
            const auto b1 = static_cast<unsigned char>(s[pos + 1]);
            const auto b2 = static_cast<unsigned char>(s[pos + 2]);
            const auto b3 = static_cast<unsigned char>(s[pos + 3]);
            if ((b1 & 0xC0U) == 0x80U && (b2 & 0xC0U) == 0x80U && (b3 & 0xC0U) == 0x80U) {
                const char32_t cp =
                    ((static_cast<char32_t>(b0) & 0x07U) << 18U) |
                    ((static_cast<char32_t>(b1) & 0x3FU) << 12U) |
                    ((static_cast<char32_t>(b2) & 0x3FU) << 6U) |
                    (static_cast<char32_t>(b3) & 0x3FU);
                if (cp >= 0x10000U && cp <= 0x10FFFFU) {
                    pos += 4;
                    return cp;
                }
            }
        }
        ++pos;
        return 0xFFFD;
    }
    ++pos;
    return 0xFFFD;
}

std::size_t ansi_escape_length(std::string_view s, std::size_t pos) noexcept {
    if (pos >= s.size() || s[pos] != '\x1b') {
        return 0;
    }
    if (pos + 1 >= s.size()) {
        return 1;
    }
    const auto next = static_cast<unsigned char>(s[pos + 1]);
    if (next == '[') {
        std::size_t i = pos + 2;
        while (i < s.size()) {
            const auto c = static_cast<unsigned char>(s[i]);
            ++i;
            if (c >= 0x40U && c <= 0x7EU) {
                return i - pos;
            }
        }
        return s.size() - pos;
    }
    if (next == ']') {
        std::size_t i = pos + 2;
        while (i < s.size()) {
            if (s[i] == '\x07') {
                return (i + 1) - pos;
            }
            if (s[i] == '\x1b' && i + 1 < s.size() && s[i + 1] == '\\') {
                return (i + 2) - pos;
            }
            ++i;
        }
        return s.size() - pos;
    }
    return 2;
}

std::string strip_ansi(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        const std::size_t esc = ansi_escape_length(s, i);
        if (esc > 0) {
            i += esc;
            continue;
        }
        out.push_back(s[i]);
        ++i;
    }
    return out;
}

std::string sanitize_terminal_text(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    std::size_t pos = 0;
    while (pos < s.size()) {
        const std::size_t esc = ansi_escape_length(s, pos);
        if (esc > 0) {
            pos += esc;
            continue;
        }
        const auto byte = static_cast<unsigned char>(s[pos]);
        if (byte == '\t' || byte == '\n') {
            out.push_back(s[pos]);
            ++pos;
            continue;
        }
        if (byte < 0x20U || byte == 0x7FU) {
            ++pos;
            continue;
        }
        const std::size_t cp_start = pos;
        const char32_t cp = decode_utf8(s, pos);
        if (cp >= 0x80U && cp <= 0x9FU) {
            continue;
        }
        out.append(s.substr(cp_start, pos - cp_start));
    }
    return out;
}

std::size_t utf8_display_width(std::string_view s, std::size_t tab_width) noexcept {
    std::size_t col = 0;
    std::size_t pos = 0;
    while (pos < s.size()) {
        const std::size_t esc = ansi_escape_length(s, pos);
        if (esc > 0) {
            pos += esc;
            continue;
        }
        if (s[pos] == '\t') {
            const std::size_t step = (tab_width > 0) ? (tab_width - (col % tab_width)) : 0;
            col += step;
            ++pos;
            continue;
        }
        if (s[pos] == '\n' || s[pos] == '\r') {
            ++pos;
            continue;
        }
        const char32_t cp = decode_utf8(s, pos);
        col += static_cast<std::size_t>(codepoint_display_width(cp));
    }
    return col;
}

std::size_t wrapped_row_count(
    std::string_view s,
    std::size_t term_cols,
    std::size_t tab_width) noexcept {
    if (s.empty()) {
        return 0;
    }
    const std::size_t cols = std::max<std::size_t>(1, term_cols);
    std::size_t rows = 1;
    std::size_t col = 0;
    bool pending_wrap = false;
    std::size_t pos = 0;

    while (pos < s.size()) {
        const std::size_t esc = ansi_escape_length(s, pos);
        if (esc > 0) {
            pos += esc;
            continue;
        }
        if (s[pos] == '\n') {
            ++rows;
            col = 0;
            pending_wrap = false;
            ++pos;
            continue;
        }
        if (s[pos] == '\r') {
            col = 0;
            pending_wrap = false;
            ++pos;
            continue;
        }
        std::size_t w = 0;
        if (s[pos] == '\t') {
            w = (tab_width > 0) ? (tab_width - (col % tab_width)) : 0;
            ++pos;
        } else {
            const char32_t cp = decode_utf8(s, pos);
            w = static_cast<std::size_t>(codepoint_display_width(cp));
        }
        if (w == 0) {
            continue;
        }
        if (pending_wrap || col + w > cols) {
            ++rows;
            col = 0;
            pending_wrap = false;
        }
        col += w;
        if (col >= cols) {
            pending_wrap = true;
        }
    }
    return rows;
}

std::vector<std::string> wrap_to_columns(
    std::string_view s,
    std::size_t term_cols,
    std::string_view cont_prefix,
    std::string_view first_prefix) {
    const std::size_t cols = std::max<std::size_t>(1, term_cols);
    const std::size_t first_pw = utf8_display_width(first_prefix);
    const std::size_t cont_pw = utf8_display_width(cont_prefix);
    std::vector<std::string> result;

    std::size_t para_start = 0;
    while (true) {
        const std::size_t nl = s.find('\n', para_start);
        const std::string_view para =
            (nl == std::string_view::npos) ? s.substr(para_start) : s.substr(para_start, nl - para_start);

        std::string current(result.empty() ? first_prefix : cont_prefix);
        std::size_t cur_w = result.empty() ? first_pw : cont_pw;
        std::size_t last_break_pos = std::string::npos;
        std::size_t width_at_break = 0;
        std::size_t line_prefix_w = cur_w;

        auto flush_new_line = [&]() {
            result.push_back(std::move(current));
            current.assign(cont_prefix);
            cur_w = cont_pw;
            line_prefix_w = cont_pw;
            last_break_pos = std::string::npos;
            width_at_break = 0;
        };

        std::size_t pos = 0;
        while (pos < para.size()) {
            const std::size_t esc = ansi_escape_length(para, pos);
            if (esc > 0) {
                current.append(para.substr(pos, esc));
                pos += esc;
                continue;
            }
            const std::size_t cp_start = pos;
            if (para[pos] == '\t') {
                const std::size_t tab_w = 8 - (cur_w % 8);
                if (cur_w + tab_w > cols && cur_w > line_prefix_w) {
                    flush_new_line();
                } else {
                    current.push_back(' ');
                    ++cur_w;
                }
                ++pos;
                continue;
            }
            const char32_t cp = decode_utf8(para, pos);
            const std::string_view cp_bytes = para.substr(cp_start, pos - cp_start);
            const auto w = static_cast<std::size_t>(codepoint_display_width(cp));

            if (cp == ' ') {
                if (cur_w + 1 > cols) {
                    flush_new_line();
                    continue;
                }
                last_break_pos = current.size();
                width_at_break = cur_w;
                current.append(cp_bytes);
                cur_w += w;
                continue;
            }

            if (cur_w + w > cols) {
                if (last_break_pos != std::string::npos && width_at_break > line_prefix_w) {
                    std::string tail = current.substr(last_break_pos + 1);
                    current.resize(last_break_pos);
                    result.push_back(std::move(current));
                    current.assign(cont_prefix);
                    current.append(tail);
                    cur_w = utf8_display_width(current);
                    line_prefix_w = cont_pw;
                    last_break_pos = std::string::npos;
                    width_at_break = 0;
                    if (cur_w + w > cols) {
                        flush_new_line();
                    }
                } else if (cur_w > line_prefix_w) {
                    flush_new_line();
                }
            }

            current.append(cp_bytes);
            cur_w += w;
        }
        result.push_back(std::move(current));

        if (nl == std::string_view::npos) {
            break;
        }
        para_start = nl + 1;
        if (para_start == s.size()) {
            break;
        }
    }
    return result;
}

std::string truncate_to_columns(std::string_view s, std::size_t max_cols) {
    std::string out;
    out.reserve(s.size());
    std::size_t col = 0;
    std::size_t pos = 0;
    bool saw_ansi = false;
    bool osc8_open = false;
    while (pos < s.size()) {
        const std::size_t esc = ansi_escape_length(s, pos);
        if (esc > 0) {
            const std::string_view seq = s.substr(pos, esc);
            if (seq.rfind("\x1b]8;", 0) == 0) {
                std::size_t payload_end = seq.size();
                if (!seq.empty() && seq.back() == '\x07') {
                    payload_end -= 1;
                } else if (seq.size() >= 2 && seq[seq.size() - 2] == '\x1b' &&
                           seq.back() == '\\') {
                    payload_end -= 2;
                }
                const std::size_t semi = seq.rfind(';', payload_end);
                osc8_open = semi != std::string_view::npos &&
                            semi + 1 < payload_end;
            }
            out.append(seq);
            saw_ansi = true;
            pos += esc;
            continue;
        }
        const std::size_t cp_start = pos;
        const char32_t cp = decode_utf8(s, pos);
        const auto w = static_cast<std::size_t>(codepoint_display_width(cp));
        if (col + w > max_cols) {
            break;
        }
        out.append(s.substr(cp_start, pos - cp_start));
        col += w;
    }
    if (saw_ansi) {
        out.append("\x1b[0m");
    }
    if (osc8_open) {
        out.append("\x1b]8;;\x1b\\");
    }
    return out;
}

}  // namespace agy::core
