#include "process_pipe.hpp"

#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <mutex>
#include <vector>

namespace agy::transport {

namespace {

void ensure_sigpipe_ignored() noexcept {
    static std::once_flag once;
    std::call_once(once, []() noexcept {
        struct sigaction sa{};
        sa.sa_handler = SIG_IGN;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;
        ::sigaction(SIGPIPE, &sa, nullptr);
    });
}

int dup2_retry(int oldfd, int newfd) noexcept {
    while (true) {
        const int rc = ::dup2(oldfd, newfd);
        if (rc < 0 && errno == EINTR) {
            continue;
        }
        return rc;
    }
}

ssize_t read_nonblock(core::UniqueFd& fd, char* buf, std::size_t cap, bool& eof_out) {
    eof_out = false;
    if (!fd) {
        eof_out = true;
        return 0;
    }
    while (true) {
        const ssize_t n = ::read(fd.get(), buf, cap);
        if (n > 0) {
            return n;
        }
        if (n == 0) {
            eof_out = true;
            return 0;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return -1;
        }
        eof_out = true;
        return -1;
    }
}

void record_wait_status(int status, ExitStatus& out) noexcept {
    out.exited = true;
    if (WIFEXITED(status)) {
        out.exit_code = WEXITSTATUS(status);
        out.signal_num = 0;
    } else if (WIFSIGNALED(status)) {
        out.signal_num = WTERMSIG(status);
        out.exit_code = 128 + out.signal_num;
    } else {
        out.exit_code = 1;
        out.signal_num = 0;
    }
}

}  // namespace

ProcessPipe::~ProcessPipe() {
    terminate(200, 100);
}

bool ProcessPipe::spawn(const SpawnOptions& opts, std::string& error_out) {
    if (pid_ > 0) {
        error_out = "Process already running";
        return false;
    }
    ensure_sigpipe_ignored();

    core::PipePair stdin_pipe;
    core::PipePair stdout_pipe;
    core::PipePair stderr_pipe;
    if (!core::make_cloexec_pipe(stdin_pipe) ||
        !core::make_cloexec_pipe(stdout_pipe) ||
        !core::make_cloexec_pipe(stderr_pipe)) {
        error_out = std::string("pipe2 failed: ") + std::strerror(errno);
        return false;
    }

    // Prepare argv outside fork() so child executes zero heap allocations.
    std::vector<std::string> argv_storage;
    argv_storage.reserve(1 + opts.args.size());
    argv_storage.push_back(opts.executable);
    for (const auto& a : opts.args) {
        argv_storage.push_back(a);
    }
    std::vector<char*> argv_ptrs;
    argv_ptrs.reserve(argv_storage.size() + 1);
    for (auto& s : argv_storage) {
        argv_ptrs.push_back(s.data());
    }
    argv_ptrs.push_back(nullptr);

    const char* cwd_cstr = opts.cwd.empty() ? nullptr : opts.cwd.c_str();

    const pid_t child = ::fork();
    if (child < 0) {
        error_out = std::string("fork failed: ") + std::strerror(errno);
        return false;
    }

    if (child == 0) {
        if (cwd_cstr != nullptr) {
            if (::chdir(cwd_cstr) != 0) {
                ::_exit(127);
            }
        }
        // Move target descriptors safely above STDERR_FILENO so dup2 never clobbers an
        // incoming descriptor or leaves FD_CLOEXEC set when oldfd == newfd.
        auto move_above_stdio = [](int fd) noexcept -> int {
            if (fd < 0) return -1;
            if (fd > STDERR_FILENO) return fd;
            int nfd = -1;
            while (true) {
                nfd = ::fcntl(fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
                if (nfd >= 0 || errno != EINTR) break;
            }
            ::close(fd);
            return nfd;
        };
        const int child_in = move_above_stdio(stdin_pipe.read_fd.release());
        const int child_out = move_above_stdio(stdout_pipe.write_fd.release());
        const int child_err = move_above_stdio(stderr_pipe.write_fd.release());
        const std::array<int, 3> parent_ends = {
            stdin_pipe.write_fd.release(),
            stdout_pipe.read_fd.release(),
            stderr_pipe.read_fd.release(),
        };
        for (int pfd : parent_ends) {
            if (pfd > STDERR_FILENO) {
                ::close(pfd);
            }
        }
        if (child_in < 0 || child_out < 0 || child_err < 0 ||
            dup2_retry(child_in, STDIN_FILENO) < 0 ||
            dup2_retry(child_out, STDOUT_FILENO) < 0 ||
            dup2_retry(child_err, STDERR_FILENO) < 0) {
            ::_exit(127);
        }
        ::close(child_in);
        ::close(child_out);
        ::close(child_err);

        sigset_t empty_mask;
        sigemptyset(&empty_mask);
        ::sigprocmask(SIG_SETMASK, &empty_mask, nullptr);

        struct sigaction sa_dfl{};
        sa_dfl.sa_handler = SIG_DFL;
        sigemptyset(&sa_dfl.sa_mask);
        ::sigaction(SIGPIPE, &sa_dfl, nullptr);
        ::sigaction(SIGINT, &sa_dfl, nullptr);
        ::sigaction(SIGWINCH, &sa_dfl, nullptr);

        ::execvp(argv_ptrs[0], argv_ptrs.data());
        ::_exit(127);
    }

    // Parent process
    stdin_pipe.read_fd.reset();
    stdout_pipe.write_fd.reset();
    stderr_pipe.write_fd.reset();

    if (!core::set_nonblocking(stdin_pipe.write_fd.get()) ||
        !core::set_nonblocking(stdout_pipe.read_fd.get()) ||
        !core::set_nonblocking(stderr_pipe.read_fd.get())) {
        error_out = std::string("fcntl(O_NONBLOCK) failed: ") + std::strerror(errno);
        ::kill(child, SIGKILL);
        int st = 0;
        while (::waitpid(child, &st, 0) < 0 && errno == EINTR) {
        }
        return false;
    }

    pid_ = child;
    stdin_fd_ = std::move(stdin_pipe.write_fd);
    stdout_fd_ = std::move(stdout_pipe.read_fd);
    stderr_fd_ = std::move(stderr_pipe.read_fd);
    write_buffer_.clear();
    write_offset_ = 0;
    exit_status_ = ExitStatus{};
    return true;
}

bool ProcessPipe::queue_write(std::string_view data) {
    if (!stdin_fd_) {
        return false;
    }
    write_buffer_.append(data);
    return flush_writes();
}

bool ProcessPipe::flush_writes() {
    if (!stdin_fd_) {
        return false;
    }
    while (write_offset_ < write_buffer_.size()) {
        const char* ptr = write_buffer_.data() + write_offset_;
        const std::size_t rem = write_buffer_.size() - write_offset_;
        const ssize_t n = ::write(stdin_fd_.get(), ptr, rem);
        if (n > 0) {
            write_offset_ += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return true;
        }
        close_stdin();
        return false;
    }
    write_buffer_.clear();
    write_offset_ = 0;
    return true;
}

bool ProcessPipe::has_pending_writes() const noexcept {
    return stdin_fd_ && write_offset_ < write_buffer_.size();
}

void ProcessPipe::close_stdin() noexcept {
    write_buffer_.clear();
    write_offset_ = 0;
    stdin_fd_.reset();
}

ssize_t ProcessPipe::read_stdout(char* buf, std::size_t cap, bool& eof_out) {
    return read_nonblock(stdout_fd_, buf, cap, eof_out);
}

ssize_t ProcessPipe::read_stderr(char* buf, std::size_t cap, bool& eof_out) {
    return read_nonblock(stderr_fd_, buf, cap, eof_out);
}

void ProcessPipe::close_stdout() noexcept {
    stdout_fd_.reset();
}

void ProcessPipe::close_stderr() noexcept {
    stderr_fd_.reset();
}

std::optional<int> ProcessPipe::pid() const noexcept {
    if (pid_ <= 0) {
        return std::nullopt;
    }
    return pid_;
}

bool ProcessPipe::is_running() {
    if (pid_ <= 0) {
        return false;
    }
    int status = 0;
    while (true) {
        const pid_t rc = ::waitpid(pid_, &status, WNOHANG);
        if (rc == 0) {
            return true;
        }
        if (rc == pid_) {
            record_wait_status(status, exit_status_);
            pid_ = -1;
            return false;
        }
        if (errno == EINTR) {
            continue;
        }
        pid_ = -1;
        return false;
    }
}

ExitStatus ProcessPipe::terminate(int term_timeout_ms, int kill_timeout_ms) {
    close_stdin();

    auto wait_bounded = [&](int timeout_ms) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, timeout_ms));
        while (is_running()) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                return false;
            }
            const int rem = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());

            std::vector<struct pollfd> pfds;
            if (stdout_fd_) {
                pfds.push_back({stdout_fd_.get(), POLLIN, 0});
            }
            if (stderr_fd_) {
                pfds.push_back({stderr_fd_.get(), POLLIN, 0});
            }
            const int step_ms = std::min(rem, 15);
            if (!pfds.empty()) {
                const int rc = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), step_ms);
                if (rc > 0) {
                    std::array<char, 4096> sink{};
                    for (const auto& p : pfds) {
                        if (p.fd == stdout_fd_.get()) {
                            bool eof = false;
                            while (read_stdout(sink.data(), sink.size(), eof) > 0) {}
                            if (eof) close_stdout();
                        } else if (p.fd == stderr_fd_.get()) {
                            bool eof = false;
                            while (read_stderr(sink.data(), sink.size(), eof) > 0) {}
                            if (eof) close_stderr();
                        }
                    }
                }
            } else {
                ::poll(nullptr, 0, step_ms);
            }
        }
        return true;
    };

    if (pid_ > 0 && !wait_bounded(term_timeout_ms)) {
        ::kill(pid_, SIGTERM);
        if (!wait_bounded(kill_timeout_ms)) {
            ::kill(pid_, SIGKILL);
            int status = 0;
            while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
            }
            record_wait_status(status, exit_status_);
            pid_ = -1;
        }
    }

    close_stdout();
    close_stderr();
    return exit_status_;
}

