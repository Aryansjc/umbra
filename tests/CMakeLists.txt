add_executable(mock_agy mock/mock_agy.cpp)
target_link_libraries(mock_agy PRIVATE nlohmann_json::nlohmann_json)
agy_configure_target(mock_agy)

add_executable(unit_tests
    unit/test_jsonrpc_framer.cpp
    unit/test_acp_normalizer.cpp
    unit/test_utf8_width.cpp
    unit/test_markdown_stream.cpp
    unit/test_diff_formatter.cpp
    unit/test_config.cpp
    unit/test_osc.cpp
    unit/test_renderer.cpp
    unit/test_screen_buffer.cpp
    unit/test_tui_layout.cpp
    unit/test_tui_overlay.cpp
    unit/test_activity_aggregator.cpp
    unit/test_syntax_highlight.cpp
    unit/test_fuzz_robustness.cpp
)
target_link_libraries(unit_tests
    PRIVATE
        Catch2::Catch2WithMain
        agy_core
        agy_config
        agy_transport
        agy_render
        nlohmann_json::nlohmann_json
)
agy_configure_target(unit_tests)
catch_discover_tests(unit_tests)

add_executable(integration_tests
    integration/test_acp_integration.cpp
)
target_link_libraries(integration_tests
    PRIVATE
        Catch2::Catch2WithMain
        agy_core
        agy_config
        agy_transport
        nlohmann_json::nlohmann_json
)
target_compile_definitions(integration_tests
    PRIVATE
        AGY_LITE_BIN="$<TARGET_FILE:agy-lite>"
        MOCK_AGY_BIN="$<TARGET_FILE:mock_agy>"
)
add_dependencies(integration_tests agy-lite mock_agy)
agy_configure_target(integration_tests)
catch_discover_tests(integration_tests)

add_executable(tui_frame_bench perf/tui_frame_bench.cpp)
target_link_libraries(tui_frame_bench PRIVATE agy_render)
agy_configure_target(tui_frame_bench)

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(
        NAME visual_golden
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/visual/verify_pty_golden.py
                $<TARGET_FILE:agy-lite>
    )
    add_test(
        NAME repl_pty
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_repl_pty.py
                --agy $<TARGET_FILE:agy-lite>
                --mock $<TARGET_FILE:mock_agy>
    )
    set_tests_properties(visual_golden repl_pty PROPERTIES
        LABELS "pty;visual"
        TIMEOUT 300
    )
endif()
