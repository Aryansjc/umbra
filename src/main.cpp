#include <unistd.h>

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>

#include "config.hpp"
#include "process_pipe.hpp"
#include "repl.hpp"
#include "tui_app.hpp"

namespace {

constexpr std::string_view kVersionStr = "0.1.0";

#ifndef AGY_GIT_SHA
#define AGY_GIT_SHA ""
#endif
constexpr std::string_view kGitSha = AGY_GIT_SHA;

void print_help() {
    std::cout
        << "Usage: agy-lite [OPTIONS]\n"
        << "\n"
        << "Scrollback-native C++17 terminal harness for Antigravity CLI (agy).\n"
        << "\n"
        << "Options:\n"
        << "  -p, --print <prompt>           Run one-shot prompt via stream-json (or ACP with --use-acp)\n"
        << "  -i, --prompt-interactive <prompt>  Start interactively and run this prompt first\n"
        << "      --use-acp                  Force 'agy acp' backend even in -p mode\n"
        << "  -r, --resume <session_id>      Resume a previous session by ID\n"
        << "  -c, --continue                 Continue the most recent session\n"
        << "      --model <id>               Override model slug\n"
        << "      --effort <level>           Reasoning effort (low|medium|high|xhigh|max)\n"
        << "      --mode <mode>              Execution mode (default|accept-edits|auto|plan)\n"
        << "      --agent <name>             Select agent name\n"
        << "      --sandbox                  Enable terminal sandbox\n"
        << "      --add-dir <path>           Add extra workspace directory (repeatable)\n"
        << "      --dangerously-skip-permissions  Auto-approve tool permissions\n"
        << "      --disable-telemetry        Disable telemetry in 'agy acp'\n"
        << "      --disable-slash-commands   Disable slash command expansion in print mode\n"
        << "      --process-per-session      Serve each ACP session from an isolated worker\n"
        << "      --project <id>             Project ID or name for this session\n"
        << "      --new-project              Create a new project for this session\n"
        << "      --remote-control           Create a remote connection on startup\n"
        << "      --remote-agent <project>   Run conversations with remote agents\n"
        << "      --settings <json|path>     Session-only settings object or file (print mode)\n"
        << "      --json-schema <schema>     JSON schema string or path for structured output (print mode)\n"
        << "      --print-timeout <dur>      Print-mode limit (e.g. 30s, 2m; 0 = wait forever)\n"
        << "      --log-file <path>          Override the Antigravity CLI log file path\n"
        << "      --agy-bin <path>           Override 'agy' binary path (default: agy)\n"
        << "      --dump-events <path>       Record raw JSON frames to .jsonl file\n"
        << "      --replay <path>            Replay recorded .jsonl event stream offline\n"
        << "      --replay-speed <float>     Replay speed (0 = instant, 1.0 = real-time)\n"
        << "      --replay-tui               Replay through the full-screen TUI (testing)\n"
        << "      --inline                   Force scrollback-native output (no alt screen)\n"
        << "      --cols <int>               Override terminal width in columns\n"
        << "      --no-color                 Disable ANSI escape sequences and colors\n"
        << "      --version                  Print version and exit\n"
        << "  -h, --help                     Show this help message and exit\n";
}

bool is_valid_effort(std::string_view e) noexcept {
    return e == "low" || e == "medium" || e == "high" || e == "xhigh" || e == "max";
}

bool is_valid_mode(std::string_view m) noexcept {
    return m == "default" || m == "accept-edits" || m == "auto" || m == "plan";
}

/// Parse a Go-style duration ("45s", "2m", "1h", "500ms") into whole seconds.
bool parse_duration_seconds(std::string_view text, int& out) noexcept {
    if (text.empty()) {
        return false;
    }
    std::size_t unit_pos = 0;
    while (unit_pos < text.size() &&
           std::isdigit(static_cast<unsigned char>(text[unit_pos])) != 0) {
        ++unit_pos;
    }
    if (unit_pos == 0) {
        return false;
    }
    long long value = 0;
    for (std::size_t i = 0; i < unit_pos; ++i) {
        value = value * 10 + (text[i] - '0');
        if (value > 86400LL * 7) {
            return false;
        }
    }
    const std::string_view unit = text.substr(unit_pos);
    if (unit.empty() || unit == "s" || unit == "sec" || unit == "secs") {
        out = static_cast<int>(value);
        return true;
    }
    if (unit == "ms") {
        out = static_cast<int>((value + 999) / 1000);
        return true;
    }
    if (unit == "m" || unit == "min" || unit == "mins") {
        if (value > 10080LL) {
            return false;
        }
        out = static_cast<int>(value * 60);
        return true;
    }
    if (unit == "h" || unit == "hr" || unit == "hrs") {
        if (value > 168LL) {
            return false;
        }
        out = static_cast<int>(value * 3600);
        return true;
    }
    return false;
}

}  // namespace

