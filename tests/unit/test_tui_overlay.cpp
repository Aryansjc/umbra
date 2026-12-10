#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <string>
#include <vector>

#include "screen_buffer.hpp"
#include "transcript.hpp"
#include "tui_layout.hpp"
#include "tui_overlay.hpp"
#include "tui_renderer.hpp"

using namespace agy;
using namespace agy::render;

namespace {

std::string screen_row(const ScreenBuffer& screen, std::size_t y) {
    std::string row;
    for (std::size_t x = 0; x < screen.cols(); ++x) {
        const auto& cell = screen.cell(x, y);
        row.append(cell.utf8, cell.len);
    }
    return row;
}

}  // namespace

TEST_CASE("CompletionMenu wraps selection and closes on empty entries", "[tui_overlay]") {
    CompletionMenu menu;
    menu.set_title("Commands");
    menu.set_hint("navigate");
    menu.set_entries({
        CompletionEntry{"/help", "Show help", "local"},
        CompletionEntry{"/model", "Choose model", "local"},
        CompletionEntry{"/compact", "Compact", "server"},
    });
    REQUIRE(menu.is_open());
    REQUIRE(menu.selected_index() == 0);
    REQUIRE(menu.selected() != nullptr);
    REQUIRE(menu.selected()->label == "/help");

    menu.move_up();
    REQUIRE(menu.selected_index() == 2);
    REQUIRE(menu.selected()->tag == "server");
    menu.move_down();
    REQUIRE(menu.selected_index() == 0);

    menu.set_entries({});
    REQUIRE_FALSE(menu.is_open());
    REQUIRE(menu.selected() == nullptr);
}

TEST_CASE("Picker opens on the current value and wraps navigation", "[tui_overlay]") {
    Picker picker;
    picker.open(
        "Select model",
        {
            PickerOption{"mock-model-a", "mock-model-a", "current"},
            PickerOption{"mock-model-b", "mock-model-b", {}},
            PickerOption{"mock-model-c", "mock-model-c", {}},
        },
        "mock-model-b");
    REQUIRE(picker.is_open());
    REQUIRE(picker.title() == "Select model");
    REQUIRE(picker.selected_index() == 1);
    REQUIRE(picker.selected() != nullptr);
    REQUIRE(picker.selected()->value == "mock-model-b");

    picker.move_up();
    REQUIRE(picker.selected_index() == 0);
    picker.move_up();
    REQUIRE(picker.selected_index() == 2);
    picker.move_down();
    REQUIRE(picker.selected_index() == 0);

    picker.close();
    REQUIRE_FALSE(picker.is_open());
    REQUIRE(picker.selected() == nullptr);
}

TEST_CASE("rank_path_candidates prefers basename prefixes and honours limits", "[tui_overlay]") {
    const std::vector<std::string> paths{
        "README.md",
        "build/out.o",
        "docs/readme.md",
        "src/main.cpp",
        "src/readme.txt",
    };

    const auto readme = rank_path_candidates(paths, "read", 8);
    REQUIRE(readme.size() == 3);
    REQUIRE(paths[readme[0]] == "README.md");
    REQUIRE(paths[readme[1]] == "docs/readme.md");
    REQUIRE(paths[readme[2]] == "src/readme.txt");

    const auto limited = rank_path_candidates(paths, "read", 2);
    REQUIRE(limited.size() == 2);
    REQUIRE(paths[limited[0]] == "README.md");

    const auto by_path = rank_path_candidates(paths, "src/", 8);
    REQUIRE(by_path.size() == 2);
    REQUIRE(paths[by_path[0]] == "src/main.cpp");
    REQUIRE(paths[by_path[1]] == "src/readme.txt");

    const auto empty = rank_path_candidates(paths, "", 2);
    REQUIRE(empty.size() == 2);
    REQUIRE(paths[empty[0]] == "README.md");
    REQUIRE(paths[empty[1]] == "build/out.o");

    REQUIRE(rank_path_candidates(paths, "zzz", 8).empty());
}

