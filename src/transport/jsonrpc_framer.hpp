#pragma once

#include <cstddef>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace agy::transport {

struct FrameJson {
    nlohmann::json value;
    std::string raw_line;
};

struct FrameWarning {
    std::string message;
};

using ParsedFrame = std::variant<FrameJson, FrameWarning>;

/// Incremental NDJSON framer splitting on '\n' (stripping '\r'), enforcing 16 MB cap.
class JsonRpcFramer {
public:
    static constexpr std::size_t kMaxFrameBytes = 16ULL * 1024ULL * 1024ULL;

    std::vector<ParsedFrame> feed(std::string_view chunk);
    std::vector<ParsedFrame> finish();
    void reset();

private:
    void process_line(std::string_view line, std::vector<ParsedFrame>& out);

    std::string buffer_;
    bool discarding_oversized_{false};
};

}  // namespace agy::transport
