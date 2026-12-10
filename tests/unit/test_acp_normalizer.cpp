#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>
#include <string>
#include <variant>
#include <vector>

#include "acp_backend.hpp"
#include "stream_json_backend.hpp"
#include "tool_format.hpp"

using namespace agy::core;
using namespace agy::render;
using namespace agy::transport;

TEST_CASE("AcpNormalizer maps session/update variants and merges tool_call_update", "[acp_normalizer]") {
    AcpNormalizer norm;

    SECTION("agent_thought_chunk and agent_message_chunk") {
        auto e1 = norm.normalize_line(R"({
            "jsonrpc":"2.0",
            "method":"session/update",
            "params":{"sessionId":"s1","update":{"sessionUpdate":"agent_thought_chunk","content":{"type":"text","text":"Thinking..."}}}
        })");
        REQUIRE(e1.size() == 1);
        REQUIRE(std::holds_alternative<ThoughtDelta>(e1[0]));
        REQUIRE(std::get<ThoughtDelta>(e1[0]).text == "Thinking...");

        // Fallback to update.kind when sessionUpdate is omitted
        auto e2 = norm.normalize_line(R"({
            "jsonrpc":"2.0",
            "method":"session/update",
            "params":{"sessionId":"s1","update":{"kind":"agent_message_chunk","content":{"type":"text","text":"Hello"}}}
        })");
        REQUIRE(e2.size() == 1);
        REQUIRE(std::holds_alternative<TextDelta>(e2[0]));
        REQUIRE(std::get<TextDelta>(e2[0]).text == "Hello");
    }

    SECTION("tool_call followed by incremental tool_call_update merges") {
        auto s = norm.normalize_line(R"({
            "jsonrpc":"2.0",
            "method":"session/update",
            "params":{"sessionId":"s1","update":{
                "sessionUpdate":"tool_call",
                "toolCallId":"tc-1",
                "title":"Read file",
                "name":"read_file",
                "kind":"read",
                "status":"pending",
                "locations":[{"path":"/tmp/foo.cpp","line":10}]
            }}
        })");
        REQUIRE(s.size() == 1);
        REQUIRE(std::holds_alternative<ToolStart>(s[0]));
        const auto& start = std::get<ToolStart>(s[0]);
        REQUIRE(start.tool_call_id == "tc-1");
        REQUIRE(start.title == "Read file");
        REQUIRE(start.kind == "read");
        REQUIRE(start.target == "/tmp/foo.cpp");

        auto u = norm.normalize_line(R"({
            "jsonrpc":"2.0",
            "method":"session/update",
            "params":{"sessionId":"s1","update":{
                "sessionUpdate":"tool_call_update",
                "toolCallId":"tc-1",
                "status":"in_progress",
                "content":[{"type":"content","content":{"type":"text","text":"line 1\n"}}]
            }}
        })");
        REQUIRE(u.size() == 1);
        REQUIRE(std::holds_alternative<ToolUpdate>(u[0]));
        REQUIRE(std::get<ToolUpdate>(u[0]).title == "Read file");
        REQUIRE(std::get<ToolUpdate>(u[0]).output_text == "line 1\n");

        auto d = norm.normalize_line(R"({
            "jsonrpc":"2.0",
            "method":"session/update",
            "params":{"sessionId":"s1","update":{
                "sessionUpdate":"tool_call_update",
                "toolCallId":"tc-1",
                "status":"completed",
                "content":[
                    {"type":"content","content":{"type":"text","text":"line 1\nline 2\n"}},
                    {"type":"diff","path":"/tmp/foo.cpp","oldText":"a","newText":"b"}
                ]
            }}
        })");
        REQUIRE(d.size() == 1);
        REQUIRE(std::holds_alternative<ToolDone>(d[0]));
        const auto& done = std::get<ToolDone>(d[0]);
        REQUIRE(done.tool_call_id == "tc-1");
        REQUIRE(done.status == "completed");
        REQUIRE(done.title == "Read file");
        REQUIRE(done.target == "/tmp/foo.cpp");
        REQUIRE(done.output_text == "line 1\nline 2\n");
        REQUIRE(done.diffs.size() == 1);
        REQUIRE(done.diffs[0].old_text == "a");
        REQUIRE(done.diffs[0].new_text == "b");
    }

    SECTION("plan, usage_update, and unknown update no-op") {
        auto p = norm.normalize_line(R"({
            "jsonrpc":"2.0",
            "method":"session/update",
            "params":{"sessionId":"s1","update":{
                "sessionUpdate":"plan",
                "entries":[{"content":"Step A","priority":"high","status":"in_progress"}]
            }}
        })");
        REQUIRE(p.size() == 1);
        REQUIRE(std::holds_alternative<PlanUpdate>(p[0]));
        REQUIRE(std::get<PlanUpdate>(p[0]).entries.size() == 1);
        REQUIRE(std::get<PlanUpdate>(p[0]).entries[0].content == "Step A");

        auto u = norm.normalize_line(R"({
            "jsonrpc":"2.0",
            "method":"session/update",
            "params":{"sessionId":"s1","update":{
                "sessionUpdate":"usage_update",
                "used":53000,
                "size":200000
            }}
        })");
        REQUIRE(u.size() == 1);
        REQUIRE(std::holds_alternative<UsageUpdate>(u[0]));
        REQUIRE(std::get<UsageUpdate>(u[0]).usage.context_used == 53000);
        REQUIRE(std::get<UsageUpdate>(u[0]).usage.context_size == 200000);

        auto unk = norm.normalize_line(R"({
            "jsonrpc":"2.0",
            "method":"session/update",
            "params":{"sessionId":"s1","update":{"sessionUpdate":"future_unknown_event","foo":123}}
        })");
        REQUIRE(unk.empty());
    }
}

