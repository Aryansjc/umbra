#include "config.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace agy::config {

namespace {

std::string_view trim_view(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front())) != 0) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back())) != 0) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::string strip_toml_comment(std::string_view line) {
    bool in_double = false;
    bool in_single = false;
    bool escape = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (escape) {
            escape = false;
            continue;
        }
        if (in_double) {
            if (ch == '\\') {
                escape = true;
            } else if (ch == '"') {
                in_double = false;
            }
            continue;
        }
        if (in_single) {
            if (ch == '\'') {
                in_single = false;
            }
            continue;
        }
        if (ch == '"') {
            in_double = true;
        } else if (ch == '\'') {
            in_single = true;
        } else if (ch == '#') {
            return std::string(line.substr(0, i));
        }
    }
    return std::string(line);
}

bool parse_toml_string(std::string_view val, std::string& out) {
    val = trim_view(val);
    if (val.size() < 2) {
        return false;
    }
    const char quote = val.front();
    if ((quote != '"' && quote != '\'') || val.back() != quote) {
        return false;
    }
    val.remove_prefix(1);
    val.remove_suffix(1);
    if (quote == '\'') {
        out.assign(val);
        return true;
    }
    out.clear();
    out.reserve(val.size());
    for (std::size_t i = 0; i < val.size(); ++i) {
        if (val[i] == '\\' && i + 1 < val.size()) {
            const char next = val[++i];
            switch (next) {
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case '\\': out.push_back('\\'); break;
                case '"': out.push_back('"'); break;
                default: out.push_back(next); break;
            }
        } else {
            out.push_back(val[i]);
        }
    }
    return true;
}

bool parse_toml_int(std::string_view val, int& out) {
    val = trim_view(val);
    if (val.empty()) {
        return false;
    }
    try {
        std::size_t idx = 0;
        const std::string s(val);
        const int parsed = std::stoi(s, &idx, 10);
        if (idx != s.size()) {
            return false;
        }
        out = parsed;
        return true;
    } catch (...) {
        return false;
    }
}

bool parse_toml_bool(std::string_view val, bool& out) {
    val = trim_view(val);
    if (val == "true") {
        out = true;
        return true;
    }
    if (val == "false") {
        out = false;
        return true;
    }
    return false;
}

bool parse_toml_string_array(std::string_view val, std::vector<std::string>& out) {
    val = trim_view(val);
    if (val.size() < 2 || val.front() != '[' || val.back() != ']') {
        return false;
    }
    val.remove_prefix(1);
    val.remove_suffix(1);

    std::vector<std::string> items;
    std::size_t i = 0;
    while (i < val.size()) {
        while (i < val.size() && (std::isspace(static_cast<unsigned char>(val[i])) != 0 || val[i] == ',')) {
            ++i;
        }
        if (i >= val.size()) {
            break;
        }
        const char quote = val[i];
        if (quote != '"' && quote != '\'') {
            return false;
        }
        const std::size_t start = i++;
        bool escape = false;
        while (i < val.size()) {
            if (escape) {
                escape = false;
            } else if (quote == '"' && val[i] == '\\') {
                escape = true;
            } else if (val[i] == quote) {
                ++i;
                break;
            }
            ++i;
        }
        std::string item;
        if (!parse_toml_string(val.substr(start, i - start), item)) {
            return false;
        }
        items.push_back(std::move(item));
    }
    out = std::move(items);
    return true;
}

int bracket_delta(std::string_view s) {
    int delta = 0;
    bool in_double = false;
    bool in_single = false;
    bool escape = false;
    for (char ch : s) {
        if (escape) {
            escape = false;
            continue;
        }
        if (in_double) {
            if (ch == '\\') escape = true;
            else if (ch == '"') in_double = false;
            continue;
        }
        if (in_single) {
            if (ch == '\'') in_single = false;
            continue;
        }
        if (ch == '"') in_double = true;
        else if (ch == '\'') in_single = true;
        else if (ch == '[') ++delta;
        else if (ch == ']') --delta;
    }
    return delta;
}

bool is_valid_theme(std::string_view name) noexcept {
    return name == "opencode-amoled" || name == "catppuccin-mocha" ||
           name == "tokyo-night" || name == "ansi16" || name == "none";
}

bool is_valid_effort(std::string_view effort) noexcept {
    return effort.empty() || effort == "low" || effort == "medium" ||
           effort == "high" || effort == "xhigh" || effort == "max";
}

}  // namespace

ThemeId parse_theme_id(std::string_view name) {
    if (name == "catppuccin-mocha") {
        return ThemeId::catppuccin_mocha;
    }
    if (name == "tokyo-night") {
        return ThemeId::tokyo_night;
    }
    if (name == "ansi16") {
        return ThemeId::ansi16;
    }
    if (name == "none") {
        return ThemeId::none;
    }
    return ThemeId::opencode_amoled;
}

std::string default_config_path() {
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    if (xdg != nullptr && xdg[0] != '\0') {
        return std::string(xdg) + "/agy-lite/config.toml";
    }
    const char* home = std::getenv("HOME");
    if (home != nullptr && home[0] != '\0') {
        return std::string(home) + "/.config/agy-lite/config.toml";
    }
    return {};
}

