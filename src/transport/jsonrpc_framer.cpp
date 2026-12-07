#include "jsonrpc_framer.hpp"

#include <algorithm>

namespace agy::transport {

std::vector<ParsedFrame> JsonRpcFramer::feed(std::string_view chunk) {
    std::vector<ParsedFrame> out;
    std::size_t pos = 0;

    while (pos < chunk.size()) {
        if (discarding_oversized_) {
            const std::size_t nl = chunk.find('\n', pos);
            if (nl == std::string_view::npos) {
                return out;
            }
            discarding_oversized_ = false;
            std::string().swap(buffer_);
            out.emplace_back(FrameWarning{"Discarded oversized JSON frame (>16 MB)"});
            pos = nl + 1;
            continue;
        }

        const std::size_t nl = chunk.find('\n', pos);
        if (nl == std::string_view::npos) {
            const std::size_t rem = chunk.size() - pos;
            if (buffer_.size() + rem > kMaxFrameBytes) {
                std::string().swap(buffer_);
                discarding_oversized_ = true;
                return out;
            }
            buffer_.append(chunk.substr(pos));
            return out;
        }

        const std::size_t seg_len = nl - pos;
        if (buffer_.size() + seg_len > kMaxFrameBytes) {
            std::string().swap(buffer_);
            out.emplace_back(FrameWarning{"Discarded oversized JSON frame (>16 MB)"});
            pos = nl + 1;
            continue;
        }

        buffer_.append(chunk.substr(pos, seg_len));
        if (!buffer_.empty() && buffer_.back() == '\r') {
            buffer_.pop_back();
        }
        if (!buffer_.empty()) {
            process_line(buffer_, out);
        }
        buffer_.clear();
        pos = nl + 1;
    }

    return out;
}

std::vector<ParsedFrame> JsonRpcFramer::finish() {
    std::vector<ParsedFrame> out;
    if (discarding_oversized_) {
        discarding_oversized_ = false;
        std::string().swap(buffer_);
        out.emplace_back(FrameWarning{"Discarded incomplete oversized JSON frame (>16 MB)"});
        return out;
    }
    if (!buffer_.empty()) {
        if (buffer_.back() == '\r') {
            buffer_.pop_back();
        }
        if (!buffer_.empty()) {
            process_line(buffer_, out);
        }
        buffer_.clear();
    }
    return out;
}

void JsonRpcFramer::reset() {
    std::string().swap(buffer_);
    discarding_oversized_ = false;
}

void JsonRpcFramer::process_line(std::string_view line, std::vector<ParsedFrame>& out) {
    nlohmann::json parsed = nlohmann::json::parse(line.begin(), line.end(), nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
        const std::size_t preview_len = std::min<std::size_t>(line.size(), 96);
        out.emplace_back(FrameWarning{
            "Malformed JSON frame ignored: " + std::string(line.substr(0, preview_len))});
        return;
    }
    out.emplace_back(FrameJson{std::move(parsed), std::string(line)});
}

}  // namespace agy::transport
