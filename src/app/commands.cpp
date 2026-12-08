#include "commands.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace agy::app {

namespace {

std::vector<std::string> split_ws(std::string_view s) {
    std::vector<std::string> parts;
    std::istringstream iss{std::string(s)};
    std::string tok;
    while (iss >> tok) {
        parts.push_back(std::move(tok));
    }
    return parts;
}

bool is_valid_effort(std::string_view e) noexcept {
    return e == "low" || e == "medium" || e == "high" || e == "xhigh";
}

bool is_valid_mode(std::string_view m) noexcept {
    return m == "default" || m == "accept-edits" || m == "auto" || m == "plan";
}

std::string format_comma(std::int64_t value) {
    std::string digits = std::to_string(value);
    std::string out;
    out.reserve(digits.size() + digits.size() / 3);
    const std::size_t lead = digits.size() % 3 == 0 ? 3 : digits.size() % 3;
    out.append(digits, 0, lead);
    for (std::size_t i = lead; i < digits.size(); i += 3) {
        out.push_back(',');
        out.append(digits, i, 3);
    }
    return out;
}

}  // namespace

SlashResult execute_slash_command(
    std::string_view line,
    transport::IBackend& backend,
    render::Renderer& renderer,
    core::SessionStore& store) {
    while (!line.empty() && std::isspace(static_cast<unsigned char>(line.front())) != 0) {
        line.remove_prefix(1);
    }
    if (line.empty() || line.front() != '/') {
        return {SlashOutcome::not_a_command, {}};
    }

    const auto tokens = split_ws(line);
    if (tokens.empty()) {
        return {SlashOutcome::not_a_command, {}};
    }
    const std::string& cmd = tokens[0];
    const std::string arg = (tokens.size() > 1) ? tokens[1] : "";

    if (cmd == "/quit" || cmd == "/exit") {
        return {SlashOutcome::quit, {}};
    }

    if (cmd == "/help") {
        std::string help =
            "Commands: /expand [id], /thinking [on|off], /model [id], "
            "/effort [low|medium|high|xhigh], /mode [default|accept-edits|auto|plan], "
            "/resume [id], /usage, /credits, /context, /clear, /logs, /quit | "
            "Keys: Ctrl+O expand latest, "
            "Alt+Enter or trailing \\ multiline, @ file completion, Ctrl+C cancel, Ctrl+D exit";
        const auto& server = renderer.server_commands();
        if (!server.empty()) {
            help.append(" | Server commands:");
            for (const auto& sc : server) {
                help.append(" /");
                help.append(sc.name);
                if (!sc.description.empty()) {
                    help.append(" — ");
                    help.append(sc.description);
                }
            }
        }
        renderer.render_notice(help);
        return {SlashOutcome::handled, {}};
    }

    if (cmd == "/usage" || cmd == "/credits" || cmd == "/quota") {
        const auto& usage = renderer.last_usage();
        std::ostringstream out;
        out << "Usage telemetry\n";
        out << "  Tier: "
            << (renderer.tier().empty() ? std::string("(unknown)") : renderer.tier())
            << '\n';
        if (!renderer.has_usage() && usage.total_tokens == 0 &&
            usage.input_tokens == 0 && usage.output_tokens == 0 &&
            !usage.has_context_usage) {
            out << "  No token telemetry received yet; send a prompt first.";
            renderer.render_notice(out.str());
            return {SlashOutcome::handled, {}};
        }
        out << "  Input tokens:    " << usage.input_tokens << '\n';
        out << "  Output tokens:   " << usage.output_tokens << '\n';
        out << "  Thinking tokens: " << usage.thinking_tokens << '\n';
        out << "  Cache read:      " << usage.cache_read_tokens << '\n';
        out << "  Total tokens:    "
            << (usage.total_tokens > 0
                    ? usage.total_tokens
                    : usage.input_tokens + usage.output_tokens +
                          usage.thinking_tokens)
            << '\n';
        if (usage.context_size > 0) {
            const long long pct =
                usage.context_used * 100 / std::max<std::int64_t>(1, usage.context_size);
            out << "  Context:         " << usage.context_used << " / "
                << usage.context_size << " (" << pct << "%)\n";
        }
        if (usage.cost_amount > 0.0) {
            out << "  Cost:            " << usage.cost_amount << ' '
                << usage.cost_currency << '\n';
        }
        renderer.render_notice(out.str());
        return {SlashOutcome::handled, {}};
    }

    if (cmd == "/context") {
        const auto& usage = renderer.last_usage();
        std::ostringstream out;
        out << "Context window\n";
        out << "  Used:  " << format_comma(usage.context_used) << " tokens\n";
        out << "  Size:  "
            << (usage.context_size == 0
                    ? std::string("(not reported)")
                    : format_comma(usage.context_size) + " tokens")
            << '\n';
        const long long pct =
            usage.context_size > 0
                ? usage.context_used * 100 / std::max<std::int64_t>(1, usage.context_size)
                : 0;
        out << "  Fill:  " << pct << "%\n";
        if (!renderer.tier().empty()) {
            out << "  Tier:  " << renderer.tier() << '\n';
        }
        renderer.render_notice(out.str());
        return {SlashOutcome::handled, {}};
    }

    if (cmd == "/expand") {
        std::optional<core::ArchivedStep> step;
        if (arg.empty()) {
            step = store.latest_step();
        } else {
            std::string_view num_str = arg;
            if (!num_str.empty() && num_str.front() == '#') {
                num_str.remove_prefix(1);
            }
            const bool all_digits =
                !num_str.empty() &&
                std::all_of(num_str.begin(), num_str.end(), [](unsigned char c) {
                    return std::isdigit(c) != 0;
                });
            if (all_digits) {
                try {
                    std::size_t idx = 0;
                    const unsigned long parsed = std::stoul(std::string(num_str), &idx, 10);
                    if (idx == num_str.size()) {
                        step = store.get_step(static_cast<std::size_t>(parsed));
                    }
                } catch (...) {
                    step.reset();
                }
            }
        }
        if (!step.has_value()) {
            renderer.render_notice("No archived step found for '" + std::string(line) + "'.", true);
        } else {
            renderer.render_expanded_step(*step);
        }
        return {SlashOutcome::handled, {}};
    }

    if (cmd == "/thinking") {
        if (arg == "on") {
            renderer.set_collapse_thinking(false);
        } else if (arg == "off") {
            renderer.set_collapse_thinking(true);
        } else if (arg.empty()) {
            renderer.set_collapse_thinking(!renderer.collapse_thinking());
        } else {
            renderer.render_notice("Usage: /thinking [on|off]", true);
            return {SlashOutcome::handled, {}};
        }
        renderer.render_notice(
            renderer.collapse_thinking() ? "Thinking display: collapsed" : "Thinking display: expanded");
        return {SlashOutcome::handled, {}};
    }

    if (cmd == "/model") {
        if (arg.empty()) {
            const std::string& m = renderer.active_model();
            renderer.render_notice(m.empty() ? "Active model: (default)" : ("Active model: " + m));
            return {SlashOutcome::handled, {}};
        }
        if (backend.set_model(arg)) {
            renderer.set_active_model(arg);
            renderer.render_notice("Switched model to " + arg);
        } else {
            renderer.render_notice("Backend does not support switching model mid-session.", true);
        }
        return {SlashOutcome::handled, {}};
    }

    if (cmd == "/effort") {
        if (arg.empty() || !is_valid_effort(arg)) {
            renderer.render_notice("Usage: /effort <low|medium|high|xhigh>", true);
            return {SlashOutcome::handled, {}};
        }
        if (backend.set_effort(arg)) {
            renderer.render_notice("Reasoning effort set to " + arg);
        } else {
            renderer.render_notice("Backend does not support changing effort mid-session.", true);
        }
        return {SlashOutcome::handled, {}};
    }

    if (cmd == "/mode") {
        if (arg.empty() || !is_valid_mode(arg)) {
            renderer.render_notice("Usage: /mode <default|accept-edits|auto|plan>", true);
            return {SlashOutcome::handled, {}};
        }
        if (backend.set_mode(arg)) {
            renderer.render_notice("Execution mode set to " + arg);
        } else {
            renderer.render_notice("Backend does not support changing mode mid-session.", true);
        }
        return {SlashOutcome::handled, {}};
    }

    if (cmd == "/resume") {
        if (arg.empty()) {
            renderer.render_notice("Usage: /resume <session_id>", true);
            return {SlashOutcome::handled, {}};
        }
        return {SlashOutcome::resume_session, arg};
    }

    if (cmd == "/clear") {
        store.clear();
        renderer.render_notice("Cleared archived steps and stderr buffer.");
        return {SlashOutcome::handled, {}};
    }

    if (cmd == "/logs") {
        renderer.render_logs(store.last_stderr_lines(core::SessionStore::kMaxStderrLines));
        return {SlashOutcome::handled, {}};
    }

    // Unrecognized slash commands are forwarded verbatim to session/prompt so
    // server-advertised commands (available_commands_update) keep working.
    return {SlashOutcome::not_a_command, {}};
}

}  // namespace agy::app
