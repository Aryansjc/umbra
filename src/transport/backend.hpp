#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "events.hpp"

namespace agy::transport {

/// Tap for recording raw inbound/outbound JSON frames (--dump-events).
class IEventTap {
public:
    IEventTap() = default;
    virtual ~IEventTap() = default;
    IEventTap(const IEventTap&) = delete;
    IEventTap& operator=(const IEventTap&) = delete;
    IEventTap(IEventTap&&) = delete;
    IEventTap& operator=(IEventTap&&) = delete;
    virtual void record(std::string_view dir, std::string_view raw_json_line) = 0;
};

struct BackendOptions {
    std::string agy_bin{"agy"};
    std::string cwd;
    std::string model;
    std::string effort;
    std::string mode;
    std::string agent;
    std::string resume_session_id;
    bool continue_latest{false};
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
    std::vector<std::string> extra_flags;
    std::string initial_prompt;
    IEventTap* event_tap{nullptr};
};

using EventEmitFn = std::function<void(core::UiEvent)>;
using StderrLineFn = std::function<void(std::string_view)>;

/// Abstract port for communicating with Antigravity (ACP, stream-json, or replay).
class IBackend {
public:
    IBackend() = default;
    virtual ~IBackend() = default;
    IBackend(const IBackend&) = delete;
    IBackend& operator=(const IBackend&) = delete;
    IBackend(IBackend&&) = delete;
    IBackend& operator=(IBackend&&) = delete;

    virtual bool start(std::string& error_out) = 0;
    virtual void stop() = 0;

    virtual bool send_prompt(std::string_view text) = 0;

    /// Send a prompt with structured `@path` resources. Backends without
    /// embedded-context support fall back to plain text.
    virtual bool send_prompt_with_resources(
        std::string_view text,
        const std::vector<core::PromptResource>& resources) {
        (void)resources;
        return send_prompt(text);
    }

    virtual bool cancel_turn() = 0;
    virtual bool send_permission_reply(
        const core::RpcId& rpc_id,
        const std::optional<std::string>& selected_option_id) = 0;

    /// Ask the agent to drop stored credentials (`auth/logout`).
    virtual bool request_auth_logout() { return false; }

    /// Register an extra workspace directory at runtime.
    virtual bool add_directory(std::string_view path) {
        (void)path;
        return false;
    }

    virtual bool set_model(std::string_view model_id) {
        (void)model_id;
        return false;
    }
    virtual bool set_mode(std::string_view mode_id) {
        (void)mode_id;
        return false;
    }
    virtual bool set_effort(std::string_view effort) {
        (void)effort;
        return false;
    }

    /// Ask the backend to emit a `SessionListUpdate`. Backends without
    /// session listing return false.
    virtual bool request_session_list() { return false; }

    virtual std::vector<int> poll_read_fds() const = 0;
    virtual int poll_write_fd() const = 0;
    virtual void on_fd_ready(
        int fd,
        short revents,
        const EventEmitFn& emit,
        const StderrLineFn& on_stderr) = 0;
    virtual void tick(const EventEmitFn& emit) { (void)emit; }
    virtual int poll_timeout_ms() const { return -1; }

    virtual bool is_alive() const = 0;
    virtual std::optional<int> child_pid() const { return std::nullopt; }
};

}  // namespace agy::transport
