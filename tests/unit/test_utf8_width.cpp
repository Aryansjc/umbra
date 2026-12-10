#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include "ansi_region.hpp"
#include "config.hpp"
#include "renderer.hpp"
#include "session_store.hpp"
#include "utf8_width.hpp"

using namespace agy::core;
using namespace agy::render;

TEST_CASE("utf8_display_width ignores 24-bit ANSI SGR and handles CJK, emoji, combining marks, tabs", "[utf8_width]") {
    REQUIRE(utf8_display_width("") == 0);
    REQUIRE(utf8_display_width("hello") == 5);

    // 24-bit ANSI SGR sequences must contribute 0 width
    const std::string colored = "\x1b[38;2;203;166;247mHello\x1b[0m \x1b[1mWorld\x1b[0m";
    REQUIRE(utf8_display_width(colored) == 11);

    // Wide CJK characters (2 columns each) and emoji (2 columns)
    REQUIRE(utf8_display_width("日本語") == 6);
    REQUIRE(utf8_display_width("🚀") == 2);
    REQUIRE(utf8_display_width("─❯✓") == 3);

    // Combining acute accent contributes 0 width: 'e' + U+0301 = 1 column
    REQUIRE(utf8_display_width("e\xCC\x81") == 1);

    // Tabs expand to 8-column stops
    REQUIRE(utf8_display_width("\t") == 8);
    REQUIRE(utf8_display_width("ab\tc") == 9);
}

TEST_CASE("utf8_display_width ignores OSC 8 hyperlinks with BEL and ST terminators", "[utf8_width]") {
    const std::string bel_link =
        "\x1b]8;;https://example.com/docs\x07label\x1b]8;;\x07";
    REQUIRE(utf8_display_width(bel_link) == 5);

    const std::string st_link =
        "\x1b]8;;file:///tmp/private.txt\x1b\\label\x1b]8;;\x1b\\";
    REQUIRE(utf8_display_width(st_link) == 5);

    // Wrapping counts only the visible label, not the escape payload.
    REQUIRE(wrapped_row_count(std::string(79, 'a') + bel_link, 80) == 2);
}

TEST_CASE("wrapped_row_count computes exact physical rows at 40, 80, 120, 160 cols", "[utf8_width]") {
    const std::string s40(40, 'x');
    const std::string s41(41, 'x');
    const std::string s80(80, 'y');
    const std::string s81(81, 'y');
    const std::string s161(161, 'z');

    REQUIRE(wrapped_row_count(s40, 40) == 1);
    REQUIRE(wrapped_row_count(s41, 40) == 2);
    REQUIRE(wrapped_row_count(s80, 80) == 1);
    REQUIRE(wrapped_row_count(s81, 80) == 2);
    REQUIRE(wrapped_row_count(s161, 120) == 2);
    REQUIRE(wrapped_row_count(s161, 160) == 2);

    // Multi-line + ANSI SGR
    const std::string multi = "\x1b[38;2;10;20;30m" + std::string(80, 'a') + "\x1b[0m\n" + std::string(85, 'b');
    REQUIRE(wrapped_row_count(multi, 80) == 3);

    // Wide CJK boundary: 79 cols + 2-col char + 79 cols = 160 total width,
    // must take 3 physical rows because '日' wraps early off row 1!
    const std::string cjk_wrap_3 = std::string(79, 'a') + "\xE6\x97\xA5" + std::string(79, 'b');
    REQUIRE(wrapped_row_count(cjk_wrap_3, 80) == 3);
}

TEST_CASE("sanitize_terminal_text and Renderer strip alt-screen and ANSI from untrusted payloads", "[utf8_width][renderer]") {
    const std::string dirty = "ok\x1b[?1049h\x1b[31mred\x1b[0m\x1b]0;pwn\x07\x07\tline\n";
    REQUIRE(sanitize_terminal_text(dirty) == "okred\tline\n");

    StringOutputSink sink;
    SessionStore store;
    agy::config::Config cfg;
    cfg.theme = "catppuccin-mocha";
    Renderer renderer(sink, store, cfg, 80, true);
    renderer.begin_turn("test \x1b[?1049h prompt");
    renderer.handle_event(TextDelta{"hello \x1b[?47h\x1b[2Jworld\n", std::nullopt});
    ToolDone td;
    td.tool_call_id = "t1";
    td.status = "completed";
    td.title = "Bash";
    td.output_text = "evil \x1b[?1049h output";
    td.has_output = true;
    renderer.handle_event(td);
    renderer.handle_event(TurnComplete{"end_turn", 100, std::nullopt, "m", "", std::nullopt});

    REQUIRE(sink.str().find("\x1b[?1049h") == std::string::npos);
    REQUIRE(sink.str().find("\x1b[?47h") == std::string::npos);
    REQUIRE(sink.str().find("\x1b[2J") == std::string::npos);
}

TEST_CASE("wrap_to_columns keeps every line display width <= term_cols", "[utf8_width]") {
    const std::string text = "alpha beta gamma delta \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E " + std::string(95, 'W');
    for (const std::size_t cols : {40U, 80U, 120U, 160U}) {
        const auto lines = wrap_to_columns(text, cols, "  ");
        REQUIRE(!lines.empty());
        for (const auto& ln : lines) {
            REQUIRE(utf8_display_width(ln) <= cols);
        }
    }
}

TEST_CASE("AnsiRegion tracks active_rows and suppresses ANSI when disabled", "[ansi_region]") {
    StringOutputSink sink;
    AnsiRegion region(sink, 80, true);

    region.update_transient("line one");
    REQUIRE(region.active_rows() == 1);

    region.update_transient(std::string(85, 'a'));
    REQUIRE(region.active_rows() == 2);
    REQUIRE(sink.str().find("\r\x1b[J") != std::string::npos);

    region.commit_block("final line\n");
    REQUIRE(region.active_rows() == 0);
    REQUIRE(sink.str().find("\r\x1b[1A\x1b[J") != std::string::npos);
    REQUIRE(sink.str().find("final line\n") != std::string::npos);

    StringOutputSink plain_sink;
    AnsiRegion plain_region(plain_sink, 80, false);
    plain_region.update_transient("spinner 1.0s");
    REQUIRE(plain_sink.str().empty());
    plain_region.commit_block("plain committed\n");
    REQUIRE(plain_sink.str() == "plain committed\n");
    REQUIRE(plain_sink.str().find('\x1b') == std::string::npos);
}