Config load_config_from_string(std::string_view toml, std::vector<std::string>* warnings) {
    Config cfg;
    std::istringstream iss{std::string(toml)};
    std::string raw_line;
    std::string pending;
    int depth = 0;

    auto apply_kv = [&](std::string_view kv) {
        const std::string_view trimmed = trim_view(kv);
        if (trimmed.empty()) {
            return;
        }
        if (trimmed.front() == '[' && trimmed.back() == ']') {
            return;
        }
        const std::size_t eq = trimmed.find('=');
        if (eq == std::string_view::npos) {
            if (warnings != nullptr) {
                warnings->push_back("Ignoring malformed config line: " + std::string(trimmed));
            }
            return;
        }
        const std::string_view key = trim_view(trimmed.substr(0, eq));
        const std::string_view val = trim_view(trimmed.substr(eq + 1));

        if (key == "theme") {
            std::string s;
            if (parse_toml_string(val, s) && is_valid_theme(s)) {
                cfg.theme = std::move(s);
            } else if (warnings != nullptr) {
                warnings->emplace_back("Ignoring invalid theme value in config");
            }
        } else if (key == "max_preview_lines") {
            int n = 0;
            if (parse_toml_int(val, n)) {
                if (n < 1) {
                    if (warnings != nullptr) {
                        warnings->emplace_back("Clamping max_preview_lines < 1 to 1");
                    }
                    n = 1;
                }
                cfg.max_preview_lines = n;
            } else if (warnings != nullptr) {
                warnings->emplace_back("Ignoring invalid max_preview_lines value");
            }
        } else if (key == "collapse_thinking") {
            bool b = true;
            if (parse_toml_bool(val, b)) {
                cfg.collapse_thinking = b;
            } else if (warnings != nullptr) {
                warnings->emplace_back("Ignoring invalid collapse_thinking value");
            }
        } else if (key == "default_model") {
            std::string s;
            if (parse_toml_string(val, s)) {
                cfg.default_model = std::move(s);
            }
        } else if (key == "default_effort") {
            std::string s;
            if (parse_toml_string(val, s) && is_valid_effort(s)) {
                cfg.default_effort = std::move(s);
            } else if (warnings != nullptr) {
                warnings->emplace_back("Ignoring invalid default_effort value");
            }
        } else if (key == "agy_flags") {
            std::vector<std::string> arr;
            std::string single;
            if (parse_toml_string_array(val, arr)) {
                cfg.agy_flags = std::move(arr);
            } else if (parse_toml_string(val, single)) {
                std::istringstream fss(single);
                std::string tok;
                cfg.agy_flags.clear();
                while (fss >> tok) {
                    cfg.agy_flags.push_back(std::move(tok));
                }
            } else if (warnings != nullptr) {
                warnings->emplace_back("Ignoring invalid agy_flags value");
            }
        } else if (key == "notify_on_complete") {
            bool b = false;
            if (parse_toml_bool(val, b)) {
                cfg.notify_on_complete = b;
            } else if (warnings != nullptr) {
                warnings->emplace_back("Ignoring invalid notify_on_complete value");
            }
        } else if (key == "notify_threshold_sec") {
            int n = 0;
            if (parse_toml_int(val, n) && n >= 0) {
                cfg.notify_threshold_sec = n;
            } else if (warnings != nullptr) {
                warnings->emplace_back("Ignoring invalid notify_threshold_sec value");
            }
        }
    };

    while (std::getline(iss, raw_line)) {
        const std::string clean = strip_toml_comment(raw_line);
        const std::string_view view = trim_view(clean);
        if (view.empty()) {
            continue;
        }
        if (!pending.empty()) {
            pending.push_back(' ');
            pending.append(view);
            depth += bracket_delta(view);
            if (depth <= 0) {
                apply_kv(pending);
                pending.clear();
                depth = 0;
            }
            continue;
        }
        const std::size_t eq = view.find('=');
        if (eq != std::string_view::npos) {
            const std::string_view rhs = trim_view(view.substr(eq + 1));
            if (!rhs.empty() && rhs.front() == '[') {
                depth = bracket_delta(rhs);
                if (depth > 0) {
                    pending = std::string(view);
                    continue;
                }
            }
        }
        apply_kv(view);
    }

    if (!pending.empty()) {
        apply_kv(pending);
    }
    return cfg;
}

Config load_config_from_file(const std::string& path, std::vector<std::string>* warnings) {
    if (path.empty()) {
        return Config{};
    }
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        return Config{};
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return load_config_from_string(oss.str(), warnings);
}

void apply_environment_overrides(
    Config& cfg,
    const char* no_color_env,
    const char* term_env,
    bool stdout_is_tty) {
    const bool no_color_set = (no_color_env != nullptr && no_color_env[0] != '\0');
    const bool dumb_term = (term_env != nullptr && std::string_view(term_env) == "dumb");
    if (!stdout_is_tty || no_color_set || dumb_term) {
        cfg.no_color = true;
        cfg.theme = "none";
    }
}

