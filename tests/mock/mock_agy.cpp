#include <poll.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string>
#include <vector>

using nlohmann::json;

namespace {

std::string get_env_str(const char* name, const char* fallback = "") {
    const char* v = std::getenv(name);
    return (v != nullptr) ? std::string(v) : std::string(fallback);
}

std::string g_log_path;

std::string extract_prompt_text(const json& msg) {
    if (!msg.contains("params") || !msg["params"].is_object()) {
        return {};
    }
    const auto& params = msg["params"];
    if (!params.contains("prompt") || !params["prompt"].is_array() ||
        params["prompt"].empty()) {
        return {};
    }
    const auto& part = params["prompt"][0];
    if (part.is_object() && part.contains("text") && part["text"].is_string()) {
        return part["text"].get<std::string>();
    }
    return {};
}

void log_event(const std::string& method, const json& msg) {
    if (g_log_path.empty() || method.empty()) {
        return;
    }
    std::string arg;
    if (method == "session/prompt") {
        arg = extract_prompt_text(msg);
        std::size_t resources = 0;
        if (msg.contains("params") && msg["params"].is_object() &&
            msg["params"].contains("prompt") && msg["params"]["prompt"].is_array()) {
            for (const auto& part : msg["params"]["prompt"]) {
                if (part.is_object() && part.value("type", "") == "resource") {
                    ++resources;
                }
            }
        }
        if (resources > 0) {
            arg.append(",resources=" + std::to_string(resources));
        }
    } else if (msg.contains("params") && msg["params"].is_object()) {
        const auto& params = msg["params"];
        for (const char* key : {"sessionId", "modeId", "modelId", "configId", "value"}) {
            if (params.contains(key) && params[key].is_string()) {
                if (!arg.empty()) {
                    arg.push_back(',');
                }
                arg.append(params[key].get<std::string>());
            } else if (params.contains(key) && params[key].is_array()) {
                if (!arg.empty()) {
                    arg.push_back(',');
                }
                arg.append(params[key].dump());
            }
        }
        if (params.contains("additionalDirectories") &&
            params["additionalDirectories"].is_array()) {
            if (!arg.empty()) {
                arg.push_back(',');
            }
            arg.append("additionalDirectories=");
            arg.append(params["additionalDirectories"].dump());
        }
    }
    std::ofstream out(g_log_path, std::ios::app);
    if (out) {
        out << method;
        if (!arg.empty()) {
            out << '|' << arg;
        }
        out << '\n';
    }
}

void write_json_line(const json& j) {
    std::cout << j.dump() << '\n' << std::flush;
}

void send_update(const std::string& session_id, const json& update) {
    write_json_line({
        {"jsonrpc", "2.0"},
        {"method", "session/update"},
        {"params", {
            {"sessionId", session_id},
            {"update", update},
        }},
    });
}

void run_stream_json_mode(const std::string& prompt) {
    const std::string conv_id = "mock-conv-001";
    write_json_line({
        {"event", "init"},
        {"conversation_id", conv_id},
        {"init", {
            {"cwd", "/tmp"},
            {"tools", json::array({"read_file", "run_command"})},
            {"model", "gemini-4-hydrogen-mock"},
            {"permission_mode", "request-review"},
        }},
    });
    write_json_line({
        {"event", "step_update"},
        {"step_update", {
            {"conversation_id", conv_id},
            {"step_index", 1},
            {"state", "ACTIVE"},
            {"step_type", "agent_response"},
            {"text_delta", "Echo: "},
        }},
    });
    write_json_line({
        {"event", "step_update"},
        {"step_update", {
            {"conversation_id", conv_id},
            {"step_index", 1},
            {"state", "DONE"},
            {"step_type", "agent_response"},
            {"text_delta", prompt},
        }},
    });
    write_json_line({
        {"event", "result"},
        {"result", {
            {"conversation_id", conv_id},
            {"status", "SUCCESS"},
            {"response", "Echo: " + prompt},
            {"duration_seconds", 0.05},
            {"num_turns", 1},
            {"usage", {
                {"input_tokens", 120},
                {"output_tokens", 15},
                {"thinking_tokens", 0},
                {"cache_read_tokens", 80},
                {"total_tokens", 135},
            }},
        }},
    });
}

std::string g_last_config_id;
std::string g_last_config_value;
json g_pending_prompt_id;

void handle_prompt_scenario(
    const std::string& scenario,
    const std::string& session_id,
    const json& prompt_id,
    int turn_number,
    const std::string& prompt_text) {
    if (scenario == "telemetry") {
        send_update(session_id, {
            {"sessionUpdate", "agent_message_chunk"},
            {"content", {{"type", "text"}, {"text", "telemetry-ok"}}},
        });
        write_json_line({
            {"jsonrpc", "2.0"},
            {"id", prompt_id},
            {"result", {
                {"stopReason", "end_turn"},
                {"usage", {
                    {"input_tokens", 10},
                    {"output_tokens", 5},
                    {"total_tokens", 15},
                    {"used", 100},
                    {"size", 1000},
                }},
            }},
        });
        return;
    }
    if (scenario == "thought_level") {
        send_update(session_id, {
            {"sessionUpdate", "agent_message_chunk"},
            {"content", {{"type", "text"}, {"text",
                "CONFIG:" + g_last_config_id + ":" + g_last_config_value}}},
        });
        write_json_line({
            {"jsonrpc", "2.0"},
            {"id", prompt_id},
            {"result", {{"stopReason", "end_turn"}}},
        });
        return;
    }
    if (scenario == "server_commands") {
        send_update(session_id, {
            {"sessionUpdate", "available_commands_update"},
            {"availableCommands", json::array({
                {{"name", "review"}, {"description", "Review the diff"}},
                {{"name", "compact"}, {"description", "Compact the conversation"}},
            })},
        });
        send_update(session_id, {
            {"sessionUpdate", "agent_message_chunk"},
            {"content", {{"type", "text"}, {"text", "ECHO:" + prompt_text}}},
        });
        write_json_line({
            {"jsonrpc", "2.0"},
            {"id", prompt_id},
            {"result", {{"stopReason", "end_turn"}}},
        });
        return;
    }
    if (scenario == "basic_stream") {
        send_update(session_id, {
            {"sessionUpdate", "agent_thought_chunk"},
            {"content", {{"type", "text"}, {"text", "Let me think "}}},
        });
        send_update(session_id, {
            {"sessionUpdate", "agent_thought_chunk"},
            {"content", {{"type", "text"}, {"text", "step by step."}}},
        });
        // Split multi-byte UTF-8 glyphs across chunks: ─ (E2 94 80), ❯ (E2 9D AF), ✓ (E2 9C 93), 日本語
        const std::string md = "Here is **bold** `code` and glyphs: \xE2\x94\x80 \xE2\x9D\xAF \xE2\x9C\x93 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\n";
        const std::size_t split = 39;  // Splits inside multi-byte sequence intentionally
        send_update(session_id, {
            {"sessionUpdate", "agent_message_chunk"},
            {"content", {{"type", "text"}, {"text", md.substr(0, split)}}},
        });
        send_update(session_id, {
            {"sessionUpdate", "agent_message_chunk"},
            {"content", {{"type", "text"}, {"text", md.substr(split)}}},
        });
        send_update(session_id, {
            {"sessionUpdate", "usage_update"},
            {"used", 1240},
            {"size", 200000},
        });
        write_json_line({
            {"jsonrpc", "2.0"},
            {"id", prompt_id},
            {"result", {
                {"stopReason", "end_turn"},
                {"usage", {
                    {"input_tokens", 1240},
                    {"output_tokens", 310},
                    {"cache_read_tokens", 890},
                }},
            }},
        });
        return;
    }

    if (scenario == "tool_lifecycle_and_diff") {
        send_update(session_id, {
            {"sessionUpdate", "agent_thought_chunk"},
            {"content", {{"type", "text"}, {"text", "Inspecting demo.cpp before editing."}}},
        });
        // 1. Read (60 lines)
        std::ostringstream oss;
        for (int i = 1; i <= 60; ++i) {
            oss << "line " << i << ": content\n";
        }
        send_update(session_id, {
            {"sessionUpdate", "tool_call"},
            {"toolCallId", "tc-read-1"},
            {"title", "Read src/demo.cpp"},
            {"name", "read_file"},
            {"kind", "read"},
            {"status", "in_progress"},
            {"locations", json::array({{{"path", "src/demo.cpp"}, {"line", 1}}})},
        });
        send_update(session_id, {
            {"sessionUpdate", "tool_call_update"},
            {"toolCallId", "tc-read-1"},
            {"status", "completed"},
            {"content", json::array({{{"type", "content"}, {"content", {{"type", "text"}, {"text", oss.str()}}}}})},
        });

        // 2. Edit (diff)
        send_update(session_id, {
            {"sessionUpdate", "tool_call"},
            {"toolCallId", "tc-edit-2"},
            {"title", "Edit src/demo.cpp"},
            {"name", "replace_file_content"},
            {"kind", "edit"},
            {"status", "in_progress"},
            {"locations", json::array({{{"path", "src/demo.cpp"}, {"line", 2}}})},
        });
        send_update(session_id, {
            {"sessionUpdate", "tool_call_update"},
            {"toolCallId", "tc-edit-2"},
            {"status", "completed"},
            {"content", json::array({{
                {"type", "diff"},
                {"path", "src/demo.cpp"},
                {"oldText", "int x = 1;\nint y = 2;\n"},
                {"newText", "int x = 1;\nint y = 42;\n"},
            }})},
        });

        // 3. Failed Bash (exit 2)
        send_update(session_id, {
            {"sessionUpdate", "tool_call"},
            {"toolCallId", "tc-bash-3"},
            {"title", "Run false command"},
            {"name", "run_command"},
            {"kind", "execute"},
            {"status", "in_progress"},
            {"rawInput", {{"CommandLine", "exit 2"}}},
        });
        send_update(session_id, {
            {"sessionUpdate", "tool_call_update"},
            {"toolCallId", "tc-bash-3"},
            {"status", "failed"},
            {"content", json::array({{{"type", "content"}, {"content", {{"type", "text"}, {"text", "command exited with status 2\n"}}}}})},
        });

        write_json_line({
            {"jsonrpc", "2.0"},
            {"id", prompt_id},
            {"result", {{"stopReason", "end_turn"}}},
        });
        return;
    }

    if (scenario == "permission_gate") {
        const bool use_str_id = !get_env_str("MOCK_PERM_STR_ID").empty();
        const std::string int_id_env = get_env_str("MOCK_PERM_INT_ID", "42");
        const json perm_id = use_str_id ? json("perm-str-99") : json(std::stoll(int_id_env));
        write_json_line({
            {"jsonrpc", "2.0"},
            {"id", perm_id},
            {"method", "session/request_permission"},
            {"params", {
                {"sessionId", session_id},
                {"toolCall", {
                    {"toolCallId", "tc-perm-1"},
                    {"title", "Run echo approved"},
                    {"kind", "execute"},
                    {"rawInput", {{"CommandLine", "echo approved"}}},
                }},
                {"options", json::array({
                    {{"optionId", "allow-once"}, {"name", "Allow once"}, {"kind", "allow_once"}},
                    {{"optionId", "allow-always"}, {"name", "Allow always"}, {"kind", "allow_always"}},
                    {{"optionId", "reject-once"}, {"name", "Deny"}, {"kind", "reject_once"}},
                })},
            }},
        });

        // Synchronously wait on stdin for the permission response
        std::string line;
        if (!std::getline(std::cin, line)) {
            std::_Exit(0);
        }
        const json reply = json::parse(line, nullptr, false);
        const bool id_matches = reply.contains("id") && reply["id"] == perm_id &&
                                ((use_str_id && reply["id"].is_string()) ||
                                 (!use_str_id && reply["id"].is_number_integer()));
        const std::string outcome = reply.value("result", json::object())
                                        .value("outcome", json::object())
                                        .value("outcome", "missing");
        const std::string option_id = reply.value("result", json::object())
                                          .value("outcome", json::object())
                                          .value("optionId", "");

        send_update(session_id, {
            {"sessionUpdate", "agent_message_chunk"},
            {"content", {{"type", "text"}, {"text", std::string("PERM_RESULT:") + (id_matches ? "ID_OK:" : "ID_BAD:") + outcome + ":" + option_id}}},
        });
        write_json_line({
            {"jsonrpc", "2.0"},
            {"id", prompt_id},
            {"result", {{"stopReason", "end_turn"}}},
        });
        return;
    }

    if (scenario == "mid_turn_cancel") {
        if (turn_number == 1) {
            send_update(session_id, {
                {"sessionUpdate", "agent_message_chunk"},
                {"content", {{"type", "text"}, {"text", "Streaming part 1...\n"}}},
            });
            // Poll stdin waiting deterministically for session/cancel
            std::string buf;
            char ch = 0;
            struct pollfd pfd{STDIN_FILENO, POLLIN, 0};
            while (true) {
                const int rc = ::poll(&pfd, 1, 5000);
                if (rc <= 0) {
                    break;
                }
                const ssize_t n = ::read(STDIN_FILENO, &ch, 1);
                if (n <= 0) {
                    std::_Exit(0);
                }
                if (ch == '\n') {
                    const json msg = json::parse(buf, nullptr, false);
                    buf.clear();
                    if (!msg.is_discarded() && msg.value("method", "") == "session/cancel") {
                        write_json_line({
                            {"jsonrpc", "2.0"},
                            {"id", prompt_id},
                            {"result", {{"stopReason", "cancelled"}}},
                        });
                        return;
                    }
                } else {
                    buf.push_back(ch);
                }
            }
        } else {
            send_update(session_id, {
                {"sessionUpdate", "agent_message_chunk"},
                {"content", {{"type", "text"}, {"text", "SECOND_TURN_OK"}}},
            });
            write_json_line({
                {"jsonrpc", "2.0"},
                {"id", prompt_id},
                {"result", {{"stopReason", "end_turn"}}},
            });
        }
        return;
    }

    if (scenario == "long_output") {
        std::ostringstream oss;
        for (int i = 1; i <= 70; ++i) {
            oss << "Scrollable transcript line " << i
                << " with trailing context.\n";
        }
        send_update(session_id, {
            {"sessionUpdate", "agent_message_chunk"},
            {"content", {{"type", "text"}, {"text", oss.str()}}},
        });
        write_json_line({
            {"jsonrpc", "2.0"},
            {"id", prompt_id},
            {"result", {{"stopReason", "end_turn"}}},
        });
        return;
    }

    if (scenario == "stderr_flood") {
        for (int i = 1; i <= 200; ++i) {
            std::cerr << "mock-stderr-line-" << i << '\n';
        }
        std::cerr << std::flush;
        send_update(session_id, {
            {"sessionUpdate", "agent_message_chunk"},
            {"content", {{"type", "text"}, {"text", "STDOUT_CLEAN_OK"}}},
        });
        write_json_line({
            {"jsonrpc", "2.0"},
            {"id", prompt_id},
            {"result", {{"stopReason", "end_turn"}}},
        });
        return;
    }

    if (scenario == "crash_mid_turn") {
        send_update(session_id, {
            {"sessionUpdate", "agent_message_chunk"},
            {"content", {{"type", "text"}, {"text", "Before crash..."}}},
        });
        std::cerr << "fatal mock crash diagnostic\n" << std::flush;
        std::_Exit(137);
    }

    // Default fallback
    send_update(session_id, {
        {"sessionUpdate", "agent_message_chunk"},
        {"content", {{"type", "text"}, {"text", "OK"}}},
    });
    write_json_line({
        {"jsonrpc", "2.0"},
        {"id", prompt_id},
        {"result", {{"stopReason", "end_turn"}}},
    });
}

}  // namespace

