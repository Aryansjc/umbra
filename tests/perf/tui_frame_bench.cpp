#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "events.hpp"
#include "screen_buffer.hpp"
#include "transcript.hpp"
#include "tui_renderer.hpp"

namespace {

using Clock = std::chrono::steady_clock;
using agy::core::ToolDone;
using agy::core::ToolStart;
using agy::core::UsageInfo;

constexpr std::size_t kCols = 160;
constexpr std::size_t kRows = 50;
constexpr int kIterations = 400;

std::string numbered_output(std::size_t lines) {
    std::string out;
    for (std::size_t i = 1; i <= lines; ++i) {
        out.append("tool output line ");
        out.append(std::to_string(i));
        out.append(": 0123456789abcdef\n");
    }
    return out;
}

agy::render::Transcript build_transcript() {
    agy::render::Transcript transcript("/home/bench/project");
    for (int turn = 0; turn < 16; ++turn) {
        transcript.append_user(
            "Refactor the parser, keep the streaming contract, and explain the "
            "trade-offs in the final answer.");
        for (int line = 0; line < 5; ++line) {
            transcript.append_assistant_delta(
                "A paragraph with **bold text**, `inline code`, a [link](https://example.com) "
                "and enough words to wrap across the ninety-column reading lane.\n");
        }
        transcript.begin_thought();
        transcript.append_thought_delta(
            "Inspecting the call graph before changing the ownership model. ");
        transcript.end_thought();

        ToolStart start;
        start.tool_call_id = "tc-" + std::to_string(turn);
        start.title = "Read src/parser.cpp";
        start.name = "read_file";
        start.kind = "read";
        transcript.add_tool_start(start);

        ToolDone done;
        done.tool_call_id = start.tool_call_id;
        done.title = start.title;
        done.kind = "read";
        done.status = "completed";
        done.output_text = numbered_output(60);
        done.has_output = true;
        transcript.add_tool_done(done);

        UsageInfo usage;
        usage.input_tokens = 12000 + turn;
        usage.output_tokens = 900 + turn;
        usage.cache_read_tokens = 6400;
        usage.thinking_tokens = 320;
        usage.context_used = 15000;
        usage.context_size = 200000;
        transcript.append_turn_footer(
            agy::render::TurnMode::build, "gemini-2.5-pro", 1.25, usage);
    }
    return transcript;
}

}  // namespace

int main() {
    const agy::render::Transcript transcript = build_transcript();
    agy::render::TuiRenderer renderer;
    agy::render::ScreenBuffer screen(kCols, kRows);
    agy::render::StringOutputSink sink;

    agy::render::TuiViewState view;
    view.cwd = "/home/bench/project";
    view.model = "gemini-2.5-pro";
    view.context_used = 15000;
    view.context_size = 200000;
    view.sidebar_enabled = true;

    std::vector<double> samples;
    samples.reserve(kIterations);
    for (int iteration = 0; iteration < kIterations; ++iteration) {
        // Force the worst case: every cell is dirty and presented.
        screen.invalidate();
        const auto begin = Clock::now();
        const agy::render::TuiFrameInfo info =
            renderer.draw(screen, transcript, view);
        (void)screen.present(sink);
        const auto end = Clock::now();
        samples.push_back(
            std::chrono::duration<double, std::milli>(end - begin).count());
        sink.clear();
        view.scroll_lines =
            (view.scroll_lines + 3) % (info.max_scroll + 1);
    }

    std::sort(samples.begin(), samples.end());
    const double median = samples[samples.size() / 2];
    const double p95 =
        samples[static_cast<std::size_t>(samples.size() * 95 / 100)];
    std::cout.precision(3);
    std::cout << std::fixed;
    std::cout << "FRAME_MEDIAN_MS=" << median << '\n';
    std::cout << "FRAME_P95_MS=" << p95 << '\n';
    return 0;
}
