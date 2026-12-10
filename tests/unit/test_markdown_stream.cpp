#include <catch2/catch_test_macros.hpp>

#include <random>
#include <string>
#include <vector>

#include "markdown_stream.hpp"
#include "theme.hpp"
#include "utf8_width.hpp"

using namespace agy::config;
using namespace agy::render;

namespace {

std::string render_single_chunk(const Theme& theme, std::size_t cols, std::string_view doc) {
    MarkdownStream ms(theme, cols);
    std::string out = ms.feed(doc);
    out += ms.flush_turn();
    return out;
}

std::string render_one_byte_at_a_time(const Theme& theme, std::size_t cols, std::string_view doc) {
    MarkdownStream ms(theme, cols);
    std::string out;
    for (std::size_t i = 0; i < doc.size(); ++i) {
        out += ms.feed(doc.substr(i, 1));
    }
    out += ms.flush_turn();
    return out;
}

std::string render_random_chunks(
    const Theme& theme,
    std::size_t cols,
    std::string_view doc,
    std::uint32_t seed) {
    MarkdownStream ms(theme, cols);
    std::mt19937 rng(seed);
    std::uniform_int_distribution<std::size_t> dist(1, 7);
    std::string out;
    std::size_t pos = 0;
    while (pos < doc.size()) {
        const std::size_t take = std::min(dist(rng), doc.size() - pos);
        out += ms.feed(doc.substr(pos, take));
        pos += take;
    }
    out += ms.flush_turn();
    return out;
}

}  // namespace

TEST_CASE("MarkdownStream 1-byte and random chunks match 1-chunk output identically", "[markdown]") {
    const std::string doc =
        "# Heading One\n"
        "## Sub Heading\n"
        "Paragraph with **bold**, *italic*, `inline_code`, and snake_case_ident.\n"
        "- First bullet with \xE2\x94\x80 \xE2\x9D\xAF \xE2\x9C\x93 and \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E text that wraps nicely across columns\n"
        "1. Numbered item with **strong** emphasis\n"
        "```cpp\n"
        "int main() { return 0; }\n"
        "```\n";

    for (const ThemeId tid : {ThemeId::catppuccin_mocha, ThemeId::none}) {
        const Theme theme = make_theme(tid);
        const std::string one_chunk = render_single_chunk(theme, 80, doc);
        const std::string by_byte = render_one_byte_at_a_time(theme, 80, doc);
        const std::string by_rand = render_random_chunks(theme, 80, doc, 42U);

        REQUIRE(!one_chunk.empty());
        REQUIRE(one_chunk.find("Heading One") != std::string::npos);
        REQUIRE(by_byte == one_chunk);
        REQUIRE(by_rand == one_chunk);

        if (tid == ThemeId::none) {
            REQUIRE(one_chunk.find('\x1b') == std::string::npos);
        }
    }
}

TEST_CASE("MarkdownStream holds incomplete multi-byte UTF-8 in 4-byte carry buffer", "[markdown]") {
    const Theme theme = make_theme(ThemeId::none);
    MarkdownStream ms(theme, 80);

    // '─' is E2 94 80 (3 bytes), '🚀' is F0 9F 9A 80 (4 bytes)
    const std::string glyph = "\xF0\x9F\x9A\x80";
    REQUIRE(ms.feed(glyph.substr(0, 2)).empty());
    REQUIRE(ms.pending_utf8_len() == 2);
    REQUIRE(ms.feed(glyph.substr(2, 1)).empty());
    REQUIRE(ms.pending_utf8_len() == 3);
    REQUIRE(ms.feed(glyph.substr(3, 1)).empty());
    REQUIRE(ms.pending_utf8_len() == 0);
    const std::string flushed = ms.flush_turn();
    REQUIRE(flushed.find(glyph) != std::string::npos);
}

