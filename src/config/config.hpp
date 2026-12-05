#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace agy::config {

enum class ThemeId : std::uint8_t { opencode_amoled, catppuccin_mocha, tokyo_night, ansi16, none };

struct Config {
    std::string theme{"opencode-amoled"};
    int max_preview_lines{4};
    bool collapse_thinking{true};
    std::string default_model;
    std::string default_effort;
    std::vector<std::string> agy_flags;
    bool notify_on_complete{false};
    int notify_threshold_sec{30};
    bool no_color{false};
};

/// Atomically persist one supported key into an agy-lite TOML config file.
/// Unknown keys and invalid values are rejected without modifying the file.
/// The write goes through a sibling temp file followed by rename(2).
bool save_config_key(
    const std::string& path,
    std::string_view key,
    std::string_view value,
    std::string& error_out);

/// Render the active config currently applied by this process.
std::string format_config(const Config& cfg);

ThemeId parse_theme_id(std::string_view name);
std::string default_config_path();

Config load_config_from_string(std::string_view toml, std::vector<std::string>* warnings = nullptr);
Config load_config_from_file(const std::string& path, std::vector<std::string>* warnings = nullptr);

void apply_environment_overrides(
    Config& cfg,
    const char* no_color_env,
    const char* term_env,
    bool stdout_is_tty);

}  // namespace agy::config
