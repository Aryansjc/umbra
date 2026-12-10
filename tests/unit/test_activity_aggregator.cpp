#include <catch2/catch_test_macros.hpp>

#include <string>

#include "transcript.hpp"
#include "tui_layout.hpp"
#include "tui_renderer.hpp"

using namespace agy::core;
using namespace agy::render;

namespace {

ToolDone read_done() {
    ToolDone done;
    done.tool_call_id = "t1";
    done.status = "completed";
    done.title = "Read src/a.cpp";
    done.kind = "read";
    done.target = "src/a.cpp";
    done.output_text = "line one\nline two";
    done.has_output = true;
    return done;
}

ToolDone edit_done() {
    ToolDone done;
    done.tool_call_id = "t2";
    done.status = "completed";
    done.title = "Edit src/a.cpp";
    done.kind = "edit";
    done.target = "src/a.cpp";
    ToolDiff diff;
    diff.path = "src/a.cpp";
    diff.old_text = "int a = 1;\n";
    diff.new_text = "int a = 42;\n";
    diff.has_old_text = true;
    done.diffs.push_back(diff);
    return done;
}

}  // namespace

TEST_CASE("Activity count pluralization matches OpenCode strings", "[activity]") {
    REQUIRE(format_activity_counts(ActivityCounts{0, 0, 1, 0}) == "1 thought");
    REQUIRE(format_activity_counts(ActivityCounts{2, 0, 2, 2}) ==
            "2 commands, 2 thoughts, 2 tools");
    REQUIRE(format_activity_counts(ActivityCounts{13, 0, 16, 3}) ==
            "13 commands, 16 thoughts, 3 tools");
    REQUIRE(format_activity_counts(ActivityCounts{1, 1, 2, 0}) ==
            "1 command, 1 edit, 2 thoughts");
    REQUIRE(format_activity_counts(ActivityCounts{}).empty());
}

TEST_CASE("Transcript groups thoughts and tools into one activity block", "[activity]") {
    Transcript t("/repo");
    t.append_user("Fix the bug");

    t.begin_thought();
    t.append_thought_delta("Reading the file ");
    t.append_thought_delta("first.");
    t.end_thought();
    t.add_tool_done(read_done());
    t.add_tool_done(edit_done());

    const auto& blocks = t.blocks();
    REQUIRE(blocks.size() == 2);
    REQUIRE(blocks[0].kind == TranscriptBlock::Kind::user);
    REQUIRE(blocks[1].kind == TranscriptBlock::Kind::activity);
    REQUIRE(blocks[1].items.size() == 3);
    const ActivityCounts counts = blocks[1].counts();
    REQUIRE(counts.thoughts == 1);
    REQUIRE(counts.tools == 1);
    REQUIRE(counts.edits == 1);
    REQUIRE(format_activity_counts(counts) == "1 edit, 1 thought, 1 tool");

    REQUIRE(t.modified_files().size() == 1);
    REQUIRE(t.modified_files()[0].path == "src/a.cpp");
    REQUIRE(t.modified_files()[0].added == 1);
    REQUIRE(t.modified_files()[0].removed == 1);
}

TEST_CASE("Assistant prose breaks activity groups", "[activity]") {
    Transcript t("/repo");
    t.begin_thought();
    t.append_thought_delta("plan");
    t.append_assistant_delta("Here is the answer.");
    t.add_tool_done(read_done());

    REQUIRE(t.blocks().size() == 3);
    REQUIRE(t.blocks()[0].kind == TranscriptBlock::Kind::activity);
    REQUIRE(t.blocks()[1].kind == TranscriptBlock::Kind::assistant);
    REQUIRE(t.blocks()[2].kind == TranscriptBlock::Kind::activity);
    REQUIRE(t.blocks()[2].counts().tools == 1);
}

TEST_CASE("Transcript expansion toggles activity groups by id", "[activity]") {
    Transcript t("/repo");
    t.add_tool_done(read_done());
    const std::size_t id = t.blocks().front().id;
    REQUIRE(t.latest_activity() != nullptr);
    REQUIRE_FALSE(t.latest_activity()->expanded);
    REQUIRE(t.expand_activity(id));
    REQUIRE(t.latest_activity()->expanded);
    REQUIRE(t.collapse_activity(id));
    REQUIRE_FALSE(t.latest_activity()->expanded);
    REQUIRE(t.toggle_latest_activity());
    REQUIRE(t.latest_activity()->expanded);
    REQUIRE_FALSE(t.expand_activity(9999));
}

TEST_CASE("Turn footer computes tokens per second", "[activity]") {
    Transcript t("/repo");
    UsageInfo usage;
    usage.output_tokens = 100;
    t.append_turn_footer(TurnMode::build, "gemini-pro", 2.0, usage);
    REQUIRE(t.blocks().size() == 1);
    const TranscriptBlock& footer = t.blocks().front();
    REQUIRE(footer.kind == TranscriptBlock::Kind::footer);
    REQUIRE(footer.elapsed_s == 2.0);
    REQUIRE(footer.tok_per_sec == 50.0);

    UsageInfo no_output;
    t.append_turn_footer(TurnMode::plan, "gemini-pro", 1.0, no_output);
    REQUIRE(t.blocks().back().tok_per_sec == 0.0);
    REQUIRE(t.turn_count() == 2);
    REQUIRE(t.latest_footer() != nullptr);
}

TEST_CASE("Transcript caps retained blocks and sanitizes terminal escapes", "[activity]") {
    Transcript t("/repo");
    for (std::size_t i = 0; i < Transcript::kMaxBlocks + 25; ++i) {
        t.append_user("\x1b[31mquestion\x1b[0m " + std::to_string(i));
    }
    REQUIRE(t.blocks().size() <= Transcript::kMaxBlocks);
    REQUIRE(t.blocks().front().text.find('\x1b') == std::string::npos);
    t.clear();
    REQUIRE(t.blocks().empty());
    REQUIRE(t.modified_files().empty());
}
