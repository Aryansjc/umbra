#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "backend.hpp"

namespace agy::transport {

/// Writes inbound/outbound JSON frames to a .jsonl capture file (--dump-events).
class FileEventTap final : public IEventTap {
public:
    explicit FileEventTap(const std::string& path);
    ~FileEventTap() override;

    FileEventTap(const FileEventTap&) = delete;
    FileEventTap& operator=(const FileEventTap&) = delete;
    FileEventTap(FileEventTap&&) = delete;
    FileEventTap& operator=(FileEventTap&&) = delete;

    bool is_open() const noexcept;
    const std::string& error() const noexcept;
    void record(std::string_view dir, std::string_view raw_json_line) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/// Offline .jsonl event-stream replayer (--replay <path> --replay-speed <float>).
class ReplayBackend final : public IBackend {
public:
    explicit ReplayBackend(std::string path, double speed = 0.0);
    ~ReplayBackend() override;

    ReplayBackend(const ReplayBackend&) = delete;
    ReplayBackend& operator=(const ReplayBackend&) = delete;
    ReplayBackend(ReplayBackend&&) = delete;
    ReplayBackend& operator=(ReplayBackend&&) = delete;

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
    int poll_timeout_ms() const override;

    bool is_alive() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace agy::transport
