#pragma once

#include <string>
#include <string_view>

#include "backend.hpp"
#include "renderer.hpp"
#include "session_store.hpp"

namespace agy::app {

enum class SlashOutcome : std::uint8_t {
    handled,
    quit,
    resume_session,
    not_a_command
};

struct SlashResult {
    SlashOutcome outcome{SlashOutcome::handled};
    std::string argument;
};

/// Execute local slash commands (/expand, /thinking, /model, /effort, /mode, /resume, /clear, /logs, /quit, /help).
SlashResult execute_slash_command(
    std::string_view line,
    transport::IBackend& backend,
    render::Renderer& renderer,
    core::SessionStore& store);

}  // namespace agy::app
