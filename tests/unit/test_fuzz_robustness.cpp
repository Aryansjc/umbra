#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>

#include "acp_backend.hpp"
#include "ansi_region.hpp"
#include "command_palette.hpp"
#include "config.hpp"
#include "markdown_stream.hpp"
#include "screen_buffer.hpp"
#include "syntax_highlight.hpp"
#include "theme.hpp"
#include "utf8_width.hpp"

using namespace agy;
using namespace agy::core;
using namespace agy::render;

namespace {

/// Deterministic xorshift64* generator: no platform-dependent distribution.
class Rng {
public:
    explicit Rng(std::uint64_t seed) : state_(seed == 0 ? 0x9E3779B97F4A7C15ULL : seed) {}

    std::uint64_t next() {
        state_ ^= state_ >> 12U;
        state_ ^= state_ << 25U;
        state_ ^= state_ >> 27U;
        return state_ * 0x2545F4914F6CDD1DULL;
    }

    std::size_t below(std::size_t limit) {
        return limit == 0 ? 0 : static_cast<std::size_t>(next() % limit);
    }

    unsigned char byte() { return static_cast<unsigned char>(next() & 0xFFU); }

private:
    std::uint64_t state_;
};

std::string random_bytes(Rng& rng, std::size_t len) {
    std::string out;
    out.reserve(len);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(static_cast<char>(rng.byte()));
    }
    return out;
}

std::string random_printable(Rng& rng, std::size_t len) {
    std::string out;
    out.reserve(len);
    for (std::size_t i = 0; i < len; ++i) {
        const unsigned char c = static_cast<unsigned char>(32 + rng.below(95));
        out.push_back(static_cast<char>(c));
    }
    return out;
}

std::string hostile_corpus(Rng& rng) {
    static const std::string_view fragments[] = {
        "\x1b[31mred\x1b[0m",
        "\x1b]52;c;SGVsbG8=\x07",
        "\x1b]8;;file:///etc/passwd\x1b\\link\x1b]8;;\x1b\\",
        "\x1b[?1049h\x1b[?1049l",
        "\x00\x01\x02\x03\x7f\x80\x9f",
        "\xF0\x9F\x98\x80",
        "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E",
        "\xC0\xAFoverlong",
        "\xED\xA0\x80surrogate",
        "\xE2\x82",
        "\n\n\n\t\t",
        "```cpp\nint main() { return 0; }\n```",
        "[label](file:///tmp/secret)",
        "{\"jsonrpc\":\"2.0\",\"method\":\"session/update\"}",
        "[section]\nkey = \"value\"\nbroken =",
        "**bold** `code` - bullet",
    };
    std::string blob;
    const std::size_t parts = 1 + rng.below(8);
    for (std::size_t i = 0; i < parts; ++i) {
        if ((rng.next() & 1U) == 0U) {
            blob.append(fragments[rng.below(std::size(fragments))]);
        } else {
            blob.append(random_printable(rng, 1 + rng.below(48)));
        }
    }
    return blob;
}

void check_screen_invariants(ScreenBuffer& screen) {
    REQUIRE(screen.cols() > 0);
    REQUIRE(screen.rows() > 0);
    for (std::size_t y = 0; y < screen.rows(); ++y) {
        for (std::size_t x = 0; x < screen.cols(); ++x) {
            const Cell& cell = screen.cell(x, y);
            REQUIRE(cell.len <= 7);
            REQUIRE(cell.width <= 2);
            if (cell.width == 2) {
                REQUIRE(x + 1 < screen.cols());
                REQUIRE(screen.cell(x + 1, y).width == 0);
            }
        }
    }
}

}  // namespace

TEST_CASE("1,200 randomized hostile inputs never crash parsers or renderers",
          "[fuzz][robustness]") {
    Rng rng(0xC0FFEE123456789ULL);
    const config::Theme plain = config::make_theme(config::ThemeId::none);
    transport::AcpNormalizer normalizer;

    for (std::size_t iteration = 0; iteration < 1200; ++iteration) {
        const std::string blob =
            (iteration % 3 == 0) ? hostile_corpus(rng)
                                 : random_bytes(rng, rng.below(320));

        REQUIRE_NOTHROW((void)sanitize_terminal_text(blob));
        REQUIRE_NOTHROW((void)utf8_display_width(blob));
        REQUIRE_NOTHROW((void)truncate_to_columns(blob, 1 + rng.below(40)));
        const std::string cleaned = sanitize_terminal_text(blob);
        REQUIRE(cleaned.find('\x1b') == std::string::npos);

        ScreenBuffer screen(40, 12);
        (void)screen.put_text(rng.below(40), rng.below(12), blob, Style{});
        check_screen_invariants(screen);
        StringOutputSink sink;
        REQUIRE_NOTHROW((void)screen.present(sink));
        REQUIRE(sink.str().find("\x1b]52") == std::string::npos);
        REQUIRE(sink.str().find("\x1b[?1049") == std::string::npos);

        MarkdownStream markdown(plain, 80);
        std::size_t pos = 0;
        while (pos < cleaned.size()) {
            const std::size_t chunk = 1 + rng.below(7);
            const std::string slice = cleaned.substr(pos, chunk);
            const std::string rendered = markdown.feed(slice);
            REQUIRE(rendered.find('\x1b') == std::string::npos);
            REQUIRE(rendered.find('\x00') == std::string::npos);
            pos += chunk;
        }
        const std::string tail = markdown.flush_turn();
        REQUIRE(tail.find('\x1b') == std::string::npos);

        REQUIRE_NOTHROW((void)normalizer.normalize_line(blob));
        REQUIRE_NOTHROW((void)config::load_config_from_string(blob));
        REQUIRE_NOTHROW((void)highlight_syntax_line(blob, "cpp"));

        CommandPalette palette;
        palette.add(PaletteEntry{"Toggle sidebar", "ctrl+b", "action:sidebar", "View"});
        palette.add(PaletteEntry{"Quit", "ctrl+c", "action:quit", "App"});
        REQUIRE_NOTHROW(palette.set_query(blob));
        const PaletteEntry* selected = palette.selected();
        if (selected != nullptr) {
            REQUIRE_FALSE(selected->label.empty());
        }
    }
}
