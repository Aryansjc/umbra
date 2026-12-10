#include <catch2/catch_test_macros.hpp>

#include <string>

#include "command_palette.hpp"
#include "events.hpp"
#include "screen_buffer.hpp"
#include "transcript.hpp"
#include "tui_layout.hpp"
#include "tui_renderer.hpp"

using namespace agy;
using namespace agy::render;

namespace {

std::string screen_text(const ScreenBuffer& screen) {
    std::string out;
    for (std::size_t y = 0; y < screen.rows(); ++y) {
        for (std::size_t x = 0; x < screen.cols(); ++x) {
            const auto& cell = screen.cell(x, y);
            out.append(cell.utf8, cell.len);
        }
        out.push_back('\n');
    }
    return out;
}

}  // namespace

TEST_CASE("Sidebar visibility and width follow the 100-column rule", "[tui_layout]") {
    REQUIRE_FALSE(sidebar_auto_visible(99));
    REQUIRE(sidebar_auto_visible(100));
    REQUIRE(sidebar_width(100, true) == 24);
    REQUIRE(sidebar_width(120, true) == 26);
    REQUIRE(sidebar_width(160, true) == 34);
    REQUIRE(sidebar_width(200, true) == 34);
    REQUIRE(sidebar_width(120, false) == 0);
}

TEST_CASE("Composer grows from three to eight rows", "[tui_layout]") {
    REQUIRE(composer_height(0) == 3);
    REQUIRE(composer_height(1) == 3);
    REQUIRE(composer_height(2) == 4);
    REQUIRE(composer_height(6) == 8);
    REQUIRE(composer_height(20) == 8);
}

TEST_CASE("Split layout reserves transcript, composer and status rows", "[tui_layout]") {
    const LayoutGeometry wide = compute_layout(160, 48, true, 1);
    REQUIRE(wide.sidebar_visible);
    REQUIRE(wide.sidebar_w == 34);
    REQUIRE(wide.left_w == 126);
    REQUIRE(wide.composer_h == 3);
    REQUIRE(wide.composer_top == 44);
    REQUIRE(wide.viewport_rows == 44);
    REQUIRE(wide.status_row == 47);
    REQUIRE(wide.content_w == 122);

    const LayoutGeometry narrow = compute_layout(80, 24, true, 1);
    REQUIRE_FALSE(narrow.sidebar_visible);
    REQUIRE(narrow.sidebar_w == 0);
    REQUIRE(narrow.left_w == 80);
    REQUIRE(narrow.composer_top == 20);
    REQUIRE(narrow.viewport_rows == 20);
    REQUIRE(narrow.status_row == 23);

    const LayoutGeometry tall = compute_layout(120, 24, true, 6);
    REQUIRE(tall.composer_h == 8);
    REQUIRE(tall.composer_top == 15);
    REQUIRE(tall.viewport_rows == 15);
}

TEST_CASE("Palette modal is centered and clamped", "[tui_layout]") {
    const Rect r = centered_modal(160, 48);
    REQUIRE(r.w == 64);
    REQUIRE(r.h == 16);
    REQUIRE(r.x == 48);
    REQUIRE(r.y == 16);
    REQUIRE(r.contains(48, 16));
    REQUIRE_FALSE(r.contains(112, 16));

    const Rect tiny = centered_modal(10, 5);
    REQUIRE(tiny.w == 6);
    REQUIRE(tiny.h == 1);
    REQUIRE(tiny.x == 2);
    REQUIRE(tiny.y == 2);
}