int main(int argc, char** argv) {
    agy::app::AppOptions opts;
    std::error_code ec;
    opts.cwd = std::filesystem::canonical(std::filesystem::current_path(ec), ec).string();
    if (opts.cwd.empty()) {
        opts.cwd = "/";
    }

    auto require_value = [&](int& i, std::string_view flag) -> const char* {
        if (i + 1 >= argc) {
            std::cerr << "agy-lite: option '" << flag << "' requires an argument\n";
            return nullptr;
        }
        return argv[++i];
    };

    bool end_of_options = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (!end_of_options && arg == "--") {
            end_of_options = true;
            continue;
        }
        if (end_of_options) {
            if (!opts.print_mode) {
                opts.print_mode = true;
                opts.initial_prompt = std::string(arg);
            }
            continue;
        }
        if (arg == "-h" || arg == "--help") {
            print_help();
            return 0;
        }
        if (arg == "--version") {
            std::cout << "agy-lite " << kVersionStr;
            if (!kGitSha.empty()) {
                std::cout << " (" << kGitSha << ")";
            }
            std::cout << '\n';
            return 0;
        }
        if (arg == "-p" || arg == "--print" || arg == "--prompt") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            opts.print_mode = true;
            opts.prompt_interactive = false;
            opts.initial_prompt = val;
        } else if (arg == "-i" || arg == "--prompt-interactive") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            opts.print_mode = false;
            opts.prompt_interactive = true;
            opts.initial_prompt = val;
        } else if (arg == "--use-acp") {
            opts.use_acp = true;
        } else if (arg == "--resume" || arg == "-r" || arg == "--conversation") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            opts.resume_session_id = val;
        } else if (arg == "-c" || arg == "--continue") {
            opts.continue_latest = true;
        } else if (arg == "--model") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            opts.model = val;
        } else if (arg == "--effort") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            if (!is_valid_effort(val)) {
                std::cerr << "agy-lite: invalid --effort '" << val
                          << "' (expected low|medium|high|xhigh|max)\n";
                return 1;
            }
            opts.effort = val;
        } else if (arg == "--mode") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            if (!is_valid_mode(val)) {
                std::cerr << "agy-lite: invalid --mode '" << val
                          << "' (expected default|accept-edits|auto|plan)\n";
                return 1;
            }
            opts.mode = val;
        } else if (arg == "--agent") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            opts.agent = val;
        } else if (arg == "--sandbox") {
            opts.sandbox = true;
        } else if (arg == "--add-dir") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            opts.add_dirs.emplace_back(val);
        } else if (arg == "--dangerously-skip-permissions") {
            opts.dangerously_skip_permissions = true;
        } else if (arg == "--disable-telemetry") {
            opts.disable_telemetry = true;
        } else if (arg == "--disable-slash-commands") {
            opts.disable_slash_commands = true;
        } else if (arg == "--process-per-session") {
            opts.process_per_session = true;
        } else if (arg == "--project") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            opts.project = val;
        } else if (arg == "--new-project") {
            opts.new_project = true;
        } else if (arg == "--remote-control") {
            opts.remote_control = true;
        } else if (arg == "--remote-agent") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            opts.remote_agent = val;
        } else if (arg == "--settings") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            opts.settings_json = val;
        } else if (arg == "--json-schema") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            opts.json_schema = val;
        } else if (arg == "--log-file") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            opts.log_file = val;
        } else if (arg == "--print-timeout") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            int seconds = 0;
            if (!parse_duration_seconds(val, seconds)) {
                std::cerr << "agy-lite: invalid --print-timeout '" << val
                          << "' (examples: 30s, 2m, 0)\n";
                return 1;
            }
            opts.print_timeout_sec = seconds;
        } else if (arg == "--agy-bin") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            opts.agy_bin = val;
        } else if (arg == "--dump-events") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            opts.dump_events_path = val;
        } else if (arg == "--replay") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            opts.replay_path = val;
        } else if (arg == "--replay-speed") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            const std::string s(val);
            if (s.empty() || std::isspace(static_cast<unsigned char>(s.front())) != 0) {
                std::cerr << "agy-lite: invalid --replay-speed '" << val << "'\n";
                return 1;
            }
            try {
                std::size_t idx = 0;
                const double spd = std::stod(s, &idx);
                if (idx != s.size() || !std::isfinite(spd) || spd < 0.0) {
                    std::cerr << "agy-lite: invalid --replay-speed '" << val << "'\n";
                    return 1;
                }
                opts.replay_speed = spd;
            } catch (...) {
                std::cerr << "agy-lite: invalid --replay-speed '" << val << "'\n";
                return 1;
            }
        } else if (arg == "--replay-tui") {
            opts.replay_tui = true;
        } else if (arg == "--inline") {
            opts.inline_mode = true;
        } else if (arg == "--cols") {
            const char* val = require_value(i, arg);
            if (val == nullptr) return 1;
            const std::string s(val);
            if (s.empty() || std::isspace(static_cast<unsigned char>(s.front())) != 0) {
                std::cerr << "agy-lite: invalid --cols '" << val << "'\n";
                return 1;
            }
            try {
                std::size_t idx = 0;
                const long cols = std::stol(s, &idx, 10);
                if (idx != s.size() || cols <= 0 || cols > 10000) {
                    std::cerr << "agy-lite: invalid --cols '" << val << "'\n";
                    return 1;
                }
                opts.cols_override = static_cast<std::size_t>(cols);
            } catch (...) {
                std::cerr << "agy-lite: invalid --cols '" << val << "'\n";
                return 1;
            }
        } else if (arg == "--no-color") {
            opts.no_color_flag = true;
        } else {
            std::cerr << "agy-lite: unknown option '" << arg << "'\n";
            return 1;
        }
    }

    opts.config = agy::config::load_config_from_file(agy::config::default_config_path());
    agy::config::apply_environment_overrides(
        opts.config,
        std::getenv("NO_COLOR"),
        std::getenv("TERM"),
        ::isatty(STDOUT_FILENO) == 1);

    const bool use_acp_backend =
        opts.replay_path.empty() && (!opts.print_mode || opts.use_acp);

    if (use_acp_backend) {
        std::string preflight_err;
        if (!agy::transport::run_acp_preflight(opts.agy_bin, preflight_err, 5000)) {
            std::cerr << "agy-lite: " << preflight_err << '\n';
            return 3;
        }
    }

    const bool stdout_tty = (::isatty(STDOUT_FILENO) == 1);
    const bool stdin_tty = (::isatty(STDIN_FILENO) == 1);
    const bool tui_mode =
        opts.replay_tui ||
        (!opts.print_mode && opts.replay_path.empty() && !opts.inline_mode &&
         stdout_tty && stdin_tty && !opts.config.no_color);
    if (tui_mode) {
        agy::app::TuiApp app(std::move(opts));
        return app.run();
    }

    agy::app::Repl repl(std::move(opts));
    return repl.run();
}