TEST_CASE("AcpNormalizer captures session_info_update titles and session RPC responses", "[acp_normalizer]") {
    AcpNormalizer norm;

    auto title = norm.normalize_line(R"({
        "jsonrpc":"2.0",
        "method":"session/update",
        "params":{"sessionId":"s1","update":{
            "sessionUpdate":"session_info_update",
            "title":"Fix the parser bug"
        }}
    })");
    REQUIRE(title.size() == 1);
    REQUIRE(std::holds_alternative<SessionInfoUpdate>(title[0]));
    REQUIRE(std::get<SessionInfoUpdate>(title[0]).title == "Fix the parser bug");

    // `sessionTitle` and params-level title aliases.
    auto alias = norm.normalize_line(R"({
        "jsonrpc":"2.0",
        "method":"session/update",
        "params":{"sessionId":"s1","title":"Params title",
                  "update":{"sessionUpdate":"session_info","sessionTitle":"Alias title"}}
    })");
    REQUIRE(alias.size() == 1);
    REQUIRE(std::holds_alternative<SessionInfoUpdate>(alias[0]));
    REQUIRE(std::get<SessionInfoUpdate>(alias[0]).title == "Alias title");

    // session/list and session/load responses are backend RPC results, not
    // session/update notifications: the normalizer must not invent UI events.
    auto list = norm.normalize_line(R"({
        "jsonrpc":"2.0","id":9,
        "result":{"sessions":[{"sessionId":"s1","title":"Latest"}]}
    })");
    REQUIRE(list.empty());
    auto load = norm.normalize_line(R"({
        "jsonrpc":"2.0","id":10,
        "result":{"sessionId":"s1","availableModels":["model-a"]}
    })");
    REQUIRE(load.empty());
}

TEST_CASE("AcpNormalizer forwards server commands and thought-token usage aliases", "[acp_normalizer]") {
    AcpNormalizer norm;

    auto c = norm.normalize_line(R"({
        "jsonrpc":"2.0",
        "method":"session/update",
        "params":{"sessionId":"s1","update":{
            "sessionUpdate":"available_commands_update",
            "availableCommands":[
                {"name":"review","description":"Review the diff"},
                {"name":"test","description":"Run tests"}
            ]
        }}
    })");
    REQUIRE(c.size() == 1);
    REQUIRE(std::holds_alternative<AvailableCommandsUpdate>(c[0]));
    const auto& cmds = std::get<AvailableCommandsUpdate>(c[0]).commands;
    REQUIRE(cmds.size() == 2);
    REQUIRE(cmds[0].name == "review");
    REQUIRE(cmds[0].description == "Review the diff");
    REQUIRE(cmds[1].name == "test");

    auto u = norm.normalize_line(R"({
        "jsonrpc":"2.0",
        "method":"session/update",
        "params":{"sessionId":"s1","update":{
            "sessionUpdate":"usage_update",
            "usage":{"used":14000,"size":1000000,"thoughtTokens":72}
        }}
    })");
    REQUIRE(u.size() == 1);
    REQUIRE(std::holds_alternative<UsageUpdate>(u[0]));
    REQUIRE(std::get<UsageUpdate>(u[0]).usage.context_used == 14000);
    REQUIRE(std::get<UsageUpdate>(u[0]).usage.context_size == 1000000);
    REQUIRE(std::get<UsageUpdate>(u[0]).usage.thinking_tokens == 72);

    auto t = norm.normalize_line(R"({
        "jsonrpc":"2.0",
        "id":3,
        "result":{
            "stopReason":"end_turn",
            "usage":{"input_tokens":10,"output_tokens":2,"thoughtTokens":9}
        }
    })");
    REQUIRE(t.size() == 1);
    REQUIRE(std::holds_alternative<TurnComplete>(t[0]));
    REQUIRE(std::get<TurnComplete>(t[0]).usage.has_value());
    REQUIRE(std::get<TurnComplete>(t[0]).usage->thinking_tokens == 9);
}