CommandCaptureResult run_command_capture(const SpawnOptions& opts, int timeout_ms) {
    CommandCaptureResult res;
    ProcessPipe proc;
    if (!proc.spawn(opts, res.error)) {
        return res;
    }
    res.spawned = true;
    proc.close_stdin();

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(1, timeout_ms));
    std::array<char, 4096> buf{};

    while (proc.stdout_fd() >= 0 || proc.stderr_fd() >= 0) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            res.timed_out = true;
            break;
        }
        const int rem = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());

        std::vector<struct pollfd> pfds;
        if (proc.stdout_fd() >= 0) {
            pfds.push_back({proc.stdout_fd(), POLLIN, 0});
        }
        if (proc.stderr_fd() >= 0) {
            pfds.push_back({proc.stderr_fd(), POLLIN, 0});
        }
        if (pfds.empty()) {
            break;
        }
        const int rc = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), rem);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (rc == 0) {
            res.timed_out = true;
            break;
        }
        for (const auto& p : pfds) {
            if (p.revents == 0) {
                continue;
            }
            if (p.fd == proc.stdout_fd()) {
                bool eof = false;
                while (true) {
                    const ssize_t n = proc.read_stdout(buf.data(), buf.size(), eof);
                    if (n > 0) {
                        res.stdout_data.append(buf.data(), static_cast<std::size_t>(n));
                    } else {
                        break;
                    }
                }
                if (eof) {
                    proc.close_stdout();
                }
            } else if (p.fd == proc.stderr_fd()) {
                bool eof = false;
                while (true) {
                    const ssize_t n = proc.read_stderr(buf.data(), buf.size(), eof);
                    if (n > 0) {
                        res.stderr_data.append(buf.data(), static_cast<std::size_t>(n));
                    } else {
                        break;
                    }
                }
                if (eof) {
                    proc.close_stderr();
                }
            }
        }
    }

    const ExitStatus st = res.timed_out ? proc.terminate(0, 100) : proc.terminate(500, 100);
    res.exit_code = st.exit_code;
    res.signal_num = st.signal_num;
    if (res.timed_out) {
        res.error = "Command timed out";
    }
    return res;
}

