#include "term_guard.hpp"

#include <sys/ioctl.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdlib>

namespace agy::app {

namespace {

// POSIX signal handlers accept only (int signo); module-local async-signal-safe state is required.
volatile sig_atomic_t g_signal_write_fd = -1;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
struct sigaction g_prev_sigint{};              // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
struct sigaction g_prev_sigwinch{};            // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
struct sigaction g_prev_sigtstp{};             // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
struct sigaction g_prev_sigcont{};             // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
struct sigaction g_prev_sigterm{};             // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

extern "C" void agy_signal_handler(int signo) noexcept {
    const int saved_errno = errno;
    const int fd = g_signal_write_fd;
    if (fd >= 0) {
        char ch = 'W';
        switch (signo) {
            case SIGINT: ch = 'I'; break;
            case SIGWINCH: ch = 'W'; break;
            case SIGTSTP: ch = 'T'; break;
            case SIGCONT: ch = 'C'; break;
            case SIGTERM:
            case SIGHUP: ch = 'X'; break;
            default: break;
        }
        const ssize_t ignored = ::write(fd, &ch, 1);
        (void)ignored;
    }
    errno = saved_errno;
}

}  // namespace

RawTermGuard::RawTermGuard(int fd) : fd_(fd), is_tty_(fd >= 0 && ::isatty(fd) == 1) {
    if (is_tty_) {
        if (::tcgetattr(fd_, &orig_) != 0) {
            is_tty_ = false;
        }
    }
}

RawTermGuard::~RawTermGuard() {
    restore();
}

bool RawTermGuard::enable_raw() noexcept {
    if (!is_tty_) {
        return false;
    }
    if (raw_active_) {
        return true;
    }
    struct termios raw = orig_;
    raw.c_iflag &= ~static_cast<tcflag_t>(ICRNL | IXON | ISTRIP | INPCK | BRKINT);
    raw.c_lflag &= ~static_cast<tcflag_t>(ECHO | ICANON | IEXTEN);
    // Keep ISIG enabled so Ctrl+C raises SIGINT through SignalPipe.
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    if (::tcsetattr(fd_, TCSANOW, &raw) != 0) {
        return false;
    }
    raw_active_ = true;
    return true;
}

void RawTermGuard::restore() noexcept {
    if (is_tty_ && raw_active_) {
        ::tcsetattr(fd_, TCSANOW, &orig_);
        raw_active_ = false;
    }
}

SignalPipe::~SignalPipe() {
    uninstall();
}

bool SignalPipe::install() noexcept {
    if (installed_) {
        return true;
    }
    if (!core::make_cloexec_pipe(pipe_)) {
        return false;
    }
    if (!core::set_nonblocking(pipe_.read_fd.get()) ||
        !core::set_nonblocking(pipe_.write_fd.get())) {
        pipe_.read_fd.reset();
        pipe_.write_fd.reset();
        return false;
    }

    g_signal_write_fd = pipe_.write_fd.get();

    struct sigaction sa_int{};
    sa_int.sa_handler = agy_signal_handler;
    sigemptyset(&sa_int.sa_mask);
    sa_int.sa_flags = 0;
    ::sigaction(SIGINT, &sa_int, &g_prev_sigint);

    struct sigaction sa_winch{};
    sa_winch.sa_handler = agy_signal_handler;
    sigemptyset(&sa_winch.sa_mask);
    sa_winch.sa_flags = SA_RESTART;
    ::sigaction(SIGWINCH, &sa_winch, &g_prev_sigwinch);

    struct sigaction sa_tstp{};
    sa_tstp.sa_handler = agy_signal_handler;
    sigemptyset(&sa_tstp.sa_mask);
    sa_tstp.sa_flags = SA_RESTART;
    ::sigaction(SIGTSTP, &sa_tstp, &g_prev_sigtstp);

    struct sigaction sa_cont{};
    sa_cont.sa_handler = agy_signal_handler;
    sigemptyset(&sa_cont.sa_mask);
    sa_cont.sa_flags = SA_RESTART;
    ::sigaction(SIGCONT, &sa_cont, &g_prev_sigcont);

    struct sigaction sa_term{};
    sa_term.sa_handler = agy_signal_handler;
    sigemptyset(&sa_term.sa_mask);
    sa_term.sa_flags = SA_RESTART;
    ::sigaction(SIGTERM, &sa_term, &g_prev_sigterm);
    ::sigaction(SIGHUP, &sa_term, nullptr);

    installed_ = true;
    return true;
}

void SignalPipe::uninstall() noexcept {
    if (!installed_) {
        return;
    }
    ::sigaction(SIGINT, &g_prev_sigint, nullptr);
    ::sigaction(SIGWINCH, &g_prev_sigwinch, nullptr);
    ::sigaction(SIGTSTP, &g_prev_sigtstp, nullptr);
    ::sigaction(SIGCONT, &g_prev_sigcont, nullptr);
    ::sigaction(SIGTERM, &g_prev_sigterm, nullptr);
    ::signal(SIGHUP, SIG_DFL);
    g_signal_write_fd = -1;
    pipe_.read_fd.reset();
    pipe_.write_fd.reset();
    installed_ = false;
}

SignalEvents SignalPipe::drain() noexcept {
    SignalEvents ev;
    if (!pipe_.read_fd) {
        return ev;
    }
    std::array<char, 64> buf{};
    while (true) {
        const ssize_t n = ::read(pipe_.read_fd.get(), buf.data(), buf.size());
        if (n > 0) {
            for (ssize_t i = 0; i < n; ++i) {
                const char ch = buf.at(static_cast<std::size_t>(i));
                if (ch == 'I') {
                    ev.sigint = true;
                } else if (ch == 'W') {
                    ev.sigwinch = true;
                } else if (ch == 'T') {
                    ev.sigtstp = true;
                } else if (ch == 'C') {
                    ev.sigcont = true;
                } else if (ch == 'X') {
                    ev.sigterm = true;
                }
            }
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
    return ev;
}

std::size_t query_terminal_cols(int fd, std::size_t fallback) noexcept {
    struct winsize ws{};
    if (fd >= 0 && ::ioctl(fd, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) {
        return static_cast<std::size_t>(ws.ws_col);
    }
    const char* cols_env = std::getenv("COLUMNS");
    if (cols_env != nullptr && cols_env[0] != '\0') {
        char* end = nullptr;
        const long parsed = std::strtol(cols_env, &end, 10);
        if (end != cols_env && parsed > 0 && parsed <= 10000) {
            return static_cast<std::size_t>(parsed);
        }
    }
    return fallback;
}

std::size_t query_terminal_rows(int fd, std::size_t fallback) noexcept {
    struct winsize ws{};
    if (fd >= 0 && ::ioctl(fd, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0) {
        return static_cast<std::size_t>(ws.ws_row);
    }
    const char* rows_env = std::getenv("LINES");
    if (rows_env != nullptr && rows_env[0] != '\0') {
        char* end = nullptr;
        const long parsed = std::strtol(rows_env, &end, 10);
        if (end != rows_env && parsed > 0 && parsed <= 10000) {
            return static_cast<std::size_t>(parsed);
        }
    }
    return fallback;
}

}  // namespace agy::app