TEST_CASE("discover_acp_config_ids resolves model, mode, and thought_level", "[acp_normalizer]") {
    const AcpConfigIds ids = discover_acp_config_ids(R"({
        "configOptions":[
            {"id":"model","category":"model","currentValue":"m1","options":[{"value":"m1"}]},
            {"id":"mode","category":"mode","currentValue":"default","options":[{"value":"default"}]},
            {"id":"thought_level","category":"thought_level","currentValue":"medium","options":[{"value":"low"},{"value":"medium"},{"value":"high"},{"value":"xhigh"}]}
        ]
    })");
    REQUIRE(ids.model == "model");
    REQUIRE(ids.mode == "mode");
    REQUIRE(ids.effort == "thought_level");

    const AcpConfigIds nested = discover_acp_config_ids(R"({
        "result":{"configOptions":[{"id":"custom-reasoning","category":"thought_level"}]}
    })");
    REQUIRE(nested.effort == "custom-reasoning");
}

TEST_CASE("Tool display normalization maps verbs, strips cwd, and dedupes targets", "[tool_format]") {
    REQUIRE(classify_tool("read_file", "", "read") == ToolVerb::read);
    REQUIRE(classify_tool("view_file", "", "read") == ToolVerb::read);
    REQUIRE(classify_tool("replace_file_content", "", "edit") == ToolVerb::edit);
    REQUIRE(classify_tool("multi_replace_file_content", "", "edit") == ToolVerb::edit);
    REQUIRE(classify_tool("write_to_file", "", "edit") == ToolVerb::write);
    REQUIRE(classify_tool("run_command", "", "execute") == ToolVerb::bash);
    REQUIRE(classify_tool("grep_search", "", "search") == ToolVerb::search);
    REQUIRE(classify_tool("find_by_name", "", "search") == ToolVerb::list);

    ToolInfo info;
    info.name = "read_file";
    info.title = "Read src/demo.cpp";
    info.kind = "read";
    info.target = "/home/dev/project/src/demo.cpp";
    const ToolDisplay shown =
        format_tool_display(info, "/home/dev/project");
    REQUIRE(shown.verb == ToolVerb::read);
    REQUIRE(shown.verb_label == "Read");
    REQUIRE(shown.target == "src/demo.cpp");

    ToolInfo dedupe;
    dedupe.name = "unknown_tool";
    dedupe.title = "Run command";
    dedupe.kind = "execute";
    dedupe.target = "Run command";
    const ToolDisplay d = format_tool_display(dedupe, "");
    REQUIRE(d.verb == ToolVerb::bash);
    REQUIRE(d.verb_label == "Bash");
    REQUIRE(d.target.empty());

    ToolInfo unknown;
    unknown.name = "mystery_tool";
    unknown.title = "frobnicate widget";
    unknown.kind = "other";
    const ToolDisplay u = format_tool_display(unknown, "");
    REQUIRE(u.verb == ToolVerb::other);
    REQUIRE(u.verb_label == "Frobnicate widget");
    REQUIRE(u.target.empty());
}

TEST_CASE("AcpNormalizer handles permission request and preserves int vs string rpc_id", "[acp_normalizer]") {
    AcpNormalizer norm;

    auto req_int = norm.normalize_line(R"({
        "jsonrpc":"2.0",
        "id":42,
        "method":"session/request_permission",
        "params":{
            "sessionId":"s1",
            "toolCall":{"toolCallId":"tc-9","title":"Run bash","kind":"execute","rawInput":{"command":"ls -la"}},
            "options":[
                {"optionId":"allow-once","name":"Allow once","kind":"allow_once"},
                {"optionId":"reject-once","name":"Deny","kind":"reject_once"}
            ]
        }
    })");
    REQUIRE(req_int.size() == 1);
    REQUIRE(std::holds_alternative<PermissionRequest>(req_int[0]));
    const auto& p1 = std::get<PermissionRequest>(req_int[0]);
    REQUIRE(std::holds_alternative<std::int64_t>(p1.rpc_id));
    REQUIRE(std::get<std::int64_t>(p1.rpc_id) == 42);
    REQUIRE(p1.options.size() == 2);

    const auto reply_selected = nlohmann::json::parse(
        AcpNormalizer::build_permission_reply_json(p1.rpc_id, "allow-once"));
    REQUIRE(reply_selected.at("id").is_number_integer());
    REQUIRE(reply_selected.at("id").get<std::int64_t>() == 42);
    REQUIRE(reply_selected.at("result").at("outcome").at("outcome") == "selected");
    REQUIRE(reply_selected.at("result").at("outcome").at("optionId") == "allow-once");

    auto req_str = norm.normalize_line(R"({
        "jsonrpc":"2.0",
        "id":"perm-abc",
        "method":"session/request_permission",
        "params":{
            "sessionId":"s1",
            "toolCall":{"toolCallId":"tc-10","title":"Edit file","kind":"edit"},
            "options":[{"optionId":"allow-once","name":"Allow once","kind":"allow_once"}]
        }
    })");
    REQUIRE(req_str.size() == 1);
    const auto& p2 = std::get<PermissionRequest>(req_str[0]);
    REQUIRE(std::holds_alternative<std::string>(p2.rpc_id));
    REQUIRE(std::get<std::string>(p2.rpc_id) == "perm-abc");

    const auto reply_cancelled = nlohmann::json::parse(
        AcpNormalizer::build_permission_reply_json(p2.rpc_id, std::nullopt));
    REQUIRE(reply_cancelled.at("id").is_string());
    REQUIRE(reply_cancelled.at("id").get<std::string>() == "perm-abc");
    REQUIRE(reply_cancelled.at("result").at("outcome").at("outcome") == "cancelled");
}