TEST_CASE("Composer layout maps bytes, newlines and wide glyphs", "[tui_layout]") {
    const std::string text = "abc\ndef";
    const ComposerLayout layout = layout_composer(text, 5, 20);
    REQUIRE(layout.lines.size() == 2);
    REQUIRE(layout.lines[0].text == "abc");
    REQUIRE(layout.lines[1].text == "def");
    REQUIRE(layout.cursor_line == 1);
    REQUIRE(layout.cursor_col == 1);
    REQUIRE(layout.text_rows == 2);

    const std::string wide = "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E";
    const ComposerLayout wl = layout_composer(wide, wide.size(), 3);
    REQUIRE(wl.lines.size() == 3);
    REQUIRE(wl.lines[0].text == "\xE6\x97\xA5");
    REQUIRE(wl.lines[1].text == "\xE6\x9C\xAC");
    REQUIRE(wl.lines[2].text == "\xE8\xAA\x9E");
    REQUIRE(wl.cursor_line == 2);
    REQUIRE(wl.cursor_col == 2);
}

TEST_CASE("Token and status formatting helpers", "[tui_layout]") {
    REQUIRE(format_comma_tokens(0) == "0");
    REQUIRE(format_comma_tokens(999) == "999");
    REQUIRE(format_comma_tokens(16384) == "16,384");
    REQUIRE(format_compact_tokens(950) == "950");
    REQUIRE(format_compact_tokens(16384) == "16.4K");
    REQUIRE(format_compact_tokens(1500000) == "1.5M");
    REQUIRE(usage_percent(0, 1000) == 0);
    REQUIRE(usage_percent(250, 1000) == 25);
    REQUIRE(usage_percent(500, 0) == 0);
    REQUIRE(tokens_per_second(0, 1.0) == 0.0);
    REQUIRE(tokens_per_second(100, 0.01) == 0.0);
    REQUIRE(tokens_per_second(100, 2.0) == 50.0);
    REQUIRE(shorten_cwd("/home/dev/project", "/home/dev") == "~/project");
    REQUIRE(shorten_cwd("/tmp/x", "") == "/tmp/x");
    REQUIRE(mode_id(TurnMode::build) == "default");
    REQUIRE(mode_label(TurnMode::build) == "Build");
    REQUIRE(mode_from_id("accept-edits") == TurnMode::accept_edits);
    REQUIRE(mode_from_id("plan") == TurnMode::plan);
    REQUIRE(mode_from_id("bogus") == TurnMode::build);
}

TEST_CASE("TuiRenderer draws split panes and tracks activity hit regions", "[tui_layout]") {
    Transcript transcript("/home/dev/project");
    transcript.append_user("Inspect the code");
    core::ToolDone done;
    done.status = "completed";
    done.title = "Read src/main.cpp";
    done.kind = "read";
    done.target = "src/main.cpp";
    done.output_text = "int main() {}";
    transcript.add_tool_done(done);
    transcript.append_assistant_delta("The entry point is `main`.\n\n- one\n- two\n");
    core::UsageInfo usage;
    usage.output_tokens = 80;
    transcript.append_turn_footer(TurnMode::build, "gemini-pro", 2.0, usage);

    TuiViewState state;
    state.cwd = "/home/dev/project";
    state.git_branch = "main";
    state.model = "gemini-pro";
    state.effort = "high";
    state.context_used = 1400;
    state.context_size = 20000;
    state.session_title = "Inspect";

    TuiRenderer renderer;
    ScreenBuffer wide(160, 48);
    const TuiFrameInfo info = renderer.draw(wide, transcript, state);
    REQUIRE(info.total_lines > 0);
    REQUIRE_FALSE(info.activity_hits.empty());
    REQUIRE(info.composer_text_rows == 1);
    REQUIRE(wide.cell(126, 0).style.bg == config::Rgb{16, 16, 16});
    REQUIRE(wide.cell(0, 44).style.bg == config::Rgb{22, 22, 22});
    const std::string wide_text = screen_text(wide);
    REQUIRE(wide_text.find("Context") != std::string::npos);
    REQUIRE(wide_text.find("1,400 tokens") != std::string::npos);
    REQUIRE(wide_text.find("7% used") != std::string::npos);
    REQUIRE(wide_text.find("ctrl+p commands") != std::string::npos);
    REQUIRE(wide_text.find("Build") != std::string::npos);

    ScreenBuffer narrow(80, 24);
    const TuiFrameInfo narrow_info = renderer.draw(narrow, transcript, state);
    REQUIRE(narrow_info.jump.visible == false);
    REQUIRE(narrow.cell(79, 0).style.bg == config::Rgb{0, 0, 0});
    const std::string narrow_text = screen_text(narrow);
    REQUIRE(narrow_text.find("Context") == std::string::npos);
    REQUIRE(narrow_text.find("ctrl+p commands") != std::string::npos);

    for (int i = 0; i < 30; ++i) {
        transcript.append_user("overflow question " + std::to_string(i));
    }
    state.scroll_lines = 3;
    ScreenBuffer scrolled(80, 24);
    const TuiFrameInfo scrolled_info = renderer.draw(scrolled, transcript, state);
    REQUIRE(scrolled_info.max_scroll > 0);
    REQUIRE(scrolled_info.jump.visible);
}

