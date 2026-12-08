#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "backend.hpp"
#include "config.hpp"

namespace agy::app {

struct AppOptions {
    config::Config config;
    std::string agy_bin{"agy"};
    std::string cwd;
    std::string initial_prompt;
    bool print_mode{false};
    bool prompt_interactive{false};
    bool use_acp{false};
    bool inline_mode{false};
    bool replay_tui{false};
    std::string resume_session_id;
    bool continue_latest{false};
    std::string model;
    std::string effort;
    std::string mode;
    std::string agent;
    bool sandbox{false};
    std::vector<std::string> add_dirs;
    bool dangerously_skip_permissions{false};
    bool disable_telemetry{false};
    bool disable_slash_commands{false};
    bool process_per_session{false};
    std::string project;
    bool new_project{false};
    bool remote_control{false};
    std::string remote_agent;
    std::string settings_json;
    std::string json_schema;
    std::string log_file;
    int print_timeout_sec{0};
    std::string dump_events_path;
    std::string replay_path;
    double replay_speed{0.0};
    std::optional<std::size_t> cols_override;
    bool no_color_flag{false};
};

/// Main application coordinator running the single poll() event loop.
class Repl {
public:
    explicit Repl(AppOptions opts);
    ~Repl();

    Repl(const Repl&) = delete;
    Repl& operator=(const Repl&) = delete;
    Repl(Repl&&) = delete;
    Repl& operator=(Repl&&) = delete;

    /// Run to completion; returns POSIX exit code (0, 1, 2, 3, or 130).
    int run();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace agy::app