TEST_CASE("MarkdownStream auto-closes unclosed code fence on flush_turn", "[markdown]") {
    const Theme theme = make_theme(ThemeId::none);
    MarkdownStream ms(theme, 80);

    std::string out = ms.feed("```python\nprint('hi')\n");
    REQUIRE(ms.in_code_fence());
    out += ms.flush_turn();
    REQUIRE(!ms.in_code_fence());
    REQUIRE(out.find("┌─ python") != std::string::npos);
    REQUIRE(out.find("│ print('hi')") != std::string::npos);
    REQUIRE(out.find("└─") != std::string::npos);
}

TEST_CASE("MarkdownStream renders headings, lists, and code fences cleanly", "[markdown]") {
    const Theme theme = make_theme(ThemeId::none);
    const std::string out = render_single_chunk(
        theme,
        80,
        "### Title\n- item one\n- item two\n");
    REQUIRE(out.find("Title") != std::string::npos);
    REQUIRE(out.find("• item one") != std::string::npos);
    REQUIRE(out.find("• item two") != std::string::npos);
}

TEST_CASE("MarkdownStream links survive 1-byte splits and never leak URLs in plain mode", "[markdown]") {
    const Theme plain = make_theme(ThemeId::none);
    const Theme color = make_theme(ThemeId::catppuccin_mocha);
    const std::string doc =
        "See [docs](https://example.com/a_(b)) and [notes](file:///tmp/notes.md) now\n";

    const std::string plain_out = render_single_chunk(plain, 80, doc);
    REQUIRE(plain_out.find("docs") != std::string::npos);
    REQUIRE(plain_out.find("notes") != std::string::npos);
    REQUIRE(plain_out.find("https://") == std::string::npos);
    REQUIRE(plain_out.find("file:///") == std::string::npos);
    REQUIRE(plain_out.find('\x1b') == std::string::npos);
    REQUIRE(plain_out.rfind("● ", 0) == 0);

    const std::string color_out = render_single_chunk(color, 80, doc);
    REQUIRE(color_out.find("\x1b]8;;https://example.com/a_(b)\x1b\\") != std::string::npos);
    REQUIRE(color_out.find("file:///tmp/notes.md") != std::string::npos);
    REQUIRE(render_one_byte_at_a_time(color, 80, doc) == color_out);
    REQUIRE(render_random_chunks(color, 80, doc, 7U) == color_out);
}

TEST_CASE("MarkdownStream handles nested punctuation in link labels", "[markdown]") {
    const Theme plain = make_theme(ThemeId::none);
    const std::string out = render_single_chunk(
        plain, 80, "A [outer [inner] end](https://example.com/x) ok\n");
    REQUIRE(out.find("outer [inner] end") != std::string::npos);
    REQUIRE(out.find("https://") == std::string::npos);
}

TEST_CASE("MarkdownStream suppresses OSC 8 for URLs containing control bytes", "[markdown]") {
    const Theme color = make_theme(ThemeId::catppuccin_mocha);
    const std::string doc = "[bad](https://example.com/\x1b[31m) tail\n";
    const std::string out = render_single_chunk(color, 80, doc);
    REQUIRE(out.find("bad") != std::string::npos);
    REQUIRE(out.find("\x1b]8;;") == std::string::npos);
    REQUIRE(out.find("https://") == std::string::npos);
}

TEST_CASE("MarkdownStream frames fences in the answer lane", "[markdown]") {
    const Theme plain = make_theme(ThemeId::none);
    const std::string out = render_single_chunk(
        plain, 80, "Text before\n```cpp\nint x = 1;\n```\n");
    REQUIRE(out.find("  ┌─ cpp") != std::string::npos);
    REQUIRE(out.find("  │ int x = 1;") != std::string::npos);
    REQUIRE(out.find("  └─") != std::string::npos);

    const std::string fence_first =
        render_single_chunk(plain, 80, "```python\nprint(1)\n```\n");
    REQUIRE(fence_first.rfind("●\n", 0) == 0);
    REQUIRE(fence_first.find("\n  ┌─ python") != std::string::npos);
}
