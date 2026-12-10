#include <catch2/catch_test_macros.hpp>

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "config.hpp"
#include "session_store.hpp"
#include "theme.hpp"

using namespace agy::config;
using namespace agy::core;

TEST_CASE("Config returns defaults when file is missing", "[config]") {
    std::vector<std::string> warnings;
    const Config cfg = load_config_from_file("/nonexistent/path/agy-lite-config.toml", &warnings);
    REQUIRE(cfg.theme == "opencode-amoled");
    REQUIRE(parse_theme_id("opencode-amoled") == ThemeId::opencode_amoled);
    REQUIRE(parse_theme_id("unknown-theme") == ThemeId::opencode_amoled);
    REQUIRE(cfg.max_preview_lines == 4);
    REQUIRE(cfg.collapse_thinking == true);
    REQUIRE(cfg.default_model.empty());
    REQUIRE(cfg.default_effort.empty());
    REQUIRE(cfg.agy_flags.empty());
    REQUIRE(cfg.no_color == false);
}

TEST_CASE("opencode-amoled theme exposes the AMOLED semantic palette", "[config][theme]") {
    const Theme theme = make_theme(ThemeId::opencode_amoled);
    REQUIRE(theme.ansi_enabled);
    REQUIRE(std::string_view(theme.prompt_surface).find("48;2;22;22;22") != std::string_view::npos);
    REQUIRE(std::string_view(theme.code_fg).find("126;198;153") != std::string_view::npos);
    REQUIRE(std::string_view(theme.diff_add).find("48;2;22;43;31") != std::string_view::npos);
    REQUIRE(std::string_view(theme.diff_del).find("48;2;46;23;28") != std::string_view::npos);
    REQUIRE(std::string_view(theme.permission).find("229;165;75") != std::string_view::npos);

    const UiPalette ui = make_ui_palette();
    REQUIRE(ui.canvas == Rgb{0, 0, 0});
    REQUIRE(ui.sidebar == Rgb{16, 16, 16});
    REQUIRE(ui.card == Rgb{22, 22, 22});
    REQUIRE(ui.mode_color("default") == Rgb{122, 162, 247});
    REQUIRE(ui.mode_color("accept-edits") == Rgb{126, 198, 153});
    REQUIRE(ui.mode_color("auto") == Rgb{125, 207, 255});
    REQUIRE(ui.mode_color("plan") == Rgb{187, 154, 247});
}

TEST_CASE("Config parses TOML overrides and ignores unknown keys", "[config]") {
    const std::string toml = R"toml(
# Comment line
theme = "tokyo-night"
max_preview_lines = 12
collapse_thinking = false
default_model = "gemini-4-hydrogen-xhigh"
default_effort = "high"
agy_flags = ["--disable-telemetry", "--sandbox"]
unknown_future_key = "ignored"
another_unknown = 42
)toml";

    std::vector<std::string> warnings;
    const Config cfg = load_config_from_string(toml, &warnings);
    REQUIRE(cfg.theme == "tokyo-night");
    REQUIRE(cfg.max_preview_lines == 12);
    REQUIRE(cfg.collapse_thinking == false);
    REQUIRE(cfg.default_model == "gemini-4-hydrogen-xhigh");
    REQUIRE(cfg.default_effort == "high");
    REQUIRE(cfg.agy_flags == std::vector<std::string>{"--disable-telemetry", "--sandbox"});
}

TEST_CASE("Config clamps invalid max_preview_lines and honors NO_COLOR", "[config]") {
    const std::string toml = "max_preview_lines = -5\ntheme = \"catppuccin-mocha\"\n";
    Config cfg = load_config_from_string(toml);
    REQUIRE(cfg.max_preview_lines >= 1);

    apply_environment_overrides(cfg, "1", "xterm-256color", true);
    REQUIRE(cfg.no_color == true);
    REQUIRE(parse_theme_id(cfg.theme) == ThemeId::none);
}

TEST_CASE("SessionStore enforces 100-step cap, 256KB step cap, and 256-line stderr ring", "[session_store]") {
    SessionStore store;

    for (std::size_t i = 0; i < 120; ++i) {
        store.add_step(StepKind::tool, "step " + std::to_string(i), "payload " + std::to_string(i));
    }
    REQUIRE(store.step_count() == SessionStore::kMaxSteps);
    REQUIRE(!store.get_step(1).has_value());
    REQUIRE(store.get_step(120).has_value());
    REQUIRE(store.latest_step()->id == 120);

    const std::string huge(SessionStore::kMaxStepBytes + 4096, 'A');
    const auto big_id = store.add_step(StepKind::tool, "huge", huge);
    const auto big_step = store.get_step(big_id);
    REQUIRE(big_step.has_value());
    REQUIRE(big_step->truncated == true);
    REQUIRE(big_step->content.size() <= SessionStore::kMaxStepBytes);

    for (std::size_t i = 0; i < 300; ++i) {
        store.push_stderr_chunk("err line " + std::to_string(i));
        store.push_stderr_chunk("\n");
    }
    REQUIRE(store.stderr_line_count() == SessionStore::kMaxStderrLines);
    const auto last10 = store.last_stderr_lines(10);
    REQUIRE(last10.size() == 10);
    REQUIRE(last10.front() == "err line 290");
    REQUIRE(last10.back() == "err line 299");
}

TEST_CASE("Config parses notification fields and reports via format_config", "[config]") {
    const std::string toml =
        "notify_on_complete = true\nnotify_threshold_sec = 45\n";
    const Config cfg = load_config_from_string(toml);
    REQUIRE(cfg.notify_on_complete);
    REQUIRE(cfg.notify_threshold_sec == 45);

    const std::string formatted = format_config(cfg);
    REQUIRE(formatted.find("notify_on_complete = true") != std::string::npos);
    REQUIRE(formatted.find("notify_threshold_sec = 45") != std::string::npos);
}

TEST_CASE("save_config_key updates in place, appends new keys and rejects invalid input", "[config]") {
    namespace fs = std::filesystem;
    const fs::path dir =
        fs::temp_directory_path() / ("agy-lite-config-test-" + std::to_string(::getpid()));
    fs::create_directories(dir);
    const std::string path = (dir / "config.toml").string();
    {
        std::ofstream ofs(path);
        ofs << "# user config\n";
        ofs << "theme = \"tokyo-night\"\n";
        ofs << "max_preview_lines = 6\n";
    }

    std::string error;
    REQUIRE(save_config_key(path, "theme", "ansi16", error));
    REQUIRE(error.empty());
    REQUIRE(save_config_key(path, "default_model", "mock-model-a", error));
    REQUIRE(save_config_key(path, "notify_on_complete", "true", error));

    const Config cfg = load_config_from_file(path);
    REQUIRE(cfg.theme == "ansi16");
    REQUIRE(cfg.default_model == "mock-model-a");
    REQUIRE(cfg.notify_on_complete);
    REQUIRE(cfg.max_preview_lines == 6);
    REQUIRE(cfg.notify_threshold_sec == 30);

    REQUIRE_FALSE(save_config_key(path, "theme", "not-a-theme", error));
    REQUIRE(error.find("unknown theme") != std::string::npos);
    REQUIRE_FALSE(save_config_key(path, "collapsed", "true", error));
    REQUIRE(error.find("unsupported config key") != std::string::npos);
    REQUIRE_FALSE(save_config_key(path, "notify_threshold_sec", "-3", error));

    const Config unchanged = load_config_from_file(path);
    REQUIRE(unchanged.theme == "ansi16");

    fs::remove_all(dir);
}
