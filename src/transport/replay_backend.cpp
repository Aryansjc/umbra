#include "replay_backend.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <nlohmann/json.hpp>

#include "acp_backend.hpp"
#include "stream_json_backend.hpp"
#include "unique_fd.hpp"

namespace agy::transport {

using nlohmann::json;

namespace {

bool write_all_fd(int fd, std::string_view data) noexcept {
    std::size_t offset = 0;
    while (offset < data.size()) {
        const ssize_t n = ::write(fd, data.data() + offset, data.size() - offset);
        if (n > 0) {
            offset += static_cast<std::size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

std::string extract_prompt_text(const json& payload) {
    if (!payload.contains("params") || !payload["params"].is_object()) {
        return {};
    }
    const auto& params = payload["params"];
    if (!params.contains("prompt") || !params["prompt"].is_array()) {
        return {};
    }
    std::string out;
    for (const auto& blk : params["prompt"]) {
        if (blk.is_object() && blk.contains("text") && blk["text"].is_string()) {
            out += blk["text"].get<std::string>();
        }
    }
    return out;
}

}  // namespace

struct FileEventTap::Impl {
    core::UniqueFd fd;
    std::string error_msg;
};

FileEventTap::FileEventTap(const std::string& path) : impl_(std::make_unique<Impl>()) {
    const int raw_fd = ::open(
        path.c_str(),
        O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC,
        0644);
    if (raw_fd < 0) {
        impl_->error_msg = std::string("Failed to open dump file '") + path +
                           "': " + std::strerror(errno);
    } else {
        impl_->fd.reset(raw_fd);
    }
}

FileEventTap::~FileEventTap() = default;

bool FileEventTap::is_open() const noexcept {
    return static_cast<bool>(impl_->fd);
}

const std::string& FileEventTap::error() const noexcept {
    return impl_->error_msg;
}

void FileEventTap::record(std::string_view dir, std::string_view raw_json_line) {
    if (!impl_->fd) {
        return;
    }
    while (!raw_json_line.empty() &&
           (raw_json_line.back() == '\n' || raw_json_line.back() == '\r')) {
        raw_json_line.remove_suffix(1);
    }
    if (raw_json_line.empty()) {
        return;
    }
    const auto ts_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    std::string line;
    line.reserve(raw_json_line.size() + 64);
    line.append(R"({"ts_ms":)");
    line.append(std::to_string(ts_ms));
    line.append(R"(,"dir":")");
    line.append(dir);
    line.append(R"(","payload":)");
    line.append(raw_json_line);
    line.append("}\n");
    write_all_fd(impl_->fd.get(), line);
}

// ---------------------------------------------------------------------------
// ReplayBackend
// ---------------------------------------------------------------------------

struct ReplayBackend::Impl {
    Impl(std::string p, double spd) : path(std::move(p)), speed(spd) {}

    struct PendingRecord {
        std::int64_t ts_ms{0};
        std::string payload_json;
        bool is_acp{true};
        bool is_outbound_prompt{false};
        std::string prompt_text;
    };

    bool read_next_record(std::vector<core::UiEvent>& warning_out) {
        has_pending = false;
        if (!ifs.is_open()) {
            return false;
        }
        std::string line;
        while (std::getline(ifs, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.empty()) {
                continue;
            }

            const json j = json::parse(line, nullptr, false);
            if (j.is_discarded() || !j.is_object()) {
                warning_out.emplace_back(core::ProtocolWarning{"Malformed line in replay file"});
                continue;
            }

            std::int64_t ts = 0;
            json payload;
            bool is_out = false;
            if (j.contains("dir") && j.contains("payload")) {
                const std::string dir = j.value("dir", "");
                ts = j.value("ts_ms", std::int64_t{0});
                payload = j["payload"];
                is_out = (dir != "in");
            } else {
                ts = j.value("ts_ms", std::int64_t{0});
                payload = j;
            }

            if (!payload.is_object()) {
                continue;
            }

            if (is_out) {
                if (payload.value("method", "") == "session/prompt") {
                    pending = PendingRecord{};
                    pending.ts_ms = ts;
                    pending.is_outbound_prompt = true;
                    pending.prompt_text = extract_prompt_text(payload);
                    has_pending = true;
                    return true;
                }
                continue;
            }

            // Support synthetic {"event":"user","message":{"content":"..."}} prompt lines too
            if (payload.value("event", "") == "user" && payload.contains("message") &&
                payload["message"].is_object()) {
                pending = PendingRecord{};
                pending.ts_ms = ts;
                pending.is_outbound_prompt = true;
                const auto& msg_obj = payload["message"];
                if (msg_obj.contains("content") && msg_obj["content"].is_string()) {
                    pending.prompt_text = msg_obj["content"].get<std::string>();
                }
                has_pending = true;
                return true;
            }

            pending = PendingRecord{};
            pending.ts_ms = ts;
            pending.payload_json = payload.dump();
            pending.is_acp = !payload.contains("event");
            has_pending = true;
            return true;
        }
        return false;
    }

    void schedule_next(std::int64_t current_ts) {
        if (!has_pending || speed <= 0.0 || !std::isfinite(speed)) {
            return;
        }
        if (!has_prev_ts) {
            has_prev_ts = true;
            prev_ts = current_ts;
            next_due = std::chrono::steady_clock::now();
            return;
        }
        const std::int64_t delta_ms = std::max<std::int64_t>(0, pending.ts_ms - prev_ts);
        prev_ts = pending.ts_ms;
        const double raw_scaled = static_cast<double>(delta_ms) / speed;
        const auto clamped_ms = (!std::isfinite(raw_scaled) || raw_scaled > 3600000.0)
                                    ? std::int64_t{3600000}
                                    : static_cast<std::int64_t>(std::max(0.0, raw_scaled));
        next_due = std::chrono::steady_clock::now() + std::chrono::milliseconds(clamped_ms);
    }

    void emit_record(const PendingRecord& rec, const EventEmitFn& emit) {
        if (rec.is_outbound_prompt) {
            if (!rec.prompt_text.empty()) {
                emit(core::UserPrompt{rec.prompt_text, rec.ts_ms});
            }
            return;
        }
        const json payload = json::parse(rec.payload_json, nullptr, false);
        if (payload.is_discarded() || !payload.is_object()) {
            return;
        }
        auto stamp_and_emit = [&](core::UiEvent ev) {
            std::visit([&](auto& item) {
                using T = std::decay_t<decltype(item)>;
                if constexpr (std::is_same_v<T, core::ThoughtDelta> ||
                              std::is_same_v<T, core::TextDelta> ||
                              std::is_same_v<T, core::ToolStart> ||
                              std::is_same_v<T, core::TurnComplete>) {
                    item.ts_ms = rec.ts_ms;
                }
            }, ev);
            emit(std::move(ev));
        };
        if (rec.is_acp) {
            if (payload.contains("result") && payload["result"].is_object()) {
                const auto& res = payload["result"];
                if (res.contains("sessionId") && res["sessionId"].is_string()) {
                    core::SessionInit si;
                    si.session_id = res["sessionId"].get<std::string>();
                    emit(std::move(si));
                    return;
                }
                if (res.contains("protocolVersion") && res.contains("agentCapabilities")) {
                    return;
                }
            }
            for (auto& ev : acp_norm.normalize_line(rec.payload_json)) {
                stamp_and_emit(std::move(ev));
            }
        } else {
            for (auto& ev : stream_norm.normalize_line(rec.payload_json)) {
                stamp_and_emit(std::move(ev));
            }
        }
    }

    std::string path;
    double speed{0.0};
    std::ifstream ifs;
    bool alive{false};
    bool has_pending{false};
    bool has_prev_ts{false};
    std::int64_t prev_ts{0};
    std::chrono::steady_clock::time_point next_due{};
    PendingRecord pending;
    AcpNormalizer acp_norm;
    StreamJsonNormalizer stream_norm;
};

ReplayBackend::ReplayBackend(std::string path, double speed)
    : impl_(std::make_unique<Impl>(std::move(path), speed)) {}

ReplayBackend::~ReplayBackend() {
    stop();
}

bool ReplayBackend::start(std::string& error_out) {
    impl_->ifs.open(impl_->path, std::ios::binary);
    if (!impl_->ifs.is_open()) {
        error_out = "Failed to open replay file '" + impl_->path + "': " + std::strerror(errno);
        return false;
    }
    impl_->alive = true;
    std::vector<core::UiEvent> ignored;
    if (impl_->read_next_record(ignored)) {
        impl_->schedule_next(impl_->pending.ts_ms);
    }
    return true;
}

void ReplayBackend::stop() {
    if (impl_) {
        if (impl_->ifs.is_open()) {
            impl_->ifs.close();
        }
        impl_->alive = false;
    }
}

bool ReplayBackend::send_prompt(std::string_view) { return false; }
bool ReplayBackend::cancel_turn() { return false; }
bool ReplayBackend::send_permission_reply(
    const core::RpcId&, const std::optional<std::string>&) {
    return false;
}

std::vector<int> ReplayBackend::poll_read_fds() const { return {}; }
int ReplayBackend::poll_write_fd() const { return -1; }
void ReplayBackend::on_fd_ready(
    int, short, const EventEmitFn&, const StderrLineFn&) {}

void ReplayBackend::tick(const EventEmitFn& emit) {
    if (!impl_->alive) {
        return;
    }
    std::vector<core::UiEvent> warnings;

    if (impl_->speed <= 0.0) {
        constexpr int kBatchSize = 256;
        int emitted = 0;
        while (impl_->has_pending && emitted < kBatchSize) {
            const auto rec = std::move(impl_->pending);
            impl_->emit_record(rec, emit);
            ++emitted;
            if (!impl_->read_next_record(warnings)) {
                break;
            }
        }
        for (auto& w : warnings) {
            emit(std::move(w));
        }
        if (!impl_->has_pending) {
            stop();
            emit(core::BackendExited{0, 0, true, "Replay finished"});
        }
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    while (impl_->has_pending && now >= impl_->next_due) {
        const auto rec = std::move(impl_->pending);
        impl_->emit_record(rec, emit);
        if (impl_->read_next_record(warnings)) {
            impl_->schedule_next(rec.ts_ms);
        }
    }
    for (auto& w : warnings) {
        emit(std::move(w));
    }
    if (!impl_->has_pending) {
        stop();
        emit(core::BackendExited{0, 0, true, "Replay finished"});
    }
}

int ReplayBackend::poll_timeout_ms() const {
    if (!impl_->alive) {
        return -1;
    }
    if (!impl_->has_pending || impl_->speed <= 0.0) {
        return 0;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now >= impl_->next_due) {
        return 0;
    }
    return static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(impl_->next_due - now).count());
}

bool ReplayBackend::is_alive() const {
    return impl_->alive;
}

}  // namespace agy::transport
