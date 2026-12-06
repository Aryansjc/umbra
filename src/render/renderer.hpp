#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ansi_region.hpp"
#include "config.hpp"
#include "events.hpp"
#include "markdown_stream.hpp"
#include "session_store.hpp"
#include "theme.hpp"
#include "tool_format.hpp"

namespace agy::render {

/// Renders all 6 visual block types to an injected IOutputSink.
class Renderer {
public:
    Renderer(
        IOutputSink& sink,
        core::SessionStore& store,
        config::Config cfg,
        std::size_t term_cols,
        bool ansi_enabled);

    void set_term_cols(std::size_t cols) noexcept;
    std::size_t term_cols() const noexcept { return region_.term_cols(); }
    void set_cwd(std::string cwd) { cwd_ = std::move(cwd); }
    void set_collapse_thinking(bool collapse) noexcept { cfg_.collapse_thinking = collapse; }
    bool collapse_thinking() const noexcept { return cfg_.collapse_thinking; }
    void set_active_model(std::string model) { active_model_ = std::move(model); }
    const std::string& active_model() const noexcept { return active_model_; }
    const std::vector<core::ServerCommand>& server_commands() const noexcept {
        return server_commands_;
    }
    const core::UsageInfo& last_usage() const noexcept { return last_usage_; }
    bool has_usage() const noexcept { return has_usage_; }
    const std::string& tier() const noexcept { return tier_; }

    /// Render Block 1: colored prompt bar (or plain `❯ prompt`).
    void begin_turn(std::string_view user_prompt);

    /// Dispatch any UiEvent to the appropriate block renderer.
    void handle_event(const core::UiEvent& ev);

    /// Advance the 10 Hz spinner animation during active thought/tool phases.
    void tick_spinner();

    /// Render Block 5: permission gate.
    void render_permission_prompt(const core::PermissionRequest& req, bool expanded = false);

    /// Commit the one-line permission audit (`  ⎿  ✓ Allowed (once)`).
    void commit_permission_audit(std::string_view summary_line);

    /// Render an archived step for /expand or Ctrl+O.
    void render_expanded_step(const core::ArchivedStep& step);

    /// Render buffered stderr lines for /logs.
    void render_logs(const std::vector<std::string>& lines);

    /// Render an informational / warning notice.
    void render_notice(std::string_view text, bool is_error = false);

    /// Clear the transient status row before the line editor takes over.
    void clear_transient();

private:
    enum class LastBlock : std::uint8_t {
        none,
        prompt,
        thought,
        tool,
        answer,
        permission,
        footer,
        notice
    };

    void finalize_thought_if_active(std::optional<std::int64_t> event_ts_ms = std::nullopt);
    void update_active_spinner();
    std::string format_spinner_line() const;
    const char* block_gap(LastBlock kind, bool always = true);
    void commit_spaced(const std::string& text, LastBlock kind, bool always = true);
    void commit_answer(std::string text);
    void flush_answer();
    std::string tool_header_line(
        const ToolDisplay& display,
        bool ok,
        bool running) const;

    core::SessionStore* store_;
    config::Config cfg_;
    config::Theme theme_;
    AnsiRegion region_;
    MarkdownStream md_;

    std::string cwd_;
    std::string active_model_;
    bool in_turn_{false};
    std::chrono::steady_clock::time_point turn_start_{};
    std::optional<std::int64_t> turn_start_ts_ms_;
    std::size_t turn_tool_count_{0};
    std::string tier_;
    core::UsageInfo last_usage_{};
    bool has_usage_{false};
    bool turn_had_thought_block_{false};

    bool in_thought_{false};
    std::string thought_buf_;
    std::chrono::steady_clock::time_point thought_start_{};
    std::optional<std::int64_t> thought_start_ts_ms_;

    bool tool_running_{false};
    std::string active_tool_label_;
    std::string active_tool_target_;
    ToolVerb active_tool_verb_{ToolVerb::other};
    std::size_t spinner_idx_{0};

    bool any_block_emitted_{false};
    bool answer_trailing_blank_{false};
    LastBlock last_block_{LastBlock::none};
    ToolVerb last_tool_verb_{ToolVerb::other};
    std::vector<core::ServerCommand> server_commands_;
};

}  // namespace agy::render
