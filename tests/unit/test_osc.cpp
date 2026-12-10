#include <catch2/catch_test_macros.hpp>

#include <string>

#include "osc.hpp"

using namespace agy::core;

TEST_CASE("OSC titles strip escapes and control bytes", "[osc]") {
    const std::string raw = "evil\x1b]0;stripped\x07 title\nwith\ttabs\x1b[31m";
    const std::string cleaned = sanitize_osc_title(raw);
    REQUIRE(cleaned.find('\x1b') == std::string::npos);
    REQUIRE(cleaned.find('\x07') == std::string::npos);
    REQUIRE(cleaned.find('\n') == std::string::npos);
    REQUIRE(cleaned.find('\t') == std::string::npos);
    REQUIRE(cleaned.find("evil") != std::string::npos);
    REQUIRE(cleaned.find("stripped") == std::string::npos);
    REQUIRE(cleaned.find("title with tabs") != std::string::npos);
}

TEST_CASE("OSC title payload caps at 240 bytes and preserves UTF-8", "[osc]") {
    std::string long_title;
    for (int i = 0; i < 100; ++i) {
        long_title += "ab";
    }
    long_title += "\xE2\x9C\x93";
    const std::string cleaned = sanitize_osc_title(long_title);
    REQUIRE(cleaned.size() <= kMaxOscTitleBytes);
    REQUIRE(cleaned.find("\xE2\x9C\x93") != std::string::npos);
}

TEST_CASE("make_osc_title builds a safe OSC 0 sequence", "[osc]") {
    const std::string seq = make_osc_title("Session \x1b[2Jname\x07");
    REQUIRE(seq.rfind("\x1b]0;agy-lite", 0) == 0);
    REQUIRE(seq.back() == '\x07');
    const std::string payload = seq.substr(8, seq.size() - 9);
    REQUIRE(payload.find('\x1b') == std::string::npos);
    REQUIRE(payload.find('\x07') == std::string::npos);
    REQUIRE(payload.find("Session") != std::string::npos);
    REQUIRE(payload.find("name") != std::string::npos);
    REQUIRE(make_osc_title("").find("\x1b]0;agy-lite\x07") != std::string::npos);
    REQUIRE(make_osc_title_reset() == "\x1b]0;agy-lite\x07");
    REQUIRE(make_osc2_title("x").rfind("\x1b]2;agy-lite", 0) == 0);
}

TEST_CASE("C1 control bytes never reach OSC title output", "[osc]") {
    const std::string raw = "a\xC2\x85" "b\xC2\x9B" "31mc";
    const std::string cleaned = sanitize_osc_title(raw);
    REQUIRE(cleaned.find("\xC2\x85") == std::string::npos);
    REQUIRE(cleaned.find("\xC2\x9B") == std::string::npos);
    REQUIRE(cleaned.find('a') != std::string::npos);
    REQUIRE(cleaned.find('c') != std::string::npos);
}
