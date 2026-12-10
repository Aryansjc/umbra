#include <catch2/catch_test_macros.hpp>

#include <sstream>
#include <string>

#include "diff_formatter.hpp"
#include "theme.hpp"

using namespace agy::config;
using namespace agy::core;
using namespace agy::render;

TEST_CASE("DiffFormatter handles pure add and pure delete", "[diff]") {
    const Theme plain = make_theme(ThemeId::none);

    ToolDiff add_diff;
    add_diff.path = "new.txt";
    add_diff.has_old_text = false;
    add_diff.new_text = "alpha\nbeta\n";
    const std::string add_out = format_tool_diff(add_diff, plain);
    REQUIRE(add_out.find("+alpha") != std::string::npos);
    REQUIRE(add_out.find("+beta") != std::string::npos);
    REQUIRE(add_out.find('\x1b') == std::string::npos);

    ToolDiff del_diff;
    del_diff.path = "old.txt";
    del_diff.old_text = "one\ntwo\n";
    del_diff.new_text = "";
    const std::string del_out = format_tool_diff(del_diff, plain);
    REQUIRE(del_out.find("-one") != std::string::npos);
    REQUIRE(del_out.find("-two") != std::string::npos);
}

TEST_CASE("DiffFormatter collapses unchanged lines into multi-hunk 3-line context", "[diff]") {
    const Theme plain = make_theme(ThemeId::none);
    std::ostringstream old_s;
    std::ostringstream new_s;
    for (int i = 1; i <= 25; ++i) {
        old_s << "line " << i << '\n';
        if (i == 2) {
            new_s << "line 2 modified\n";
        } else if (i == 23) {
            new_s << "line 23 modified\n";
        } else {
            new_s << "line " << i << '\n';
        }
    }

    ToolDiff d;
    d.path = "multi.txt";
    d.old_text = old_s.str();
    d.new_text = new_s.str();
    const std::string out = format_tool_diff(d, plain);

    // Two distinct hunks separated by collapsed unchanged middle lines (line 10..15 omitted)
    REQUIRE(out.find("@@ -1,5 +1,5 @@") != std::string::npos);
    REQUIRE(out.find("@@ -20,6 +20,6 @@") != std::string::npos);
    REQUIRE(out.find("line 12") == std::string::npos);
}

TEST_CASE("DiffFormatter handles missing trailing newline and >40 diff-line truncation", "[diff]") {
    const Theme plain = make_theme(ThemeId::none);

    ToolDiff no_nl;
    no_nl.path = "nonl.txt";
    no_nl.old_text = "hello";
    no_nl.new_text = "world";
    const std::string no_nl_out = format_tool_diff(no_nl, plain);
    REQUIRE(no_nl_out.find("-hello") != std::string::npos);
    REQUIRE(no_nl_out.find("+world") != std::string::npos);

    std::ostringstream old_s;
    std::ostringstream new_s;
    for (int i = 1; i <= 60; ++i) {
        old_s << "old " << i << '\n';
        new_s << "new " << i << '\n';
    }
    ToolDiff big;
    big.path = "big.txt";
    big.old_text = old_s.str();
    big.new_text = new_s.str();

    DiffRenderOptions opts;
    opts.max_lines = 40;
    opts.expand_step_id = 7;
    const std::string big_out = format_tool_diff(big, plain, opts);
    REQUIRE(big_out.find("+81 more diff lines (/expand #7)") != std::string::npos);
}