int main(int argc, char** argv) {
    const std::string scenario = get_env_str("MOCK_SCENARIO", "basic_stream");
    g_log_path = get_env_str("MOCK_LOG_FILE");

    bool is_acp = false;
    bool is_help = false;
    bool is_print = false;
    bool is_stream_json = false;
    bool is_models = false;
    bool is_agent_list = false;
    bool is_mcp = false;
    bool is_plugin = false;
    bool is_conversations = false;
    bool is_changelog = false;
    bool is_remote_control = false;
    std::string remote_action;
    std::string prompt_text;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "acp") {
            is_acp = true;
        } else if (arg == "--help" || arg == "-h") {
            is_help = true;
        } else if (arg == "models") {
            is_models = true;
        } else if (arg == "agent") {
            is_agent_list = true;
        } else if (arg == "mcp") {
            is_mcp = true;
        } else if (arg == "plugin" || arg == "plugins") {
            is_plugin = true;
        } else if (arg == "conversations") {
            is_conversations = true;
        } else if (arg == "changelog") {
            is_changelog = true;
        } else if (arg == "remote-control") {
            is_remote_control = true;
            if (i + 1 < argc) {
                remote_action = argv[++i];
            }
        } else if ((arg == "-p" || arg == "--print" || arg == "--prompt") && i + 1 < argc) {
            is_print = true;
            prompt_text = argv[++i];
        } else if (arg == "--output-format" && i + 1 < argc) {
            if (std::string(argv[++i]) == "stream-json") {
                is_stream_json = true;
            }
        }
    }

    if (is_acp && is_help) {
        if (scenario == "preflight_fail") {
            std::cerr << "mock_agy: acp subcommand unavailable\n";
            return 1;
        }
        std::cout << "Usage: mock_agy acp [flags]\n";
        return 0;
    }

    if (is_help) {
        std::cout << "Usage: mock_agy [flags]\n";
        return 0;
    }

    if (is_print && is_stream_json) {
        run_stream_json_mode(prompt_text);
        return 0;
    }

    if (is_models) {
        std::cout << "mock-model-a\tMock Model A\n";
        std::cout << "mock-model-b\tMock Model B\n";
        return 0;
    }
    if (is_agent_list) {
        std::cout << "default\nreviewer\n";
        return 0;
    }
    if (is_mcp) {
        std::cout << "mock-mcp: connected\n";
        return 0;
    }
    if (is_plugin) {
        std::cout << "mock-plugin: enabled\n";
        return 0;
    }
    if (is_conversations) {
        std::cout << "ID SIZE MODIFIED STATUS TITLE\n";
        std::cout << "sess-mock-1 10 2026-01-01 ready Mock conversation\n";
        return 0;
    }
    if (is_changelog) {
        std::cout << "v0.1.0 mock changelog\n";
        return 0;
    }
    if (is_remote_control) {
        if (remote_action == "start") {
            std::cout << "Daemon started.\nInstance name: mock-instance\n";
        } else if (remote_action == "stop") {
            std::cout << "Daemon stopped.\n";
        } else {
            std::cout << "Daemon status: active\nInstance name: mock-instance\n";
        }
        return 0;
    }

    if (!is_acp) {
        std::cerr << "mock_agy: expected 'acp' or '-p ... --output-format stream-json'\n";
        return 1;
    }

    const std::string session_id = "sess-mock-1";
    int turn_number = 0;
    std::string line;
    while (std::getline(std::cin, line)) {
        if (line.empty()) {
            continue;
        }
        const json msg = json::parse(line, nullptr, false);
        if (msg.is_discarded()) {
            continue;
        }
        const std::string method = msg.value("method", "");
        log_event(method, msg);
        if (method == "initialize") {
            json result = {
                {"protocolVersion", 1},
                {"agentCapabilities", {
                    {"loadSession", true},
                    {"promptCapabilities", {{"image", false}, {"audio", false}, {"embeddedContext", true}}},
                }},
                {"agentInfo", {{"name", "Mock ACP Server"}, {"version", "0.1.0"}}},
            };
            if (scenario == "telemetry" || scenario == "logout") {
                result["_meta"] = {
                    {"antigravity", {
                        {"tier", "Google AI Pro"},
                        {"authMethods", json::array({
                            {{"id", "logout"}, {"name", "Log out"}},
                        })},
                    }},
                };
                result["authMethods"] = json::array({
                    {{"id", "logout"}, {"name", "Log out"}},
                });
            }
            write_json_line({
                {"jsonrpc", "2.0"},
                {"id", msg["id"]},
                {"result", result},
            });
        } else if (method == "session/list") {
            write_json_line({
                {"jsonrpc", "2.0"},
                {"id", msg["id"]},
                {"result", {{"sessions", json::array({
                    {{"sessionId", session_id},
                     {"title", "Mock Session Title"},
                     {"updatedAt", "2026-01-01T00:00:00Z"}},
                })}}},
            });
        } else if (method == "session/new" || method == "session/load" ||
                   method == "session/resume") {
            if (scenario == "auth_required") {
                write_json_line({
                    {"jsonrpc", "2.0"},
                    {"id", msg["id"]},
                    {"error", {{"code", -32000}, {"message", "Authentication required"}}},
                });
            } else if (scenario == "resume_fallback" && method == "session/load") {
                write_json_line({
                    {"jsonrpc", "2.0"},
                    {"id", msg["id"]},
                    {"error", {{"code", -32601}, {"message", "Method not found"}}},
                });
            } else if (scenario == "session_error") {
                write_json_line({
                    {"jsonrpc", "2.0"},
                    {"id", msg["id"]},
                    {"error", {{"code", -32602}, {"message", "Session not found"}}},
                });
            } else {
                json session_result = {
                    {"sessionId", session_id},
                    {"availableModels",
                     json::array({"mock-model-a", "mock-model-b", "mock-model-c"})},
                    {"models",
                     {{"currentModelId", "mock-model-a"},
                      {"availableModels",
                       json::array({"mock-model-a", "mock-model-b", "mock-model-c"})}}},
                };
                json config_options = json::array({
                    {{"id", "model"},
                     {"category", "model"},
                     {"currentValue", "mock-model-a"},
                     {"options", json::array({
                         {{"value", "mock-model-a"}},
                         {{"value", "mock-model-b"}},
                         {{"value", "mock-model-c"}},
                     })}},
                });
                if (scenario == "thought_level") {
                    config_options.push_back({
                        {"id", "thought_level"},
                        {"category", "thought_level"},
                        {"currentValue", "medium"},
                        {"options", json::array({
                            {{"value", "low"}},
                            {{"value", "medium"}},
                            {{"value", "high"}},
                            {{"value", "xhigh"}},
                        })},
                    });
                }
                session_result["configOptions"] = std::move(config_options);
                write_json_line({
                    {"jsonrpc", "2.0"},
                    {"id", msg["id"]},
                    {"result", session_result},
                });
                const bool loading = method == "session/load";
                send_update(session_id, {
                    {"sessionUpdate", "session_info_update"},
                    {"title", loading ? "Resumed Mock Session" : "Mock Session Title"},
                });
                if (scenario == "server_commands") {
                    send_update(session_id, {
                        {"sessionUpdate", "available_commands_update"},
                        {"availableCommands", json::array({
                            {{"name", "review"}, {"description", "Review the diff"}},
                            {{"name", "compact"}, {"description", "Compact the conversation"}},
                        })},
                    });
                }
            }
        } else if (method == "auth/logout") {
            write_json_line({
                {"jsonrpc", "2.0"},
                {"id", msg["id"]},
                {"result", json::object()},
            });
        } else if (method == "session/set_model" || method == "session/set_mode" ||
                   method == "session/set_config_option") {
            if (method == "session/set_config_option" && msg.contains("params")) {
                const auto& params = msg["params"];
                g_last_config_id = params.value("configId", "");
                if (params.contains("value")) {
                    if (params["value"].is_string()) {
                        g_last_config_value = params["value"].get<std::string>();
                    } else {
                        g_last_config_value = params["value"].dump();
                    }
                }
            }
            write_json_line({
                {"jsonrpc", "2.0"},
                {"id", msg["id"]},
                {"result", json::object()},
            });
        } else if (method == "session/prompt") {
            ++turn_number;
            if (scenario == "steering") {
                if (!g_pending_prompt_id.is_null()) {
                    send_update(session_id, {
                        {"sessionUpdate", "agent_message_chunk"},
                        {"content", {{"type", "text"}, {"text", "second"}}},
                    });
                    write_json_line({
                        {"jsonrpc", "2.0"},
                        {"id", g_pending_prompt_id},
                        {"result", {{"stopReason", "end_turn"}}},
                    });
                    g_pending_prompt_id = json();
                    write_json_line({
                        {"jsonrpc", "2.0"},
                        {"id", msg["id"]},
                        {"result", {{"stopReason", "end_turn"}}},
                    });
                } else {
                    g_pending_prompt_id = msg["id"];
                    send_update(session_id, {
                        {"sessionUpdate", "agent_message_chunk"},
                        {"content", {{"type", "text"}, {"text", "first-start"}}},
                    });
                }
                continue;
            }
            std::string prompt_body;
            if (msg.contains("params") && msg["params"].contains("prompt") &&
                msg["params"]["prompt"].is_array() &&
                !msg["params"]["prompt"].empty()) {
                const auto& part = msg["params"]["prompt"][0];
                if (part.is_object() && part.contains("text") && part["text"].is_string()) {
                    prompt_body = part["text"].get<std::string>();
                }
            }
            handle_prompt_scenario(scenario, session_id, msg["id"], turn_number, prompt_body);
        }
    }
    return 0;
}