TEST_CASE("AcpNormalizer emits AuthRequired on JSON-RPC -32000", "[acp_normalizer]") {
    AcpNormalizer norm;
    auto ev = norm.normalize_line(R"({
        "jsonrpc":"2.0",
        "id":2,
        "error":{"code":-32000,"message":"Authentication required"}
    })");
    REQUIRE(ev.size() == 1);
    REQUIRE(std::holds_alternative<AuthRequired>(ev[0]));
    REQUIRE(std::get<AuthRequired>(ev[0]).message.find("agy acp --login") != std::string::npos);
}

TEST_CASE("StreamJsonNormalizer normalizes init, step_update, and result NDJSON events", "[stream_json]") {
    StreamJsonNormalizer norm;

    auto e_init = norm.normalize_line(R"({
        "event":"init",
        "conversation_id":"conv-123",
        "init":{"cwd":"/tmp","tools":["run_command"],"model":"gemini-4-hydrogen-xhigh","permission_mode":"request-review"}
    })");
    REQUIRE(e_init.size() == 1);
    REQUIRE(std::holds_alternative<SessionInit>(e_init[0]));
    REQUIRE(std::get<SessionInit>(e_init[0]).session_id == "conv-123");
    REQUIRE(std::get<SessionInit>(e_init[0]).model == "gemini-4-hydrogen-xhigh");

    auto e_delta = norm.normalize_line(R"({
        "event":"step_update",
        "step_update":{"conversation_id":"conv-123","step_index":2,"state":"ACTIVE","step_type":"agent_response","text_delta":"Hello "}
    })");
    REQUIRE(e_delta.size() == 1);
    REQUIRE(std::holds_alternative<TextDelta>(e_delta[0]));
    REQUIRE(std::get<TextDelta>(e_delta[0]).text == "Hello ");

    auto e_tool = norm.normalize_line(R"({
        "event":"step_update",
        "step_update":{
            "conversation_id":"conv-123",
            "step_index":3,
            "state":"DONE",
            "step_type":"tool",
            "tool_name":"run_command",
            "duration_seconds":0.2,
            "tool_info":{"name":"run_command","parameters":{"CommandLine":"echo hi"},"output":"hi\n"}
        }
    })");
    REQUIRE(e_tool.size() >= 1);
    bool saw_tool_done = false;
    for (const auto& ev : e_tool) {
        if (std::holds_alternative<ToolDone>(ev)) {
            saw_tool_done = true;
            REQUIRE(std::get<ToolDone>(ev).status == "completed");
            REQUIRE(std::get<ToolDone>(ev).output_text == "hi\n");
        }
    }
    REQUIRE(saw_tool_done);

    auto e_res = norm.normalize_line(R"({
        "event":"result",
        "result":{
            "conversation_id":"conv-123",
            "status":"SUCCESS",
            "response":"Hello world",
            "duration_seconds":1.25,
            "num_turns":1,
            "usage":{"input_tokens":100,"output_tokens":20,"thinking_tokens":5,"cache_read_tokens":40,"total_tokens":120}
        }
    })");
    REQUIRE(e_res.size() == 1);
    REQUIRE(std::holds_alternative<TurnComplete>(e_res[0]));
    const auto& tc = std::get<TurnComplete>(e_res[0]);
    REQUIRE(tc.stop_reason == "end_turn");
    REQUIRE(tc.usage.has_value());
    REQUIRE(tc.usage->input_tokens == 100);
    REQUIRE(tc.usage->output_tokens == 20);
    REQUIRE(tc.usage->cache_read_tokens == 40);
}
