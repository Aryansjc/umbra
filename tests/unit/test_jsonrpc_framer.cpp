#include <catch2/catch_test_macros.hpp>

#include <string>
#include <variant>
#include <vector>

#include "jsonrpc_framer.hpp"

using agy::transport::FrameJson;
using agy::transport::FrameWarning;
using agy::transport::JsonRpcFramer;
using agy::transport::ParsedFrame;

TEST_CASE("JsonRpcFramer handles 1-byte split frames across LF and CRLF", "[framer]") {
    JsonRpcFramer framer;
    const std::string input =
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"ok\":true}}\n"
        "{\"jsonrpc\":\"2.0\",\"id\":\"str-2\",\"method\":\"session/update\"}\r\n";

    std::vector<ParsedFrame> frames;
    for (char ch : input) {
        auto part = framer.feed(std::string_view(&ch, 1));
        frames.insert(frames.end(),
                      std::make_move_iterator(part.begin()),
                      std::make_move_iterator(part.end()));
    }
    auto tail = framer.finish();
    REQUIRE(tail.empty());
    REQUIRE(frames.size() == 2);

    REQUIRE(std::holds_alternative<FrameJson>(frames[0]));
    const auto& f0 = std::get<FrameJson>(frames[0]);
    REQUIRE(f0.value.at("id").is_number_integer());
    REQUIRE(f0.value.at("id").get<int>() == 1);

    REQUIRE(std::holds_alternative<FrameJson>(frames[1]));
    const auto& f1 = std::get<FrameJson>(frames[1]);
    REQUIRE(f1.value.at("id").is_string());
    REQUIRE(f1.value.at("id").get<std::string>() == "str-2");
}

TEST_CASE("JsonRpcFramer splits 5 concatenated frames in one chunk", "[framer]") {
    JsonRpcFramer framer;
    const std::string chunk =
        "{\"id\":1}\n"
        "{\"id\":2}\r\n"
        "{\"id\":3}\n"
        "{\"id\":\"four\"}\r\n"
        "{\"id\":5}\n";

    const auto frames = framer.feed(chunk);
    REQUIRE(frames.size() == 5);
    REQUIRE(std::get<FrameJson>(frames[0]).value.at("id").get<int>() == 1);
    REQUIRE(std::get<FrameJson>(frames[2]).value.at("id").get<int>() == 3);
    REQUIRE(std::get<FrameJson>(frames[3]).value.at("id").get<std::string>() == "four");
    REQUIRE(std::get<FrameJson>(frames[4]).value.at("id").get<int>() == 5);
}

TEST_CASE("JsonRpcFramer recovers cleanly after malformed JSON", "[framer]") {
    JsonRpcFramer framer;
    const std::string chunk =
        "{this is not valid json\n"
        "{\"jsonrpc\":\"2.0\",\"id\":7,\"result\":{}}\n";

    const auto frames = framer.feed(chunk);
    REQUIRE(frames.size() == 2);
    REQUIRE(std::holds_alternative<FrameWarning>(frames[0]));
    REQUIRE(std::holds_alternative<FrameJson>(frames[1]));
    REQUIRE(std::get<FrameJson>(frames[1]).value.at("id").get<int>() == 7);
}

TEST_CASE("JsonRpcFramer rejects >16MB frame without crash and parses subsequent frames", "[framer]") {
    JsonRpcFramer framer;
    const std::size_t oversized = JsonRpcFramer::kMaxFrameBytes + 1024;

    std::vector<ParsedFrame> frames;
    const std::string chunk(1024 * 1024, 'x');
    for (std::size_t sent = 0; sent < oversized; sent += chunk.size()) {
        auto part = framer.feed(chunk);
        frames.insert(frames.end(),
                      std::make_move_iterator(part.begin()),
                      std::make_move_iterator(part.end()));
    }
    auto end_of_bad = framer.feed("\n{\"jsonrpc\":\"2.0\",\"id\":99}\n");
    frames.insert(frames.end(),
                  std::make_move_iterator(end_of_bad.begin()),
                  std::make_move_iterator(end_of_bad.end()));

    REQUIRE(frames.size() == 2);
    REQUIRE(std::holds_alternative<FrameWarning>(frames[0]));
    REQUIRE(std::holds_alternative<FrameJson>(frames[1]));
    REQUIRE(std::get<FrameJson>(frames[1]).value.at("id").get<int>() == 99);
}
