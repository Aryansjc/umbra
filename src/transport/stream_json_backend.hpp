#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "backend.hpp"
#include "events.hpp"

namespace agy::transport {

/// Stateful NDJSON -> UiEvent normalizer for `agy -p --output-format stream-json`.
class StreamJsonNormalizer {
public:
    StreamJsonNormalizer();
    ~StreamJsonNormalizer();

    StreamJsonNormalizer(StreamJsonNormalizer&&) noexcept;
    StreamJsonNormalizer& operator=(StreamJsonNormalizer&&) noexcept;
    StreamJsonNormalizer(const StreamJsonNormalizer&) = delete;
    StreamJsonNormalizer& operator=(const StreamJsonNormalizer&) = delete;

    std::vector<core::UiEvent> normalize_line(std::string_view json_line);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/// One-shot `agy -p "<prompt>" --output-format stream-json` backend.
class StreamJsonBackend final : public IBackend {
public:
    explicit StreamJsonBackend(BackendOptions options);
    ~StreamJsonBackend() override;

    StreamJsonBackend(const StreamJsonBackend&) = delete;
    StreamJsonBackend& operator=(const StreamJsonBackend&) = delete;
    StreamJsonBackend(StreamJsonBackend&&) = delete;
    StreamJsonBackend& operator=(StreamJsonBackend&&) = delete;

    bool start(std::string& error_out) override;
    void stop() override;

    bool send_prompt(std::string_view text) override;
    bool cancel_turn() override;
    bool send_permission_reply(
        const core::RpcId& rpc_id,
        const std::optional<std::string>& selected_option_id) override;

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