bool run_acp_preflight(const std::string& agy_bin, std::string& error_out, int timeout_ms) {
    SpawnOptions opts;
    opts.executable = agy_bin;
    opts.args = {"acp", "--help"};
    const CommandCaptureResult res = run_command_capture(opts, timeout_ms);
    if (!res.spawned) {
        error_out = "Failed to launch '" + agy_bin + "': " + res.error +
                    ". Verify Antigravity CLI ('agy') is installed and on PATH.";
        return false;
    }
    if (res.timed_out) {
        error_out = "'" + agy_bin + " acp --help' timed out after " +
                    std::to_string(timeout_ms) + " ms.";
        return false;
    }
    if (res.signal_num != 0 || res.exit_code != 0) {
        if (res.exit_code == 127 && res.stderr_data.empty()) {
            error_out = "Executable '" + agy_bin + "' not found or failed to launch. "
                        "Verify Antigravity CLI ('agy') is installed and on PATH.";
        } else {
            error_out = "'" + agy_bin + " acp --help' failed (exit " +
                        std::to_string(res.exit_code) +
                        "). Upgrade Antigravity CLI to a version that supports 'agy acp'.";
        }
        if (!res.stderr_data.empty()) {
            error_out += "\nDetails: " + res.stderr_data;
        }
        return false;
    }
    return true;
}

}  // namespace agy::transport
