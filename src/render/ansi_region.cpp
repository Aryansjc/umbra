#include "ansi_region.hpp"

#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>

#include "utf8_width.hpp"

namespace agy::render {

namespace {

void write_all_blocking(int fd, std::string_view data) noexcept {
    if (fd < 0 || data.empty()) {
        return;
    }
    std::size_t off = 0;
    while (off < data.size()) {
        const ssize_t n = ::write(fd, data.data() + off, data.size() - off);
        if (n > 0) {
            off += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd{fd, POLLOUT, 0};
            ::poll(&pfd, 1, 50);
            continue;
        }
        break;
    }
}

}  // namespace

FdOutputSink::FdOutputSink(int fd) noexcept : fd_(fd) {}

FdOutputSink::~FdOutputSink() {
    flush();
}

void FdOutputSink::write(std::string_view bytes) {
    buffer_.append(bytes);
    if (buffer_.size() >= 16384) {
        flush();
    }
}

void FdOutputSink::flush() {
    if (!buffer_.empty()) {
        write_all_blocking(fd_, buffer_);
        buffer_.clear();
    }
}

AnsiRegion::AnsiRegion(IOutputSink& sink, std::size_t term_cols, bool ansi_enabled) noexcept
    : sink_(&sink), term_cols_(std::max<std::size_t>(1, term_cols)), ansi_enabled_(ansi_enabled) {}

void AnsiRegion::set_term_cols(std::size_t cols) noexcept {
    term_cols_ = std::max<std::size_t>(1, cols);
}

void AnsiRegion::set_ansi_enabled(bool enabled) noexcept {
    ansi_enabled_ = enabled;
}

void AnsiRegion::update_transient(std::string_view content) {
    if (!ansi_enabled_) {
        return;
    }
    clear_transient();
    while (!content.empty() && content.back() == '\n') {
        content.remove_suffix(1);
    }
    if (content.empty()) {
        sink_->flush();
        return;
    }
    sink_->write(content);
    active_rows_ = core::wrapped_row_count(content, term_cols_);
    sink_->flush();
}

void AnsiRegion::clear_transient() {
    if (!ansi_enabled_ || active_rows_ == 0) {
        return;
    }
    sink_->write("\r");
    if (active_rows_ > 1) {
        sink_->write("\x1b[");
        sink_->write(std::to_string(active_rows_ - 1));
        sink_->write("A");
    }
    sink_->write("\x1b[J");
    active_rows_ = 0;
}

void AnsiRegion::commit_block(std::string_view finalized_text) {
    clear_transient();
    if (!finalized_text.empty()) {
        sink_->write(finalized_text);
        if (finalized_text.back() != '\n') {
            sink_->write("\n");
        }
    }
    sink_->flush();
}

}  // namespace agy::render
