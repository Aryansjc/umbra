#pragma once

#include <string>
#include <string_view>

namespace agy::core {

/// Maximum display width of a sanitized terminal title payload.
inline constexpr std::size_t kMaxOscTitleBytes = 240;

/// Strip ANSI/OSC escape sequences and every C0/C1 control byte from a title
/// payload. Newlines and tabs become single spaces; runs of whitespace are
/// collapsed. The result never contains ESC or BEL, so it is safe to embed in
/// an OSC 0 (`\x1b]0;...\x07`) or OSC 2 sequence.
std::string sanitize_osc_title(std::string_view title);

/// Build a sanitized OSC 0 window-title sequence: `\x1b]0;agy-lite · <title>\x07`.
/// An empty or fully-sanitized-away title yields the bare `agy-lite` identity.
std::string make_osc_title(std::string_view title);

/// Build an OSC 2 window-title sequence with the same sanitization guarantees.
std::string make_osc2_title(std::string_view title);

/// Reset the terminal window title to the application name on exit.
std::string make_osc_title_reset();

}  // namespace agy::core