namespace {

/// Validate a value for a writable config key before touching the file.
bool validate_config_value(std::string_view key, std::string_view value, std::string& error_out) {
    if (key == "theme") {
        if (!is_valid_theme(value)) {
            error_out = "unknown theme '" + std::string(value) +
                        "' (expected opencode-amoled, catppuccin-mocha, tokyo-night, ansi16, none)";
            return false;
        }
        return true;
    }
    if (key == "default_effort") {
        if (!is_valid_effort(value)) {
            error_out = "unknown effort '" + std::string(value) +
                        "' (expected low, medium, high, xhigh, max)";
            return false;
        }
        return true;
    }
    if (key == "max_preview_lines" || key == "notify_threshold_sec") {
        std::string_view v = trim_view(value);
        if (v.empty()) {
            error_out = std::string(key) + " requires an integer value";
            return false;
        }
        for (const char c : v) {
            if (std::isdigit(static_cast<unsigned char>(c)) == 0) {
                error_out = std::string(key) + " requires a non-negative integer";
                return false;
            }
        }
        return true;
    }
    if (key == "collapse_thinking" || key == "notify_on_complete") {
        if (value != "true" && value != "false") {
            error_out = std::string(key) + " requires true or false";
            return false;
        }
        return true;
    }
    if (key == "default_model") {
        if (value.empty()) {
            error_out = "default_model requires a model slug";
            return false;
        }
        return true;
    }
    error_out = "unsupported config key '" + std::string(key) +
                "' (writable: theme, collapse_thinking, max_preview_lines, default_model, "
                "default_effort, notify_on_complete, notify_threshold_sec)";
    return false;
}

std::string toml_key_line(std::string_view key, std::string_view value) {
    std::string line(key);
    line.append(" = ");
    if (key == "max_preview_lines" || key == "notify_threshold_sec" ||
        key == "collapse_thinking" || key == "notify_on_complete") {
        line.append(value);
    } else {
        line.push_back('"');
        for (const char c : value) {
            if (c == '"' || c == '\\') {
                line.push_back('\\');
            }
            line.push_back(c);
        }
        line.push_back('"');
    }
    return line;
}

}  // namespace

bool save_config_key(
    const std::string& path,
    std::string_view key,
    std::string_view value,
    std::string& error_out) {
    error_out.clear();
    if (path.empty()) {
        error_out = "config path is empty";
        return false;
    }
    if (!validate_config_value(key, value, error_out)) {
        return false;
    }

    std::vector<std::string> lines;
    {
        std::ifstream ifs(path);
        std::string line;
        while (std::getline(ifs, line)) {
            lines.push_back(std::move(line));
        }
    }

    const std::string replacement = toml_key_line(key, value);
    bool replaced = false;
    for (std::string& line : lines) {
        const std::string clean = strip_toml_comment(line);
        const std::string_view view = trim_view(clean);
        const std::size_t eq = view.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        if (trim_view(view.substr(0, eq)) == key) {
            line = replacement;
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        lines.push_back(replacement);
    }

    std::error_code ec;
    const std::filesystem::path target(path);
    if (target.has_parent_path()) {
        std::filesystem::create_directories(target.parent_path(), ec);
        if (ec) {
            error_out = "cannot create config directory: " + ec.message();
            return false;
        }
    }

    const std::string tmp_path = path + ".tmp";
    {
        std::ofstream ofs(tmp_path, std::ios::trunc);
        if (!ofs.is_open()) {
            error_out = "cannot open temp config file: " + tmp_path;
            return false;
        }
        for (const std::string& line : lines) {
            ofs << line << '\n';
        }
        ofs.flush();
        if (!ofs.good()) {
            error_out = "failed writing temp config file: " + tmp_path;
            std::remove(tmp_path.c_str());
            return false;
        }
    }
    if (std::rename(tmp_path.c_str(), path.c_str()) != 0) {
        error_out = "failed to atomically replace config: " + path;
        std::remove(tmp_path.c_str());
        return false;
    }
    return true;
}

std::string format_config(const Config& cfg) {
    std::ostringstream oss;
    oss << "theme              = " << cfg.theme << '\n';
    oss << "max_preview_lines  = " << cfg.max_preview_lines << '\n';
    oss << "collapse_thinking  = " << (cfg.collapse_thinking ? "true" : "false") << '\n';
    oss << "default_model      = " << (cfg.default_model.empty() ? "(unset)" : cfg.default_model)
        << '\n';
    oss << "default_effort     = "
        << (cfg.default_effort.empty() ? "(unset)" : cfg.default_effort) << '\n';
    oss << "notify_on_complete = " << (cfg.notify_on_complete ? "true" : "false") << '\n';
    oss << "notify_threshold_sec = " << cfg.notify_threshold_sec << '\n';
    oss << "agy_flags          = ";
    if (cfg.agy_flags.empty()) {
        oss << "(none)";
    } else {
        for (std::size_t i = 0; i < cfg.agy_flags.size(); ++i) {
            if (i != 0) {
                oss << ' ';
            }
            oss << cfg.agy_flags[i];
        }
    }
    oss << '\n';
    return oss.str();
}

}  // namespace agy::config
