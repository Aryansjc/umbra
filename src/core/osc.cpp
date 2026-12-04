#include "osc.hpp"

#include <cstddef>

#include "utf8_width.hpp"

namespace agy::core {

namespace {

std::string sanitize_payload(std::string_view title) {
    std::string out;
    out.reserve(title.size() < kMaxOscTitleBytes ? title.size() : kMaxOscTitleBytes);
    std::size_t pos = 0;
    bool pending_space = false;
    while (pos < title.size()) {
        const std::size_t esc = ansi_escape_length(title, pos);
        if (esc > 0) {
            pos += esc;
            pending_space = !out.empty();
            continue;
        }
        const auto byte = static_cast<unsigned char>(title[pos]);
        if (byte == '\t' || byte == '\n' || byte == '\r' || byte == ' ') {
            pending_space = !out.empty();
            ++pos;
            continue;
        }
        if (byte < 0x20U || byte == 0x7FU) {
            ++pos;
            continue;
        }
        const std::size_t start = pos;
        const char32_t cp = decode_utf8(title, pos);
        if (pos == start) {
            ++pos;
            continue;
        }
        if (cp >= 0x80U && cp <= 0x9FU) {
            continue;
        }
        if (cp == 0x2028U || cp == 0x2029U) {
            pending_space = !out.empty();
            continue;
        }
        if (pending_space && !out.empty() && out.size() + (pos - start) <= kMaxOscTitleBytes) {
            out.push_back(' ');
        }
        pending_space = false;
        if (out.size() + (pos - start) > kMaxOscTitleBytes) {
            break;
        }
        out.append(title.substr(start, pos - start));
    }
    return out;
}

}  // namespace

std::string sanitize_osc_title(std::string_view title) {
    return sanitize_payload(title);
}

std::string make_osc_title(std::string_view title) {
    const std::string safe = sanitize_payload(title);
    std::string out = "\x1b]0;agy-lite";
    if (!safe.empty()) {
        out.append(" \xC2\xB7 ");
        out.append(safe);
    }
    out.push_back('\x07');
    return out;
}

std::string make_osc2_title(std::string_view title) {
    const std::string safe = sanitize_payload(title);
    std::string out = "\x1b]2;agy-lite";
    if (!safe.empty()) {
        out.append(" \xC2\xB7 ");
        out.append(safe);
    }
    out.push_back('\x07');
    return out;
}

std::string make_osc_title_reset() {
    return std::string("\x1b]0;agy-lite\x07");
}

}  // namespace agy::core
