#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace agy::app {

enum class KeyKind : std::uint8_t {
    text,
    enter,
    alt_enter,
    backspace,
    delete_,
    left,
    right,
    up,
    down,
    home,
    end,
    page_up,
    page_down,
    tab,
    shift_tab,
    escape,
    ctrl_c,
    ctrl_d,
    ctrl_o,
    ctrl_p,
    ctrl_b,
    ctrl_l,
    alt_up,
    alt_down,
    alt_g,
    mouse_wheel_up,
    mouse_wheel_down,
    mouse_click,
    paste,
    unknown
};

struct KeyEvent {
    KeyKind kind{KeyKind::unknown};
    std::string text;  ///< UTF-8 payload for text/paste events.
    int mouse_x{0};    ///< 0-based cell coordinates for mouse events.
    int mouse_y{0};
    bool mouse_release{false};
};

/// Incremental decoder for raw terminal bytes: CSI/SS3 keys, SGR mouse,
/// bracketed paste, control keys, and UTF-8 text. Partial sequences are
/// retained until more bytes arrive.
class InputDecoder {
public:
    static constexpr std::size_t kMaxBuffer = 4U * 1024U * 1024U;

    std::vector<KeyEvent> feed(std::string_view bytes);

private:
    bool parse_one(KeyEvent& out);

    std::string buffer_;
    std::string paste_;
    bool in_paste_{false};
};

}  // namespace agy::app
