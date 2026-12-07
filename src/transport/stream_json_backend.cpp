#include "stream_json_backend.hpp"

#include <poll.h>

#include <array>
#include <csignal>
#include <nlohmann/json.hpp>
#include <unordered_map>

#include "jsonrpc_framer.hpp"
#include "process_pipe.hpp"

namespace agy::transport {

namespace {

using nlohmann::json;

core::UsageInfo parse_stream_usage(const json& u) {
    core::UsageInfo info;
    info.input_tokens = u.value("input_tokens", std::int64_t{0});
    info.output_tokens = u.value("output_tokens", std::int64_t{0});
    info.thinking_tokens = u.value("thinking_tokens", std::int64_t{0});
    info.cache_read_tokens = u.value("cache_read_tokens", std::int64_t{0});
    info.total_tokens = u.value("total_tokens", std::int64_t{0});
    info.has_token_breakdown = true;
    return info;
}

std::string extract_param_target(const json& params) {
    if (!params.is_object()) {
        return {};
    }
    for (const char* k : {"CommandLine", "TargetFile", "AbsolutePath", "path", "file_path",
                          "command", "cmd", "Query", "query", "Url", "url"}) {
        if (params.contains(k) && params[k].is_string()) {
            return params[k].get<std::string>();
        }
    }
    return {};
}

}  // namespace

struct StreamJsonNormalizer::Impl {
    std::string conversation_id;
    std::string model;
    std::unordered_map<int, bool> started_tools;
};

StreamJsonNormalizer::StreamJsonNormalizer() : impl_(std::make_unique<Impl>()) {}
StreamJsonNormalizer::~StreamJsonNormalizer() = default;
StreamJsonNormalizer::StreamJsonNormalizer(StreamJsonNormalizer&&) noexcept = default;
StreamJsonNormalizer& StreamJsonNormalizer::operator=(StreamJsonNormalizer&&) noexcept = default;

std::vector<core::UiEvent> StreamJsonNormalizer::normalize_line(std::string_view json_line) {
    std::vector<core::UiEvent> out;
    const json msg = json::parse(json_line.begin(), json_line.end(), nullptr, false);
    if (msg.is_discarded() || !msg.is_object()) {
        out.emplace_back(core::ProtocolWarning{"Invalid JSON message in stream-json normalizer"});
        return out;
    }

    const std::string event = msg.value("event", "");
    if (event == "init") {
        const json init_obj = msg.value("init", json::object());
        impl_->conversation_id = msg.value("conversation_id", "");
        impl_->model = init_obj.value("model", "");

        core::SessionInit ev;
        ev.session_id = impl_->conversation_id;
        ev.model = impl_->model;
        ev.mode = init_obj.value("permission_mode", "");
        ev.agent_name = init_obj.value("agent", "");
        out.emplace_back(std::move(ev));
        return out;
    }

    if (event == "step_update") {
        const json su = msg.value("step_update", json::object());
        const std::string step_type = su.value("step_type", "");
        const std::string state = su.value("state", "");
        const int step_index = su.value("step_index", 0);

        if (step_type == "agent_response") {
            const std::string delta = su.value("text_delta", "");
            if (!delta.empty()) {
                out.emplace_back(core::TextDelta{delta, std::nullopt});
            }
            return out;
        }
        if (step_type == "thought" || step_type == "thinking") {
            const std::string delta = su.value("text_delta", "");
            if (!delta.empty()) {
                out.emplace_back(core::ThoughtDelta{delta, std::nullopt});
            }
            return out;
        }
        if (step_type == "tool") {
            const json ti = su.value("tool_info", json::object());
            const std::string tool_name = su.value("tool_name", ti.value("name", "tool"));
            const std::string target = extract_param_target(ti.value("parameters", json::object()));
            const std::string id = "step-" + std::to_string(step_index);

            if (!impl_->started_tools[step_index]) {
                impl_->started_tools[step_index] = true;
                core::ToolStart start;
                start.tool_call_id = id;
                start.name = tool_name;
                start.title = tool_name;
                start.kind = (tool_name == "run_command") ? "execute" : "other";
                start.target = target;
                out.emplace_back(std::move(start));
            }
            if (state == "DONE") {
                core::ToolDone done;
                done.tool_call_id = id;
                done.title = tool_name;
                done.kind = (tool_name == "run_command") ? "execute" : "other";
                done.target = target;
                if (ti.contains("error") && ti["error"].is_object()) {
                    done.status = "failed";
                    done.error_message = ti["error"].value("message", "Tool failed");
                    done.output_text = done.error_message;
                    done.has_output = !done.output_text.empty();
                } else {
                    done.status = "completed";
                    done.output_text = ti.value("output", "");
                    done.has_output = !done.output_text.empty();
                }
                out.emplace_back(std::move(done));
            }
            return out;
        }
        return out;
    }

    if (event == "result") {
        const json res = msg.value("result", json::object());
        const std::string status = res.value("status", "SUCCESS");
        core::TurnComplete tc;
        if (status == "SUCCESS") {
            tc.stop_reason = "end_turn";
        } else if (status == "CANCELED" || status == "INTERRUPTED") {
            tc.stop_reason = "cancelled";
        } else {
            tc.stop_reason = "error";
        }
        tc.elapsed_ms = static_cast<std::int64_t>(res.value("duration_seconds", 0.0) * 1000.0);
        tc.model = impl_->model;
        tc.error_message = res.value("error", "");
        if (res.contains("usage") && res["usage"].is_object()) {
            tc.usage = parse_stream_usage(res["usage"]);
        }
        if (status == "ERROR" &&
            (tc.error_message.find("auth") != std::string::npos ||
             tc.error_message.find("Auth") != std::string::npos ||
             tc.error_message.find("login") != std::string::npos)) {
            out.emplace_back(core::AuthRequired{
                "Authentication required. Run 'agy' interactively or 'agy acp --login'."});
        }
        out.emplace_back(std::move(tc));
        return out;
    }

    return out;
}

// ---------------------------------------------------------------------------
// StreamJsonBackend
// ---------------------------------------------------------------------------

struct StreamJsonBackend::Impl {
    explicit Impl(BackendOptions opts) : options(std::move(opts)) {}

