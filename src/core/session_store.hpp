#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace agy::core {

enum class StepKind : std::uint8_t { thought, tool, diff };

struct ArchivedStep {
    std::size_t id{0};
    StepKind kind{StepKind::tool};
    std::string title;
    std::string content;
    bool truncated{false};
};

/// Bounded archive of collapsible thinking/tool steps and child stderr lines.
class SessionStore {
public:
    static constexpr std::size_t kMaxSteps = 100;
    static constexpr std::size_t kMaxStepBytes = 256ULL * 1024ULL;
    static constexpr std::size_t kMaxStderrLines = 256;
    static constexpr std::size_t kMaxStderrLineBytes = 4096;

    std::size_t add_step(StepKind kind, std::string title, std::string content);
    std::optional<ArchivedStep> get_step(std::size_t id) const;
    std::optional<ArchivedStep> latest_step() const;
    std::size_t step_count() const noexcept;

    void push_stderr_chunk(std::string_view chunk);
    void flush_stderr();
    void push_stderr_line(std::string_view line);
    std::vector<std::string> last_stderr_lines(std::size_t count) const;
    std::size_t stderr_line_count() const noexcept;

    void clear();

private:
    std::deque<ArchivedStep> steps_;
    std::size_t next_step_id_{1};

    std::deque<std::string> stderr_lines_;
    std::string stderr_partial_;
};

}  // namespace agy::core