TEST_CASE("rank_path_candidates filters 2000 files in under 2 ms", "[tui_overlay][perf]") {
    std::vector<std::string> paths;
    paths.reserve(2000);
    for (std::size_t i = 0; i < 2000; ++i) {
        std::string name = "src/dir/file_";
        const std::string digits = std::to_string(i);
        name.append(4 - std::min<std::size_t>(4, digits.size()), '0');
        name.append(digits);
        name.append(".cpp");
        paths.push_back(std::move(name));
    }

    constexpr std::size_t kIterations = 200;
    std::size_t total = 0;
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < kIterations; ++i) {
        total += rank_path_candidates(paths, "file_1999", 8).size();
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    const double per_call_us =
        std::chrono::duration<double, std::micro>(elapsed).count() /
        static_cast<double>(kIterations);
    REQUIRE(total > 0);
    REQUIRE(per_call_us < 2000.0);
}

TEST_CASE("Renderer docks the completion menu above the composer", "[tui_overlay]") {
    CompletionMenu menu;
    menu.set_title("Commands");
    menu.set_hint("arrows navigate");
    menu.set_entries({
        CompletionEntry{"/help", "Show keybindings and commands", "local"},
        CompletionEntry{"/model", "Choose the model", "local"},
        CompletionEntry{"/compact", "Compact conversation", "server"},
    });

    Transcript transcript("/repo");
    TuiViewState state;
    state.prompt_text = "/";
    state.prompt_cursor = 1;
    ScreenBuffer screen(120, 40);
    TuiRenderer renderer;

    const TuiFrameInfo info =
        renderer.draw(screen, transcript, state, nullptr, &menu, nullptr);
    REQUIRE(info.completion_rect.h > 0);
    const LayoutGeometry layout = compute_layout(120, 40, state.sidebar_enabled, 1);
    REQUIRE(info.completion_rect.y + info.completion_rect.h <= layout.composer_top);

    bool help_visible = false;
    bool server_tag_visible = false;
    bool modal_bg = false;
    for (std::size_t y = info.completion_rect.y;
         y < info.completion_rect.y + info.completion_rect.h; ++y) {
        const std::string row = screen_row(screen, y);
        if (row.find("/help") != std::string::npos) {
            help_visible = true;
        }
        if (row.find("server") != std::string::npos) {
            server_tag_visible = true;
        }
        if (screen.cell(info.completion_rect.x + 1, y).style.bg ==
            renderer.palette().modal) {
            modal_bg = true;
        }
    }
    REQUIRE(help_visible);
    REQUIRE(server_tag_visible);
    REQUIRE(modal_bg);
}

TEST_CASE("Renderer shows picker title, current marker, and options", "[tui_overlay]") {
    Picker picker;
    picker.open(
        "Select model",
        {
            PickerOption{"mock-model-a", "mock-model-a", {}},
            PickerOption{"mock-model-b", "mock-model-b", {}},
        },
        "mock-model-a");

    Transcript transcript("/repo");
    TuiViewState state;
    ScreenBuffer screen(120, 40);
    TuiRenderer renderer;
    (void)renderer.draw(screen, transcript, state, nullptr, nullptr, &picker);

    bool title = false;
    bool current = false;
    bool option = false;
    for (std::size_t y = 0; y < screen.rows(); ++y) {
        const std::string row = screen_row(screen, y);
        if (row.find("Select model") != std::string::npos) {
            title = true;
        }
        if (row.find("\xE2\x9C\x93") != std::string::npos &&
            row.find("mock-model-a") != std::string::npos) {
            current = true;
        }
        if (row.find("mock-model-b") != std::string::npos) {
            option = true;
        }
    }
    REQUIRE(title);
    REQUIRE(current);
    REQUIRE(option);
}
