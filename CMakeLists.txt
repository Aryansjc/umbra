cmake_minimum_required(VERSION 3.20)
project(agy-lite VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(AGY_ENABLE_ASAN "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(AGY_BUILD_TESTS "Build unit and integration tests" ON)
option(AGY_ENABLE_LTO "Enable interprocedural optimization when supported" OFF)

# Git-stamped --version. Works without a repository (empty stamp).
set(AGY_GIT_SHA "" CACHE STRING "Git commit stamp embedded in --version")
if(NOT AGY_GIT_SHA)
    find_package(Git QUIET)
    if(Git_FOUND)
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            OUTPUT_VARIABLE _agy_git_sha
            OUTPUT_STRIP_TRAILING_WHITESPACE
            RESULT_VARIABLE _agy_git_rc
            ERROR_QUIET
        )
        if(_agy_git_rc EQUAL 0)
            set(AGY_GIT_SHA "${_agy_git_sha}")
        endif()
    endif()
endif()

include(FetchContent)

FetchContent_Declare(
    nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(nlohmann_json)

if(AGY_BUILD_TESTS)
    FetchContent_Declare(
        Catch2
        URL https://github.com/catchorg/Catch2/archive/refs/tags/v3.7.1.tar.gz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(Catch2)
    list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")
endif()

set(AGY_WARN_FLAGS
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wconversion
    -Wsign-conversion
)

function(agy_configure_target target_name)
    target_compile_features(${target_name} PUBLIC cxx_std_17)
    target_compile_options(${target_name} PRIVATE ${AGY_WARN_FLAGS})
    if(AGY_ENABLE_ASAN)
        target_compile_options(${target_name} PRIVATE
            -fsanitize=address,undefined
            -fno-sanitize-recover=all
            -fno-omit-frame-pointer
            -g
            -O1
        )
        target_link_options(${target_name} PRIVATE
            -fsanitize=address,undefined
            -fno-sanitize-recover=all
        )
    endif()
endfunction()

# ---------------------------------------------------------------------------
# Layer 1: agy_core (no internal deps; pure types, UiEvent, ring buffers, UTF-8)
# ---------------------------------------------------------------------------
add_library(agy_core STATIC
    src/core/session_store.cpp
    src/core/utf8_width.cpp
    src/core/osc.cpp
)
target_include_directories(agy_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/core)
agy_configure_target(agy_core)

# ---------------------------------------------------------------------------
# Layer 2a: agy_config (links: agy_core)
# ---------------------------------------------------------------------------
add_library(agy_config STATIC
    src/config/config.cpp
    src/config/theme.cpp
)
target_include_directories(agy_config PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/config)
target_link_libraries(agy_config PUBLIC agy_core)
agy_configure_target(agy_config)

# ---------------------------------------------------------------------------
# Layer 2b: agy_transport (links: agy_core, PRIVATE nlohmann_json)
# ---------------------------------------------------------------------------
add_library(agy_transport STATIC
    src/transport/process_pipe.cpp
    src/transport/jsonrpc_framer.cpp
    src/transport/acp_backend.cpp
    src/transport/stream_json_backend.cpp
    src/transport/replay_backend.cpp
)
target_include_directories(agy_transport PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/transport)
target_link_libraries(agy_transport
    PUBLIC  agy_core
    PRIVATE nlohmann_json::nlohmann_json
)
agy_configure_target(agy_transport)

# ---------------------------------------------------------------------------
# Layer 2c: agy_render (links: agy_core, agy_config)
# ZERO dependency on agy_transport or nlohmann_json!
# ---------------------------------------------------------------------------
add_library(agy_render STATIC
    src/render/ansi_region.cpp
    src/render/screen_buffer.cpp
    src/render/tui_layout.cpp
    src/render/syntax_highlight.cpp
    src/render/transcript.cpp
    src/render/command_palette.cpp
    src/render/tui_overlay.cpp
    src/render/tui_renderer.cpp
    src/render/markdown_stream.cpp
    src/render/diff_formatter.cpp
    src/render/tool_format.cpp
    src/render/renderer.cpp
)
target_include_directories(agy_render PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/render)
target_link_libraries(agy_render PUBLIC agy_core agy_config)
agy_configure_target(agy_render)

# ---------------------------------------------------------------------------
# Layer 3: agy_app (links: agy_core, agy_config, agy_transport, agy_render)
# ---------------------------------------------------------------------------
add_library(agy_app STATIC
    src/app/term_guard.cpp
    src/app/line_editor.cpp
    src/app/tui_input.cpp
    src/app/tui_app.cpp
    src/app/commands.cpp
    src/app/repl.cpp
)
target_include_directories(agy_app PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/app)
target_link_libraries(agy_app PUBLIC agy_core agy_config agy_transport agy_render)
agy_configure_target(agy_app)

# ---------------------------------------------------------------------------
# Executable: agy-lite
# ---------------------------------------------------------------------------
add_executable(agy-lite src/main.cpp)
target_link_libraries(agy-lite PRIVATE agy_app)
target_compile_definitions(agy-lite PRIVATE AGY_GIT_SHA="${AGY_GIT_SHA}")
agy_configure_target(agy-lite)

install(TARGETS agy-lite RUNTIME DESTINATION bin)

if(AGY_ENABLE_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT _agy_ipo_ok OUTPUT _agy_ipo_err)
    if(_agy_ipo_ok)
        foreach(_agy_target agy_core agy_config agy_transport agy_render agy_app agy-lite)
            set_property(TARGET ${_agy_target} PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
        endforeach()
    else()
        message(STATUS "IPO/LTO unavailable: ${_agy_ipo_err}")
    endif()
endif()

if(AGY_BUILD_TESTS)
    enable_testing()
    include(CTest)
    include(Catch)
    add_subdirectory(tests)
endif()
