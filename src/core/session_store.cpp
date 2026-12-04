#include "session_store.hpp"

#include <algorithm>

namespace agy::core {

namespace {

std::size_t utf8_safe_prefix_len(std::string_view s, std::size_t max_bytes) noexcept {
    if (s.size() <= max_bytes) {
        return s.size();
    }
    std::size_t pos = max_bytes;
    // Back up over any UTF-8 continuation bytes (10xxxxxx)
    while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0U) == 0x80U) {
        --pos;
    }
    return pos;
}

}  // namespace

std::size_t SessionStore::add_step(StepKind kind, std::string title, std::string content) {
    constexpr std::string_view kTruncNotice = "\n[truncated at 256 KB]";
    bool truncated = false;
    if (content.size() > kMaxStepBytes) {
        const std::size_t budget = kMaxStepBytes - kTruncNotice.size();
        const std::size_t safe_len = utf8_safe_prefix_len(content, budget);
        content.resize(safe_len);
        content.append(kTruncNotice);
        truncated = true;
    }

    if (steps_.size() >= kMaxSteps) {
        steps_.pop_front();
    }

    const std::size_t id = next_step_id_++;
    steps_.push_back(ArchivedStep{id, kind, std::move(title), std::move(content), truncated});
    return id;
}

std::optional<ArchivedStep> SessionStore::get_step(std::size_t id) const {
    if (steps_.empty() || id < steps_.front().id || id > steps_.back().id) {
        return std::nullopt;
    }
    const std::size_t idx = id - steps_.front().id;
    if (idx >= steps_.size() || steps_[idx].id != id) {
        return std::nullopt;
    }
    return steps_[idx];
}

std::optional<ArchivedStep> SessionStore::latest_step() const {
    if (steps_.empty()) {
        return std::nullopt;
    }
    return steps_.back();
}

std::size_t SessionStore::step_count() const noexcept {
    return steps_.size();
}

void SessionStore::push_stderr_chunk(std::string_view chunk) {
    std::size_t start = 0;
    while (start < chunk.size()) {
        const std::size_t nl = chunk.find('\n', start);
        if (nl == std::string_view::npos) {
            const std::size_t avail = kMaxStderrLineBytes - stderr_partial_.size();
            if (avail > 0) {
                const std::size_t take = std::min(avail, chunk.size() - start);
                stderr_partial_.append(chunk.substr(start, take));
            }
            break;
        }
        const std::string_view seg = chunk.substr(start, nl - start);
        const std::size_t avail = kMaxStderrLineBytes - stderr_partial_.size();
        if (avail > 0) {
            const std::size_t take = std::min(avail, seg.size());
            stderr_partial_.append(seg.substr(0, take));
        }
        if (!stderr_partial_.empty() && stderr_partial_.back() == '\r') {
            stderr_partial_.pop_back();
        }
        push_stderr_line(stderr_partial_);
        stderr_partial_.clear();
        start = nl + 1;
    }
}

void SessionStore::flush_stderr() {
    if (!stderr_partial_.empty()) {
        if (stderr_partial_.back() == '\r') {
            stderr_partial_.pop_back();
        }
        push_stderr_line(stderr_partial_);
        stderr_partial_.clear();
    }
}

void SessionStore::push_stderr_line(std::string_view line) {
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
        line.remove_suffix(1);
    }
    if (stderr_lines_.size() >= kMaxStderrLines) {
        stderr_lines_.pop_front();
    }
    const std::size_t len = std::min(line.size(), kMaxStderrLineBytes);
    stderr_lines_.emplace_back(line.substr(0, len));
}

std::vector<std::string> SessionStore::last_stderr_lines(std::size_t count) const {
    const std::size_t take = std::min(count, stderr_lines_.size());
    std::vector<std::string> out;
    out.reserve(take);
    const std::size_t start = stderr_lines_.size() - take;
    for (std::size_t i = start; i < stderr_lines_.size(); ++i) {
        out.push_back(stderr_lines_[i]);
    }
    return out;
}

std::size_t SessionStore::stderr_line_count() const noexcept {
    return stderr_lines_.size();
}

void SessionStore::clear() {
    steps_.clear();
    stderr_lines_.clear();
    stderr_partial_.clear();
}

}  // namespace agy::core
