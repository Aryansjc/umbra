#include <catch2/catch_test_macros.hpp>

#include <string>

#include "renderer.hpp"
#include "session_store.hpp"

using namespace agy::core;
using namespace agy::render;

namespace {

agy::config::Config plain_config() {
    agy::config::Config cfg;
    cfg.theme = "none";
    cfg.collapse_thinking = true;
    return cfg;
}

}  // namespace

TEST_CASE("Renderer renders prompt bar, answer lane, and compact footer", "[renderer]") {
    StringOutputSink sink;
    SessionStore store;
    Renderer renderer(sink, store, plain_config(), 80, false);

    renderer.handle_event(UserPrompt{"hi", 0});
    renderer.handle_event(TextDelta{
        "Hello **world** and [docs](file:///secret/x.md).\n", 10});

    UsageInfo usage;
    usage.input_tokens = 16300;
    usage.output_tokens = 200;
    usage.cache_read_tokens = 10400;
    usage.thinking_tokens = 72;
    usage.context_used = 14000;
    usage.context_size = 1000000;
    usage.has_token_breakdown = true;
    renderer.handle_event(
        TurnComplete{"end_turn", 11900, usage, "gemini-4-hydrogen", "", 12000});

    const std::string& out = sink.str();
    REQUIRE(out.find("❯ hi\n") != std::string::npos);
    REQUIRE(out.find("● Hello world and docs.") != std::string::npos);
    REQUIRE(out.find("file:///") == std::string::npos);
    REQUIRE(out.find("https://") == std::string::npos);
    REQUIRE(out.find("∴ Thought  (Ctrl+O or /expand #1)") != std::string::npos);
    REQUIRE(
        out.find(
            "  ✓ 11.9s · 0 tools · 16.3k in / 200 out / 10.4k cache · 72 thought "
            "· ctx 1.4% · gemini-4-hydrogen") != std::string::npos);

    // Exactly one blank line between prompt, answer, thinking, and footer.
    REQUIRE(out.find("❯ hi\n\n● ") != std::string::npos);
    REQUIRE(out.find("docs.\n\n∴ ") != std::string::npos);
    REQUIRE(out.find("(Ctrl+O or /expand #1)\n\n  ✓") != std::string::npos);

    // The non-streamed thought note is retrievable via /expand-style rendering.
    const auto step = store.latest_step();
    REQUIRE(step.has_value());
    renderer.render_expanded_step(*step);
    REQUIRE(
        sink.str().find("∴ Used 72 thinking tokens (not streamed by server)") !=
        std::string::npos);
}

TEST_CASE("Renderer collapses Read output and aligns tool results", "[renderer]") {
    StringOutputSink sink;
    SessionStore store;
    Renderer renderer(sink, store, plain_config(), 80, false);
    renderer.set_cwd("/workspace");

    renderer.handle_event(UserPrompt{"read it", 0});
    ToolStart start;
    start.tool_call_id = "t1";
    start.title = "Read src/demo.cpp";
    start.name = "read_file";
    start.kind = "read";
    start.target = "/workspace/src/demo.cpp";
    renderer.handle_event(start);

    std::string content;
    for (int i = 1; i <= 103; ++i) {
        content += "line " + std::to_string(i) + ": secret content\n";
    }
    ToolDone done;
    done.tool_call_id = "t1";
    done.status = "completed";
    done.title = "Read src/demo.cpp";
    done.kind = "read";
    done.target = "/workspace/src/demo.cpp";
    done.output_text = content;
    done.has_output = true;
    renderer.handle_event(done);
    renderer.handle_event(
        TurnComplete{"end_turn", 1400, std::nullopt, "m", "", 5000});

    const std::string& out = sink.str();
    REQUIRE(out.find("● Read(src/demo.cpp)") != std::string::npos);
    REQUIRE(out.find("  ⎿  Read 103 lines  (Ctrl+O or /expand #1)") != std::string::npos);
    REQUIRE(out.find("secret content") == std::string::npos);
    REQUIRE(out.find("  ✓ 1.4s · 1 tool") != std::string::npos);
}

TEST_CASE("Renderer permission gate uses the amber bar and audit line", "[renderer]") {
    StringOutputSink sink;
    SessionStore store;
    Renderer renderer(sink, store, plain_config(), 80, false);

    PermissionRequest req;
    req.tool_title = "Run echo approved";
    req.tool_kind = "execute";
    req.preview = "echo approved";
    PermissionOption once;
    once.option_id = "allow-once";
    once.name = "Allow once";
    once.kind = "allow_once";
    req.options.push_back(once);

    renderer.render_permission_prompt(req);
    const std::string& out = sink.str();
    REQUIRE(out.find("┃ Permission Required · Bash(echo approved)") != std::string::npos);
    REQUIRE(
        out.find(
            "┃ [y] Allow once   [a] Allow always   [n] Deny   "
            "[v] Full preview   [Esc] Cancel") != std::string::npos);

    renderer.commit_permission_audit("✓ Allowed (once)");
    REQUIRE(sink.str().find("  ⎿  ✓ Allowed (once)") != std::string::npos);
}
