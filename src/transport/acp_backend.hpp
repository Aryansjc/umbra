#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "backend.hpp"
#include "events.hpp"

namespace agy::transport {

struct AcpConfigIds {
    std::string model;
    std::string mode;
    std::string effort;
};

/// Discover the ACP session config option ids from a `session/new`/`session/load`
/// result object (or a bare object with a `configOptions` array).
AcpConfigIds discover_acp_config_ids(std::string_view session_result_json);

/// Stateful JSON -> UiEvent normalizer for ACP JSON-RPC 2.0 messages.
class AcpNormalizer {
public:
    AcpNormalizer();
    ~AcpNormalizer();

    AcpNormalizer(AcpNormalizer&&) noexcept;
    AcpNormalizer& operator=(AcpNormalizer&&) noexcept;
    AcpNormalizer(const AcpNormalizer&) = delete;
    AcpNormalizer& operator=(const AcpNormalizer&) = delete;

    void set_active_prompt_id(std::optional<std::int64_t> id) noexcept;
    void set_active_model(std::string model);

    std::vector<core::UiEvent> normalize_line(
        std::string_view json_line,
        std::int64_t elapsed_ms = 0);

    static std::string build_permission_reply_json(
        const core::RpcId& rpc_id,
        const std::optional<std::string>& selected_option_id);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/// ACP (`agy acp`) stdio JSON-RPC 2.0 backend.
class AcpBackend final : public IBackend {
public:
    explicit AcpBackend(BackendOptions options);
    ~AcpBackend() override;

    AcpBackend(const AcpBackend&) = delete;
    AcpBackend& operator=(const AcpBackend&) = delete;
    AcpBackend(AcpBackend&&) = delete;
    AcpBackend& operator=(AcpBackend&&) = delete;

    bool start(std::string& error_out) override;
    void stop() override;

    bool send_prompt(std::string_view text) override;
    bool send_prompt_with_resources(
        std::string_view text,
        const std::vector<core::PromptResource>& resources) override;
    bool cancel_turn() override;
    bool send_permission_reply(
        const core::RpcId& rpc_id,
        const std::optional<std::string>& selected_option_id) override;

    bool request_auth_logout() override;
    bool add_directory(std::string_view path) override;

    bool set_model(std::string_view model_id) override;
    bool set_mode(std::string_view mode_id) override;
    bool set_effort(std::string_view effort) override;
    bool request_session_list() override;

    std::vector<int> poll_read_fds() const override;
    int poll_write_fd() const override;
    void on_fd_ready(
        int fd,
        short revents,
        const EventEmitFn& emit,
        const StderrLineFn& on_stderr) override;
    void tick(const EventEmitFn& emit) override;

    bool is_alive() const override;
    std::optional<int> child_pid() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace agy::transport
