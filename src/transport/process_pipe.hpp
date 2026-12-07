#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "unique_fd.hpp"

namespace agy::transport {

struct SpawnOptions {
    std::string executable;
    std::vector<std::string> args;
    std::string cwd;
};

struct ExitStatus {
    bool exited{false};
    int exit_code{0};
    int signal_num{0};
};

struct CommandCaptureResult {
    bool spawned{false};
    bool timed_out{false};
    int exit_code{-1};
    int signal_num{0};
    std::string stdout_data;
    std::string stderr_data;
    std::string error;
};

/// POSIX subprocess wrapper with 3 CLOEXEC/non-blocking pipes and safe shutdown.
class ProcessPipe {
public:
    ProcessPipe() = default;
    ~ProcessPipe();

    ProcessPipe(const ProcessPipe&) = delete;
    ProcessPipe& operator=(const ProcessPipe&) = delete;
    ProcessPipe(ProcessPipe&&) = delete;
    ProcessPipe& operator=(ProcessPipe&&) = delete;

    bool spawn(const SpawnOptions& opts, std::string& error_out);

    bool queue_write(std::string_view data);
    bool flush_writes();
    bool has_pending_writes() const noexcept;
    void close_stdin() noexcept;

    ssize_t read_stdout(char* buf, std::size_t cap, bool& eof_out);
    ssize_t read_stderr(char* buf, std::size_t cap, bool& eof_out);
    void close_stdout() noexcept;
    void close_stderr() noexcept;

    int stdin_fd() const noexcept { return stdin_fd_.get(); }
    int stdout_fd() const noexcept { return stdout_fd_.get(); }
    int stderr_fd() const noexcept { return stderr_fd_.get(); }

    std::optional<int> pid() const noexcept;
    bool is_running();
    ExitStatus last_exit_status() const noexcept { return exit_status_; }

    ExitStatus terminate(int term_timeout_ms = 1000, int kill_timeout_ms = 500);

private:
    int pid_{-1};
    core::UniqueFd stdin_fd_;
    core::UniqueFd stdout_fd_;
    core::UniqueFd stderr_fd_;
    std::string write_buffer_;
    std::size_t write_offset_{0};
    ExitStatus exit_status_{};
};

/// Run a short-lived command (e.g. `agy acp --help`) with bounded timeout and capture.
CommandCaptureResult run_command_capture(const SpawnOptions& opts, int timeout_ms);

/// Preflight readiness check: runs `<agy_bin> acp --help` with a 5-second timeout.
bool run_acp_preflight(const std::string& agy_bin, std::string& error_out, int timeout_ms = 5000);

}  // namespace agy::transport