    BackendOptions options;
    ProcessPipe proc;
    JsonRpcFramer framer;
    StreamJsonNormalizer normalizer;
    bool alive{false};
    bool exit_emitted{false};
    std::string stderr_partial;
};

StreamJsonBackend::StreamJsonBackend(BackendOptions options)
    : impl_(std::make_unique<Impl>(std::move(options))) {}

StreamJsonBackend::~StreamJsonBackend() {
    stop();
}

bool StreamJsonBackend::start(std::string& error_out) {
    SpawnOptions spawn;
    spawn.executable = impl_->options.agy_bin;
    spawn.cwd = impl_->options.cwd;

    spawn.args.emplace_back("-p");
    spawn.args.push_back(impl_->options.initial_prompt);
    spawn.args.emplace_back("--output-format");
    spawn.args.emplace_back("stream-json");

    if (!impl_->options.model.empty()) {
        spawn.args.emplace_back("--model");
        spawn.args.push_back(impl_->options.model);
    }
    if (!impl_->options.effort.empty()) {
        spawn.args.emplace_back("--effort");
        spawn.args.push_back(impl_->options.effort);
    }
    if (!impl_->options.mode.empty()) {
        spawn.args.emplace_back("--mode");
        spawn.args.push_back(impl_->options.mode);
    }
    if (!impl_->options.agent.empty()) {
        spawn.args.emplace_back("--agent");
        spawn.args.push_back(impl_->options.agent);
    }
    if (!impl_->options.resume_session_id.empty()) {
        spawn.args.emplace_back("--conversation");
        spawn.args.push_back(impl_->options.resume_session_id);
    } else if (impl_->options.continue_latest) {
        spawn.args.emplace_back("--continue");
    }
    if (impl_->options.sandbox) {
        spawn.args.emplace_back("--sandbox");
    }
    for (const auto& dir : impl_->options.add_dirs) {
        spawn.args.emplace_back("--add-dir");
        spawn.args.push_back(dir);
    }
    if (impl_->options.dangerously_skip_permissions) {
        spawn.args.emplace_back("--dangerously-skip-permissions");
    }
    if (!impl_->options.settings_json.empty()) {
        spawn.args.emplace_back("--settings");
        spawn.args.push_back(impl_->options.settings_json);
    }
    if (impl_->options.new_project) {
        spawn.args.emplace_back("--new-project");
    } else if (!impl_->options.project.empty()) {
        spawn.args.emplace_back("--project");
        spawn.args.push_back(impl_->options.project);
    }
    if (!impl_->options.remote_agent.empty()) {
        spawn.args.emplace_back("--remote-agent");
        spawn.args.push_back(impl_->options.remote_agent);
    }
    if (!impl_->options.json_schema.empty()) {
        spawn.args.emplace_back("--json-schema");
        spawn.args.push_back(impl_->options.json_schema);
    }
    if (impl_->options.print_timeout_sec > 0) {
        spawn.args.emplace_back("--print-timeout");
        spawn.args.push_back(std::to_string(impl_->options.print_timeout_sec) + "s");
    }
    if (impl_->options.disable_slash_commands) {
        spawn.args.emplace_back("--disable-slash-commands");
    }
    if (!impl_->options.log_file.empty()) {
        spawn.args.emplace_back("--log-file");
        spawn.args.push_back(impl_->options.log_file);
    }
    if (impl_->options.remote_control) {
        spawn.args.emplace_back("--remote-control");
    }
    for (const auto& flag : impl_->options.extra_flags) {
        if (flag != "--disable-telemetry") {
            spawn.args.push_back(flag);
        }
    }

    if (!impl_->proc.spawn(spawn, error_out)) {
        return false;
    }
    impl_->proc.close_stdin();
    impl_->alive = true;
    return true;
}

void StreamJsonBackend::stop() {
    if (impl_ && impl_->alive) {
        impl_->proc.terminate(1000, 500);
        impl_->alive = false;
    }
}

bool StreamJsonBackend::send_prompt(std::string_view) {
    return false;  // One-shot -p mode uses initial_prompt only.
}

bool StreamJsonBackend::cancel_turn() {
    const auto pid = impl_->proc.pid();
    if (!pid.has_value()) {
        return false;
    }
    return ::kill(*pid, SIGINT) == 0;
}

bool StreamJsonBackend::send_permission_reply(
    const core::RpcId&,
    const std::optional<std::string>&) {
    return false;
}

std::vector<int> StreamJsonBackend::poll_read_fds() const {
    std::vector<int> fds;
    if (impl_->proc.stdout_fd() >= 0) {
        fds.push_back(impl_->proc.stdout_fd());
    }
    if (impl_->proc.stderr_fd() >= 0) {
        fds.push_back(impl_->proc.stderr_fd());
    }
    return fds;
}

int StreamJsonBackend::poll_write_fd() const {
    return -1;
}

void StreamJsonBackend::on_fd_ready(
    int fd,
    short revents,
    const EventEmitFn& emit,
    const StderrLineFn& on_stderr) {
    const auto ev_mask = static_cast<unsigned short>(revents);
    constexpr auto kReadMask = static_cast<unsigned short>(POLLIN | POLLHUP | POLLERR);
    std::array<char, 8192> buf{};
    if (fd == impl_->proc.stdout_fd() && (ev_mask & kReadMask) != 0) {
        bool eof = false;
        while (true) {
            const ssize_t n = impl_->proc.read_stdout(buf.data(), buf.size(), eof);
            if (n > 0) {
                auto frames = impl_->framer.feed(
                    std::string_view(buf.data(), static_cast<std::size_t>(n)));
                for (const auto& f : frames) {
                    if (std::holds_alternative<FrameWarning>(f)) {
                        emit(core::ProtocolWarning{std::get<FrameWarning>(f).message});
                    } else {
                        const auto& fj = std::get<FrameJson>(f);
                        if (impl_->options.event_tap != nullptr) {
                            impl_->options.event_tap->record("in", fj.raw_line);
                        }
                        for (auto& ev : impl_->normalizer.normalize_line(fj.raw_line)) {
                            emit(std::move(ev));
                        }
                    }
                }
            } else {
                break;
            }
        }
        if (eof) {
            auto tail = impl_->framer.finish();
            for (const auto& f : tail) {
                if (std::holds_alternative<FrameWarning>(f)) {
                    emit(core::ProtocolWarning{std::get<FrameWarning>(f).message});
                } else {
                    const auto& fj = std::get<FrameJson>(f);
                    if (impl_->options.event_tap != nullptr) {
                        impl_->options.event_tap->record("in", fj.raw_line);
                    }
                    for (auto& ev : impl_->normalizer.normalize_line(fj.raw_line)) {
                        emit(std::move(ev));
                    }
                }
            }
            impl_->proc.close_stdout();
        }
    }

    if (fd == impl_->proc.stderr_fd() && (ev_mask & kReadMask) != 0) {
        bool eof = false;
        while (true) {
            const ssize_t n = impl_->proc.read_stderr(buf.data(), buf.size(), eof);
            if (n > 0) {
                impl_->stderr_partial.append(buf.data(), static_cast<std::size_t>(n));
                std::size_t pos = 0;
                while (true) {
                    const std::size_t nl = impl_->stderr_partial.find('\n', pos);
                    if (nl == std::string::npos) {
                        impl_->stderr_partial.erase(0, pos);
                        break;
                    }
                    if (on_stderr) {
                        on_stderr(std::string_view(impl_->stderr_partial).substr(pos, nl - pos));
                    }
                    pos = nl + 1;
                }
            } else {
                break;
            }
        }
        if (eof) {
            if (!impl_->stderr_partial.empty()) {
                if (on_stderr) {
                    on_stderr(impl_->stderr_partial);
                }
                impl_->stderr_partial.clear();
            }
            impl_->proc.close_stderr();
        }
    }

    if (impl_->proc.stdout_fd() < 0 && impl_->proc.stderr_fd() < 0 && !impl_->exit_emitted) {
        const ExitStatus st = impl_->proc.terminate(500, 100);
        impl_->exit_emitted = true;
        impl_->alive = false;
        emit(core::BackendExited{
            st.exit_code,
            st.signal_num,
            st.exit_code == 0 && st.signal_num == 0,
            "StreamJson exited",
        });
    }
}

void StreamJsonBackend::tick(const EventEmitFn& emit) {
    if (!impl_->exit_emitted && impl_->alive && !impl_->proc.is_running() &&
        impl_->proc.stdout_fd() < 0 && impl_->proc.stderr_fd() < 0) {
        const ExitStatus st = impl_->proc.last_exit_status();
        impl_->exit_emitted = true;
        impl_->alive = false;
        emit(core::BackendExited{
            st.exit_code,
            st.signal_num,
            st.exit_code == 0 && st.signal_num == 0,
            "StreamJson exited",
        });
    }
}

bool StreamJsonBackend::is_alive() const {
    return impl_->alive;
}

std::optional<int> StreamJsonBackend::child_pid() const {
    return impl_->proc.pid();
}

}  // namespace agy::transport
