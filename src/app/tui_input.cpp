#include "tui_input.hpp"

#include <cctype>

#include "utf8_width.hpp"

namespace agy::app {

namespace {

bool is_csi_final(char c) {
    const auto uc = static_cast<unsigned char>(c);
    return uc >= 0x40U && uc <= 0x7EU;
}

int parse_int(std::string_view text, int fallback = -1) {
    if (text.empty()) {
        return fallback;
    }
    int value = 0;
    for (const char c : text) {
        if (std::isdigit(static_cast<unsigned char>(c)) == 0) {
            return fallback;
        }
        value = value * 10 + (c - '0');
    }
    return value;
}

std::vector<std::string> split_semicolon(std::string_view params) {
    std::vector<std::string> out;
    std::size_t pos = 0;
    while (pos <= params.size()) {
        const std::size_t semi = params.find(';', pos);
        const std::size_t end = (semi == std::string_view::npos) ? params.size() : semi;
        out.emplace_back(params.substr(pos, end - pos));
        if (semi == std::string_view::npos) {
            break;
        }
        pos = semi + 1;
    }
    return out;
}

std::size_t utf8_sequence_length(unsigned char lead) {
    if (lead < 0x80U) return 1;
    if ((lead & 0xE0U) == 0xC0U) return 2;
    if ((lead & 0xF0U) == 0xE0U) return 3;
    if ((lead & 0xF8U) == 0xF0U) return 4;
    return 1;
}

}  // namespace

std::vector<KeyEvent> InputDecoder::feed(std::string_view bytes) {
    buffer_.append(bytes);
    if (buffer_.size() > kMaxBuffer) {
        buffer_.erase(0, buffer_.size() - kMaxBuffer);
    }
    std::vector<KeyEvent> out;
    while (!buffer_.empty()) {
        KeyEvent ev;
        if (!parse_one(ev)) {
            break;
        }
        if (ev.kind != KeyKind::unknown) {
            out.push_back(std::move(ev));
        }
    }
    return out;
}

bool InputDecoder::parse_one(KeyEvent& out) {
    if (in_paste_) {
        const std::size_t end = buffer_.find("\x1b[201~");
        if (end == std::string::npos) {
            return false;
        }
        paste_.append(buffer_.data(), end);
        buffer_.erase(0, end + 6);
        in_paste_ = false;
        out.kind = KeyKind::paste;
        out.text = std::move(paste_);
        paste_.clear();
        return true;
    }

    if (buffer_.size() >= 6 && buffer_.compare(0, 6, "\x1b[200~") == 0) {
        buffer_.erase(0, 6);
        in_paste_ = true;
        paste_.clear();
        return true;
    }

    const unsigned char lead = static_cast<unsigned char>(buffer_[0]);
    if (lead == 0x1BU) {
        if (buffer_.size() == 1) {
            buffer_.erase(0, 1);
            out.kind = KeyKind::escape;
            return true;
        }
        if (buffer_[1] == '[') {
            std::size_t end = 2;
            while (end < buffer_.size() && !is_csi_final(buffer_[end])) {
                ++end;
            }
            if (end >= buffer_.size()) {
                return false;
            }
            const std::string params = buffer_.substr(2, end - 2);
            const char final = buffer_[end];
            buffer_.erase(0, end + 1);

            if (final == 'Z') {
                out.kind = KeyKind::shift_tab;
                return true;
            }
            if (final == 'A' || final == 'B' || final == 'C' || final == 'D' ||
                final == 'H' || final == 'F') {
                bool alt = false;
                if (!params.empty() && params.front() != '<') {
                    const auto parts = split_semicolon(params);
                    if (parts.size() >= 2) {
                        const int mod = parse_int(parts[1], 1);
                        alt = (mod == 3 || mod == 4 || mod == 5 || mod == 6);
                    }
                }
                switch (final) {
                    case 'A': out.kind = alt ? KeyKind::alt_up : KeyKind::up; break;
                    case 'B': out.kind = alt ? KeyKind::alt_down : KeyKind::down; break;
                    case 'C': out.kind = KeyKind::right; break;
                    case 'D': out.kind = KeyKind::left; break;
                    case 'H': out.kind = KeyKind::home; break;
                    case 'F': out.kind = KeyKind::end; break;
                    default: break;
                }
                return true;
            }
            if (final == '~') {
                const int code = parse_int(split_semicolon(params).front(), -1);
                switch (code) {
                    case 1:
                    case 7: out.kind = KeyKind::home; break;
                    case 4:
                    case 8: out.kind = KeyKind::end; break;
                    case 2: out.kind = KeyKind::unknown; break;
                    case 3: out.kind = KeyKind::delete_; break;
                    case 5: out.kind = KeyKind::page_up; break;
                    case 6: out.kind = KeyKind::page_down; break;
                    default: out.kind = KeyKind::unknown; break;
                }
                return true;
            }
            if (final == 'M' || final == 'm') {
                if (!params.empty() && params.front() == '<') {
                    const auto parts = split_semicolon(params.substr(1));
                    if (parts.size() >= 3) {
                        const int button = parse_int(parts[0], -1);
                        const int mx = parse_int(parts[1], 1);
                        const int my = parse_int(parts[2], 1);
                        if (button == 64) {
                            out.kind = KeyKind::mouse_wheel_up;
                        } else if (button == 65) {
                            out.kind = KeyKind::mouse_wheel_down;
                        } else if ((button & 0x03) == 0) {
                            out.kind = KeyKind::mouse_click;
                            out.mouse_release = (final == 'm');
                            out.mouse_x = (mx > 0 ? mx - 1 : 0);
                            out.mouse_y = (my > 0 ? my - 1 : 0);
                        }
                    }
                }
                return true;
            }
            out.kind = KeyKind::unknown;
            return true;
        }
        if (buffer_[1] == 'O') {
            if (buffer_.size() < 3) {
                return false;
            }
            const char c = buffer_[2];
            buffer_.erase(0, 3);
            switch (c) {
                case 'A': out.kind = KeyKind::up; break;
                case 'B': out.kind = KeyKind::down; break;
                case 'C': out.kind = KeyKind::right; break;
                case 'D': out.kind = KeyKind::left; break;
                case 'H': out.kind = KeyKind::home; break;
                case 'F': out.kind = KeyKind::end; break;
                default: out.kind = KeyKind::unknown; break;
            }
            return true;
        }
        // Alt+<key> (including Alt+Enter).
        const unsigned char next = static_cast<unsigned char>(buffer_[1]);
        buffer_.erase(0, 2);
        if (next == '\r' || next == '\n') {
            out.kind = KeyKind::alt_enter;
        } else if (next == 'g' || next == 'G') {
            out.kind = KeyKind::alt_g;
        } else {
            out.kind = KeyKind::unknown;
        }
        return true;
    }

    if (lead == 0x03U) {
        buffer_.erase(0, 1);
        out.kind = KeyKind::ctrl_c;
        return true;
    }
    if (lead == 0x04U) {
        buffer_.erase(0, 1);
        out.kind = KeyKind::ctrl_d;
        return true;
    }
    if (lead == 0x0FU) {
        buffer_.erase(0, 1);
        out.kind = KeyKind::ctrl_o;
        return true;
    }
    if (lead == 0x10U) {
        buffer_.erase(0, 1);
        out.kind = KeyKind::ctrl_p;
        return true;
    }
    if (lead == 0x02U) {
        buffer_.erase(0, 1);
        out.kind = KeyKind::ctrl_b;
        return true;
    }
    if (lead == 0x0CU) {
        buffer_.erase(0, 1);
        out.kind = KeyKind::ctrl_l;
        return true;
    }
    if (lead == '\t') {
        buffer_.erase(0, 1);
        out.kind = KeyKind::tab;
        return true;
    }
    if (lead == '\r' || lead == '\n') {
        buffer_.erase(0, 1);
        out.kind = KeyKind::enter;
        return true;
    }
    if (lead == 0x7FU || lead == 0x08U) {
        buffer_.erase(0, 1);
        out.kind = KeyKind::backspace;
        return true;
    }
    if (lead < 0x20U) {
        buffer_.erase(0, 1);
        out.kind = KeyKind::unknown;
        return true;
    }

    const std::size_t need = utf8_sequence_length(lead);
    if (buffer_.size() < need) {
        return false;
    }
    std::size_t probe = 0;
    (void)core::decode_utf8(buffer_, probe);
    if (probe == 0) {
        buffer_.erase(0, 1);
        out.kind = KeyKind::unknown;
        return true;
    }
    out.kind = KeyKind::text;
    out.text = buffer_.substr(0, probe);
    buffer_.erase(0, probe);
    return true;
}

}  // namespace agy::app
