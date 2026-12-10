#include <catch2/catch_test_macros.hpp>

#include <iterator>
#include <string>
#include <string_view>

#include "syntax_highlight.hpp"
#include "theme.hpp"

using namespace agy::render;
using namespace agy::config;

namespace {

bool has_class(const HighlightedLine& line, SyntaxClass cls, std::string_view text) {
    for (const auto& token : line) {
        if (token.cls == cls && token.text == text) {
            return true;
        }
    }
    return false;
}

}  // namespace

TEST_CASE("normalize_language accepts aliases and rejects unknown fences", "[syntax_highlight]") {
    REQUIRE(normalize_language("c") == "c");
    REQUIRE(normalize_language("h") == "c");
    REQUIRE(normalize_language("C++") == "cpp");
    REQUIRE(normalize_language("cc") == "cpp");
    REQUIRE(normalize_language("py") == "python");
    REQUIRE(normalize_language("shell") == "bash");
    REQUIRE(normalize_language("fish") == "fish");
    REQUIRE(normalize_language("rs") == "rust");
    REQUIRE(normalize_language("javascript") == "js");
    REQUIRE(normalize_language("tsx") == "ts");
    REQUIRE(normalize_language("jsonc") == "json");
    REQUIRE(normalize_language("toml") == "toml");
    REQUIRE(normalize_language("cmake") == "cmake");
    REQUIRE(normalize_language("patch") == "diff");
    REQUIRE(normalize_language("{.python}") == "python");
    REQUIRE(normalize_language("brainfuck").empty());
    REQUIRE(normalize_language("").empty());
}

TEST_CASE("syntax highlighting preserves every visible byte", "[syntax_highlight]") {
    const std::string_view samples[] = {
        "int main() { return 42; }  // entry",
        "def greet(name):\n",
        "echo \"hello $USER\" | grep h",
        "fn main() { let x: i32 = 1; }",
        "const value = await fetch(`/api`);",
        "{\"name\": \"agy\", \"count\": 3}",
        "name = \"agy\" # comment",
        "target_link_libraries(app PRIVATE core)",
        "@@ -1,2 +1,2 @@",
        "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E // CJK",
        "\x1b[31mnot a real escape\x1b[0m",
    };
    const std::string_view languages[] = {
        "cpp", "python", "bash", "rust", "ts", "json", "toml", "cmake", "diff", "cpp", "text"};
    for (std::size_t i = 0; i < std::size(samples); ++i) {
        const HighlightedLine line =
            highlight_syntax_line(samples[i], languages[i]);
        REQUIRE(highlighted_plain_text(line) == samples[i]);
        for (const auto& token : line) {
            REQUIRE_FALSE(token.text.empty());
        }
        REQUIRE(highlight_syntax_line(samples[i], languages[i]) == line);
    }
}

TEST_CASE("syntax classes identify keywords, literals, and diff markers", "[syntax_highlight]") {
    const HighlightedLine cpp =
        highlight_syntax_line("const int value = 42; // note", "cpp");
    REQUIRE(has_class(cpp, SyntaxClass::keyword, "const"));
    REQUIRE(has_class(cpp, SyntaxClass::type, "int"));
    REQUIRE(has_class(cpp, SyntaxClass::number, "42"));
    REQUIRE(has_class(cpp, SyntaxClass::comment, "// note"));

    const HighlightedLine string_line =
        highlight_syntax_line("auto s = \"text\";", "cpp");
    REQUIRE(has_class(string_line, SyntaxClass::string, "\"text\""));

    const HighlightedLine diff = highlight_syntax_line("+added", "diff");
    REQUIRE(has_class(diff, SyntaxClass::added, "+added"));
    const HighlightedLine removed = highlight_syntax_line("-gone", "diff");
    REQUIRE(has_class(removed, SyntaxClass::removed, "-gone"));
    const HighlightedLine hunk = highlight_syntax_line("@@ -1 +1 @@", "diff");
    REQUIRE(has_class(hunk, SyntaxClass::meta, "@@ -1 +1 @@"));

    const HighlightedLine json = highlight_syntax_line("{\"key\": true}", "json");
    REQUIRE(has_class(json, SyntaxClass::property, "\"key\""));
    REQUIRE(has_class(json, SyntaxClass::constant, "true"));

    const HighlightedLine cmake =
        highlight_syntax_line("target_link_libraries(app PRIVATE core)", "cmake");
    REQUIRE(has_class(cmake, SyntaxClass::keyword, "target_link_libraries"));
}

TEST_CASE("syntax colors follow the AMOLED palette", "[syntax_highlight]") {
    const UiPalette palette = make_ui_palette();
    REQUIRE(syntax_color(SyntaxClass::keyword, palette) == palette.plan);
    REQUIRE(syntax_color(SyntaxClass::type, palette) == palette.auto_mode);
    REQUIRE(syntax_color(SyntaxClass::string, palette) == palette.emerald);
    REQUIRE(syntax_color(SyntaxClass::number, palette) == palette.amber);
    const agy::config::Rgb comment_color{92, 92, 92};
    REQUIRE(syntax_color(SyntaxClass::comment, palette) == comment_color);
    REQUIRE(syntax_color(SyntaxClass::added, palette) == palette.diff_add_fg);
    REQUIRE(syntax_color(SyntaxClass::removed, palette) == palette.diff_del_fg);
    REQUIRE(syntax_color(SyntaxClass::text, palette) == palette.prose);
}
