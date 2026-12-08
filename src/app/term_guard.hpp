#pragma once

#include <termios.h>

#include <cstddef>

#include "unique_fd.hpp"

namespace agy::app {

/// RAII termios raw-mode guard that guarantees terminal restoration on any exit path.
class RawTermGuard {
public:
    explicit RawTermGuard(int fd);
    ~RawTermGuard();

    RawTermGuard(const RawTermGuard&) = delete;
    RawTermGuard& operator=(const RawTermGuard&) = delete;
    RawTermGuard(RawTermGuard&&) = delete;
    RawTermGuard& operator=(RawTermGuard&&) = delete;

    bool is_tty() const noexcept { return is_tty_; }
    bool enable_raw() noexcept;
    void restore() noexcept;

private:
    int fd_{-1};
    bool is_tty_{false};
    bool raw_active_{false};
    struct termios orig_{};
};

struct SignalEvents {
    bool sigint{false};
    bool sigwinch{false};
    bool sigtstp{false};
    bool sigcont{false};
    bool sigterm{false};
};

/// Async-signal-safe self-pipe router for SIGINT and SIGWINCH.
class SignalPipe {
public:
    SignalPipe() = default;
    ~SignalPipe();

    SignalPipe(const SignalPipe&) = delete;
    SignalPipe& operator=(const SignalPipe&) = delete;
    SignalPipe(SignalPipe&&) = delete;
    SignalPipe& operator=(SignalPipe&&) = delete;

    bool install() noexcept;
    void uninstall() noexcept;

    int read_fd() const noexcept { return pipe_.read_fd.get(); }
    SignalEvents drain() noexcept;

private:
    core::PipePair pipe_;
    bool installed_{false};
};

/// Query terminal width via ioctl(TIOCGWINSZ), falling back to COLUMNS or `fallback`.
std::size_t query_terminal_cols(int fd, std::size_t fallback = 80) noexcept;

/// Query terminal rows via ioctl(TIOCGWINSZ), falling back to LINES or `fallback`.
std::size_t query_terminal_rows(int fd, std::size_t fallback = 24) noexcept;

}  // namespace agy::app