TEST_CASE("ctrl+p fuzzy filter ranks entries and rejects non-matches", "[tui_layout]") {
    CommandPalette palette;
    palette.add(PaletteEntry{"Switch mode: Build", "default", "mode:default", "Modes"});
    palette.add(PaletteEntry{"Switch mode: Plan", "plan", "mode:plan", "Modes"});
    palette.add(PaletteEntry{"Toggle sidebar", "ctrl+b", "action:sidebar", "View"});
    palette.add(PaletteEntry{"Copy last response", "OSC 52", "action:copy", "View"});
    palette.add(PaletteEntry{"Quit", "ctrl+c ctrl+c", "action:quit", "App"});

    palette.open();
    palette.set_query("tsb");
    REQUIRE(palette.selected() != nullptr);
    REQUIRE(palette.selected()->action_id == "action:sidebar");

    palette.set_query("plan");
    REQUIRE(palette.selected() != nullptr);
    REQUIRE(palette.selected()->action_id == "mode:plan");

    palette.set_query("copy resp");
    REQUIRE(palette.selected() != nullptr);
    REQUIRE(palette.selected()->action_id == "action:copy");

    palette.set_query("zzzz-no-match");
    REQUIRE(palette.selected() == nullptr);

    palette.set_query("");
    REQUIRE(palette.selected() != nullptr);
    palette.move_down();
    REQUIRE(palette.selected() != nullptr);
    palette.close();
    REQUIRE(palette.selected() == nullptr);
}

TEST_CASE("Permission gate renders above the composer with amber keys", "[tui_layout]") {
    core::PermissionRequest req;
    req.rpc_id = std::int64_t{7};
    req.tool_title = "Edit src/main.cpp";
    req.tool_kind = "edit";
    req.preview = "int main() {}";
    core::PermissionOption allow;
    allow.option_id = "allow-once";
    allow.name = "Allow once";
    allow.kind = "allow_once";
    req.options.push_back(allow);

    TuiViewState state;
    state.permission = &req;
    state.model = "gemini-pro";
    state.effort = "high";
    Transcript t("/repo");
    t.append_user("edit");
    TuiRenderer renderer;
    ScreenBuffer screen(120, 30);
    const TuiFrameInfo info = renderer.draw(screen, t, state);
    REQUIRE(info.composer_text_rows == 1);
    bool found_key = false;
    for (std::size_t y = 0; y < screen.rows(); ++y) {
        std::string row;
        for (std::size_t x = 0; x < screen.cols(); ++x) {
            const auto& cell = screen.cell(x, y);
            row.append(cell.utf8, cell.len);
        }
        if (row.find("[y] Allow once") != std::string::npos) {
            found_key = true;
        }
        if (row.find("[v] Full preview") != std::string::npos) {
            found_key = true;
        }
    }
    REQUIRE(found_key);
}
