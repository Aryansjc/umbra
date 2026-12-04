#pragma once

#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <utility>

namespace agy::core {

/// Move-only RAII wrapper around a POSIX file descriptor.
class UniqueFd {
public:
    explicit UniqueFd(int fd = -1) noexcept : fd_(fd) {}

    ~UniqueFd() { reset(); }

    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;

    UniqueFd(UniqueFd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}

    UniqueFd& operator=(UniqueFd&& other) noexcept {
        if (this != &other) {
            reset(std::exchange(other.fd_, -1));
        }
        return *this;
    }

    int get() const noexcept { return fd_; }

    explicit operator bool() const noexcept { return fd_ >= 0; }

    int release() noexcept { return std::exchange(fd_, -1); }

    void reset(int new_fd = -1) noexcept {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = new_fd;
    }

private:
    int fd_{-1};
};

struct PipePair {
    UniqueFd read_fd;
    UniqueFd write_fd;
};

/// Create a pipe with FD_CLOEXEC set atomically via pipe2.
inline bool make_cloexec_pipe(PipePair& out) noexcept {
    std::array<int, 2> fds{-1, -1};
    if (::pipe2(fds.data(), O_CLOEXEC) != 0) {
        return false;
    }
    out.read_fd.reset(fds[0]);
    out.write_fd.reset(fds[1]);
    return true;
}

/// Set O_NONBLOCK on a valid file descriptor.
inline bool set_nonblocking(int fd) noexcept {
    if (fd < 0) {
        return false;
    }
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    const auto updated = static_cast<unsigned int>(flags) | static_cast<unsigned int>(O_NONBLOCK);
    return ::fcntl(fd, F_SETFL, static_cast<int>(updated)) == 0;
}

}  // namespace agy::core
