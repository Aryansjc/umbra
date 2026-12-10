#include <catch2/catch_test_macros.hpp>

#include <string>

#include "ansi_region.hpp"
#include "screen_buffer.hpp"

using namespace agy::render;
using namespace agy::config;

namespace {

Style style_with_bg(Rgb bg) {
    Style s;
    s.bg = bg;
    return s;
}

}  // namespace

TEST_CASE("ScreenBuffer presents a full first frame and zero bytes for repeats", "[screen_buffer]") {
    ScreenBuffer screen(12, 3);
    StringOutputSink sink;
    screen.clear();
    screen.put_text(0, 0, "hello", Style{});
    const std::size_t first = screen.present(sink);
    REQUIRE(first > 0);
    REQUIRE(sink.str().find("\x1b[?2026h") != std::string::npos);
    REQUIRE(sink.str().find("\x1b[?2026l") != std::string::npos);
    REQUIRE(sink.str().find("hello") != std::string::npos);

    sink.clear();
    REQUIRE(screen.present(sink) == 0);
    REQUIRE(sink.str().empty());
}

TEST_CASE("ScreenBuffer minimal diff only addresses changed spans", "[screen_buffer]") {
    ScreenBuffer screen(20, 4);
    StringOutputSink sink;
    screen.put_text(0, 0, "static row", Style{});
    screen.put_text(0, 2, "stable text", Style{});
    (void)screen.present(sink);

    sink.clear();
    screen.put_text(2, 2, "X", Style{});
    const std::size_t bytes = screen.present(sink);
    REQUIRE(bytes > 0);
    REQUIRE(sink.str().find("\x1b[3;3H") != std::string::npos);
    REQUIRE(sink.str().find("static row") == std::string::npos);
    REQUIRE(sink.str().find("X") != std::string::npos);

    sink.clear();
    screen.invalidate();
    REQUIRE(screen.present(sink) > 0);
    REQUIRE(sink.str().find("static row") != std::string::npos);
    REQUIRE(sink.str().find("stXble text") != std::string::npos);
}

TEST_CASE("ScreenBuffer sanitizes escapes and lays out wide glyphs", "[screen_buffer]") {
    ScreenBuffer screen(10, 2);
    StringOutputSink sink;
    const std::size_t end = screen.put_text(
        0, 0, "\x1b[31mred\x1b[0m \xE6\x97\xA5\xE6\x9C\xAC", Style{});
    REQUIRE(end == 8);  // "red " (4) + two 2-column glyphs
    REQUIRE(std::string(screen.cell(0, 0).utf8, screen.cell(0, 0).len) == "r");
    REQUIRE(screen.cell(4, 0).width == 2);
    REQUIRE(screen.cell(5, 0).width == 0);
    REQUIRE(screen.cell(6, 0).width == 2);
    REQUIRE(screen.cell(7, 0).width == 0);
    (void)screen.present(sink);
    REQUIRE(sink.str().find("file:///") == std::string::npos);
    REQUIRE(sink.str().find("\xE6\x97\xA5") != std::string::npos);

    // Overwriting the lead cell must clear the orphan continuation cell.
    screen.put_text(4, 0, "x", Style{});
    REQUIRE(screen.cell(4, 0).width == 1);
    REQUIRE(screen.cell(5, 0).width == 1);
    REQUIRE(screen.cell(5, 0).blank());
}

TEST_CASE("ScreenBuffer wide glyph at the right margin degrades to a space", "[screen_buffer]") {
    ScreenBuffer screen(4, 1);
    const std::size_t end = screen.put_text(
        3, 0, "\xE6\x97\xA5", Style{});
    REQUIRE(end == 4);
    REQUIRE(screen.cell(3, 0).width == 1);
    REQUIRE(std::string(screen.cell(3, 0).utf8, screen.cell(3, 0).len) == " ");
}

TEST_CASE("ScreenBuffer fill, paint and cursor changes are diffed", "[screen_buffer]") {
    ScreenBuffer screen(8, 2);
    StringOutputSink sink;
    screen.fill_rect(1, 0, 3, 1, style_with_bg(Rgb{22, 22, 22}));
    screen.put_text(1, 0, "abc", style_with_bg(Rgb{22, 22, 22}));
    (void)screen.present(sink);

    sink.clear();
    screen.paint(1, 0, Style{Rgb{250, 100, 50}, Rgb{22, 22, 22}});
    REQUIRE(screen.present(sink) > 0);
    REQUIRE(sink.str().find("48;2;22;22;22") != std::string::npos);
    REQUIRE(sink.str().find("38;2;250;100;50") != std::string::npos);

    sink.clear();
    screen.set_cursor(2, 1, true);
    REQUIRE(screen.present(sink) > 0);
    REQUIRE(sink.str().find("\x1b[2;3H") != std::string::npos);
    REQUIRE(sink.str().find("\x1b[?25h") != std::string::npos);

    sink.clear();
    screen.set_cursor(0, 0, false);
    REQUIRE(screen.present(sink) > 0);
    REQUIRE(sink.str().find("\x1b[?25l") != std::string::npos);
}

TEST_CASE("ScreenBuffer resize invalidates and clamps dimensions", "[screen_buffer]") {
    ScreenBuffer screen(5, 2);
    StringOutputSink sink;
    screen.put_text(0, 0, "abcde", Style{});
    (void)screen.present(sink);
    screen.resize(20, 6);
    REQUIRE(screen.cols() == 20);
    REQUIRE(screen.rows() == 6);
    sink.clear();
    (void)screen.present(sink);
    REQUIRE(sink.str().find("\x1b[?2026h") != std::string::npos);
    screen.resize(0, 0);
    REQUIRE(screen.cols() == 1);
    REQUIRE(screen.rows() == 1);
}

TEST_CASE("ScreenBuffer handles wide glyph diffs without starting mid-glyph", "[screen_buffer]") {
    ScreenBuffer screen(12, 2);
    StringOutputSink sink;
    (void)screen.put_text(4, 0, "\xE6\x97\xA5", Style{});
    (void)screen.present(sink);
    sink.clear();
    screen.put_text(4, 0, "a", Style{});
    (void)screen.present(sink);
    // The row starts at or before the glyph boundary and never emits a lone
    // continuation cell.
    REQUIRE(sink.str().find("\x1b[1;") != std::string::npos);
    REQUIRE(sink.str().find("a") != std::string::npos);
}
