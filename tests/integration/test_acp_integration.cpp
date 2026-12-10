#include <catch2/catch_test_macros.hpp>

#include <dirent.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <variant>
#include <vector>

#include "acp_backend.hpp"
#include "process_pipe.hpp"
#include "replay_backend.hpp"
#include "session_store.hpp"
#include "stream_json_backend.hpp"

using namespace agy::core;
using namespace agy::transport;

namespace {

class ScopedEnv {
public:
    ScopedEnv(std::string key, std::string value) : key_(std::move(key)) {
        const char* prev = std::getenv(key_.c_str());
        if (prev != nullptr) {
            had_prev_ = true;
            prev_ = prev;
        }
        ::setenv(key_.c_str(), value.c_str(), 1);
    }
    ~ScopedEnv() {
        if (had_prev_) {
            ::setenv(key_.c_str(), prev_.c_str(), 1);
        } else {
            ::unsetenv(key_.c_str());
        }
    }

private:
    std::string key_;
    bool had_prev_{false};
    std::string prev_;
};

std::size_t count_open_fds() {
    std::size_t count = 0;
    DIR* dir = ::opendir("/proc/self/fd");
    if (dir == nullptr) {
        return 0;
    }
    while (struct dirent* ent = ::readdir(dir)) {
        if (ent->d_name[0] != '.') {
            ++count;
        }
    }
    ::closedir(dir);
    return count;
}

template <typename Pred>
std::vector<UiEvent> pump_until(
    IBackend& backend,
    SessionStore& store,
    Pred done_pred,
    int timeout_ms = 3000) {
    std::vector<UiEvent> events;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);

    while (!done_pred(events)) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            break;
        }
        const int rem_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());

        std::vector<struct pollfd> pfds;
        for (int fd : backend.poll_read_fds()) {
            if (fd >= 0) {
                pfds.push_back({fd, POLLIN, 0});
            }
        }
        const int wfd = backend.poll_write_fd();
        if (wfd >= 0) {
            pfds.push_back({wfd, POLLOUT, 0});
        }

        const int b_to = backend.poll_timeout_ms();
        const int wait_ms = (b_to >= 0 && b_to < rem_ms) ? b_to : rem_ms;

        if (!pfds.empty()) {
            const int rc = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), wait_ms);
            if (rc > 0) {
                for (const auto& p : pfds) {
                    if (p.revents != 0) {
                        backend.on_fd_ready(
                            p.fd,
                            p.revents,
                            [&](UiEvent ev) { events.push_back(std::move(ev)); },
                            [&](std::string_view line) { store.push_stderr_line(line); });
                    }
                }
            }
        }
        backend.tick([&](UiEvent ev) { events.push_back(std::move(ev)); });
        if (!backend.is_alive() && backend.poll_read_fds().empty()) {
            break;
        }
    }
    return events;
}

}  // namespace

TEST_CASE("Scenario 1: preflight_fail returns false on non-zero acp --help", "[integration]") {
    ScopedEnv env("MOCK_SCENARIO", "preflight_fail");
    std::string err;
    REQUIRE_FALSE(run_acp_preflight(MOCK_AGY_BIN, err, 5000));
}

TEST_CASE("Scenario 2: basic_stream completes handshake and streams UTF-8 + usage", "[integration]") {
    const std::size_t fds_before = count_open_fds();
    {
        ScopedEnv env("MOCK_SCENARIO", "basic_stream");
        BackendOptions opts;
        opts.agy_bin = MOCK_AGY_BIN;
        opts.cwd = std::filesystem::current_path().string();

        AcpBackend backend(opts);
        SessionStore store;
        std::string err;
        REQUIRE(backend.start(err));
        REQUIRE(backend.send_prompt("hello"));

        const auto events = pump_until(backend, store, [](const std::vector<UiEvent>& evs) {
            for (const auto& e : evs) {
                if (std::holds_alternative<TurnComplete>(e)) {
                    return true;
                }
            }
            return false;
        });

        bool saw_init = false;
        bool saw_turn_done = false;
        std::string thoughts;
        std::string text;
        std::vector<std::string> available_models;
        for (const auto& e : events) {
            if (std::holds_alternative<SessionInit>(e)) {
                saw_init = true;
                available_models = std::get<SessionInit>(e).available_models;
            }
            if (std::holds_alternative<ThoughtDelta>(e)) thoughts += std::get<ThoughtDelta>(e).text;
            if (std::holds_alternative<TextDelta>(e)) text += std::get<TextDelta>(e).text;
            if (std::holds_alternative<TurnComplete>(e)) saw_turn_done = true;
        }
        REQUIRE(saw_init);
        REQUIRE(saw_turn_done);
        REQUIRE(available_models ==
                std::vector<std::string>{"mock-model-a", "mock-model-b", "mock-model-c"});
        REQUIRE(thoughts == "Let me think step by step.");
        REQUIRE(text.find("日本語") != std::string::npos);

        const auto pid = backend.child_pid();
        backend.stop();
        if (pid.has_value()) {
            int st = 0;
            REQUIRE(::waitpid(*pid, &st, WNOHANG) <= 0);
        }
    }
    REQUIRE(count_open_fds() == fds_before);
}

TEST_CASE("Scenario 3: tool_lifecycle_and_diff captures Read 60 lines, Edit diff, failed Bash", "[integration]") {
    ScopedEnv env("MOCK_SCENARIO", "tool_lifecycle_and_diff");
    BackendOptions opts;
    opts.agy_bin = MOCK_AGY_BIN;
    opts.cwd = std::filesystem::current_path().string();

    AcpBackend backend(opts);
    SessionStore store;
    std::string err;
    REQUIRE(backend.start(err));
    REQUIRE(backend.send_prompt("tools"));

    const auto events = pump_until(backend, store, [](const std::vector<UiEvent>& evs) {
        for (const auto& e : evs) {
            if (std::holds_alternative<TurnComplete>(e)) return true;
        }
        return false;
    });

    int done_count = 0;
    bool saw_diff = false;
    bool saw_failed = false;
    for (const auto& e : events) {
        if (std::holds_alternative<ToolDone>(e)) {
            ++done_count;
            const auto& td = std::get<ToolDone>(e);
            if (!td.diffs.empty()) saw_diff = true;
            if (td.status == "failed") saw_failed = true;
        }
    }
    REQUIRE(done_count == 3);
    REQUIRE(saw_diff);
    REQUIRE(saw_failed);
    backend.stop();
}

TEST_CASE("Scenario 4: permission_gate preserves int and string rpc_id and handles cancel", "[integration]") {
    for (const bool use_str : {false, true}) {
        ScopedEnv env("MOCK_SCENARIO", "permission_gate");
        ScopedEnv env2("MOCK_PERM_STR_ID", use_str ? "1" : "");

        BackendOptions opts;
        opts.agy_bin = MOCK_AGY_BIN;
        opts.cwd = std::filesystem::current_path().string();

        AcpBackend backend(opts);
        SessionStore store;
        std::string err;
        REQUIRE(backend.start(err));
        REQUIRE(backend.send_prompt("need perm"));

        std::optional<PermissionRequest> perm_req;
        pump_until(backend, store, [&](const std::vector<UiEvent>& evs) {
            for (const auto& e : evs) {
                if (std::holds_alternative<PermissionRequest>(e)) {
                    perm_req = std::get<PermissionRequest>(e);
                    return true;
                }
            }
            return false;
        });

        REQUIRE(perm_req.has_value());
        if (use_str) {
            REQUIRE(backend.send_permission_reply(perm_req->rpc_id, std::nullopt));
        } else {
            REQUIRE(backend.send_permission_reply(perm_req->rpc_id, std::string("allow-once")));
        }

        const auto rest = pump_until(backend, store, [](const std::vector<UiEvent>& evs) {
            for (const auto& e : evs) {
                if (std::holds_alternative<TurnComplete>(e)) return true;
            }
            return false;
        });
        std::string text;
        for (const auto& e : rest) {
            if (std::holds_alternative<TextDelta>(e)) text += std::get<TextDelta>(e).text;
        }
        if (use_str) {
            REQUIRE(text.find("PERM_RESULT:ID_OK:cancelled:") != std::string::npos);
        } else {
            REQUIRE(text.find("PERM_RESULT:ID_OK:selected:allow-once") != std::string::npos);
        }
        backend.stop();
    }
}

TEST_CASE("Scenario 5: mid_turn_cancel cancels cleanly and stays alive for prompt 2", "[integration]") {
    ScopedEnv env("MOCK_SCENARIO", "mid_turn_cancel");
    BackendOptions opts;
    opts.agy_bin = MOCK_AGY_BIN;
    opts.cwd = std::filesystem::current_path().string();

    AcpBackend backend(opts);
    SessionStore store;
    std::string err;
    REQUIRE(backend.start(err));
    REQUIRE(backend.send_prompt("long turn"));

    pump_until(backend, store, [](const std::vector<UiEvent>& evs) {
        for (const auto& e : evs) {
            if (std::holds_alternative<TextDelta>(e)) return true;
        }
        return false;
    });

    REQUIRE(backend.cancel_turn());
    const auto ev1 = pump_until(backend, store, [](const std::vector<UiEvent>& evs) {
        for (const auto& e : evs) {
            if (std::holds_alternative<TurnComplete>(e)) return true;
        }
        return false;
    });
    bool was_cancelled = false;
    for (const auto& e : ev1) {
        if (std::holds_alternative<TurnComplete>(e) &&
            std::get<TurnComplete>(e).stop_reason == "cancelled") {
            was_cancelled = true;
        }
    }
    REQUIRE(was_cancelled);
    REQUIRE(backend.is_alive());

    REQUIRE(backend.send_prompt("second turn"));
    const auto ev2 = pump_until(backend, store, [](const std::vector<UiEvent>& evs) {
        for (const auto& e : evs) {
            if (std::holds_alternative<TurnComplete>(e)) return true;
        }
        return false;
    });
    std::string text2;
    for (const auto& e : ev2) {
        if (std::holds_alternative<TextDelta>(e)) text2 += std::get<TextDelta>(e).text;
    }
    REQUIRE(text2 == "SECOND_TURN_OK");
    backend.stop();
}

TEST_CASE("Scenario 6: auth_required emits AuthRequired on -32000", "[integration]") {
    ScopedEnv env("MOCK_SCENARIO", "auth_required");
    BackendOptions opts;
    opts.agy_bin = MOCK_AGY_BIN;
    opts.cwd = std::filesystem::current_path().string();

    AcpBackend backend(opts);
    SessionStore store;
    std::string err;
    REQUIRE(backend.start(err));

    const auto evs = pump_until(backend, store, [](const std::vector<UiEvent>& e) {
        for (const auto& item : e) {
            if (std::holds_alternative<AuthRequired>(item)) return true;
        }
        return false;
    });
    bool saw_auth = false;
    for (const auto& item : evs) {
        if (std::holds_alternative<AuthRequired>(item)) saw_auth = true;
    }
    REQUIRE(saw_auth);
    backend.stop();
}

TEST_CASE("Scenario 7: stderr_flood drains 200 stderr lines without corrupting stdout ACP", "[integration]") {
    ScopedEnv env("MOCK_SCENARIO", "stderr_flood");
    BackendOptions opts;
    opts.agy_bin = MOCK_AGY_BIN;
    opts.cwd = std::filesystem::current_path().string();

    AcpBackend backend(opts);
    SessionStore store;
    std::string err;
    REQUIRE(backend.start(err));
    REQUIRE(backend.send_prompt("flood"));

    const auto evs = pump_until(backend, store, [](const std::vector<UiEvent>& e) {
        for (const auto& item : e) {
            if (std::holds_alternative<TurnComplete>(item)) return true;
        }
        return false;
    });

    std::string text;
    for (const auto& item : evs) {
        if (std::holds_alternative<TextDelta>(item)) text += std::get<TextDelta>(item).text;
    }
    REQUIRE(text == "STDOUT_CLEAN_OK");
    REQUIRE(store.stderr_line_count() == 200);
    backend.stop();
}

TEST_CASE("Scenario 8: crash_mid_turn reaps child cleanly and StreamJsonBackend runs -p", "[integration]") {
    SECTION("crash_mid_turn") {
        ScopedEnv env("MOCK_SCENARIO", "crash_mid_turn");
        BackendOptions opts;
        opts.agy_bin = MOCK_AGY_BIN;
        opts.cwd = std::filesystem::current_path().string();

        AcpBackend backend(opts);
        SessionStore store;
        std::string err;
        REQUIRE(backend.start(err));
        REQUIRE(backend.send_prompt("crash"));

        const auto pid = backend.child_pid();
        const auto evs = pump_until(backend, store, [](const std::vector<UiEvent>& e) {
            for (const auto& item : e) {
                if (std::holds_alternative<BackendExited>(item)) return true;
            }
            return false;
        });

        bool saw_exit = false;
        for (const auto& item : evs) {
            if (std::holds_alternative<BackendExited>(item)) {
                saw_exit = true;
                REQUIRE(std::get<BackendExited>(item).exit_code == 137);
            }
        }
        REQUIRE(saw_exit);
        REQUIRE(store.stderr_line_count() >= 1);
        backend.stop();
        if (pid.has_value()) {
            int st = 0;
            REQUIRE(::waitpid(*pid, &st, WNOHANG) <= 0);
        }
    }

    SECTION("StreamJsonBackend -p") {
        BackendOptions opts;
        opts.agy_bin = MOCK_AGY_BIN;
        opts.cwd = std::filesystem::current_path().string();
        opts.initial_prompt = "hello stream";

        StreamJsonBackend backend(opts);
        SessionStore store;
        std::string err;
        REQUIRE(backend.start(err));

        const auto evs = pump_until(backend, store, [](const std::vector<UiEvent>& e) {
            for (const auto& item : e) {
                if (std::holds_alternative<TurnComplete>(item)) return true;
            }
            return false;
        });
        std::string text;
        bool saw_complete = false;
        for (const auto& item : evs) {
            if (std::holds_alternative<TextDelta>(item)) text += std::get<TextDelta>(item).text;
            if (std::holds_alternative<TurnComplete>(item)) saw_complete = true;
        }
        REQUIRE(saw_complete);
        REQUIRE(text == "Echo: hello stream");
        backend.stop();
    }
}

namespace {

struct CliRunResult {
    int exit_code{-1};
    std::string out;
    std::string err;
};

CliRunResult run_cli_with_input(
    const std::vector<std::string>& args,
    std::string_view stdin_bytes,
    int timeout_ms = 5000) {
    ProcessPipe proc;
    SpawnOptions opts;
    opts.executable = AGY_LITE_BIN;
    opts.args = args;
    std::string err;
    REQUIRE(proc.spawn(opts, err));
    if (!stdin_bytes.empty()) {
        REQUIRE(proc.queue_write(stdin_bytes));
    }
    proc.close_stdin();

    CliRunResult res;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    std::array<char, 4096> buf{};

    while (proc.stdout_fd() >= 0 || proc.stderr_fd() >= 0) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            break;
        }
        const int rem = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        std::vector<struct pollfd> pfds;
        if (proc.stdout_fd() >= 0) pfds.push_back({proc.stdout_fd(), POLLIN, 0});
        if (proc.stderr_fd() >= 0) pfds.push_back({proc.stderr_fd(), POLLIN, 0});
        if (proc.has_pending_writes()) pfds.push_back({proc.stdin_fd(), POLLOUT, 0});
        const int rc = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), rem);
        if (rc <= 0) continue;
        for (const auto& p : pfds) {
            if (p.revents == 0) continue;
            if (p.fd == proc.stdin_fd()) {
                proc.flush_writes();
            } else if (p.fd == proc.stdout_fd()) {
                bool eof = false;
                while (true) {
                    const ssize_t n = proc.read_stdout(buf.data(), buf.size(), eof);
                    if (n > 0) res.out.append(buf.data(), static_cast<std::size_t>(n));
                    else break;
                }
                if (eof) proc.close_stdout();
            } else if (p.fd == proc.stderr_fd()) {
                bool eof = false;
                while (true) {
                    const ssize_t n = proc.read_stderr(buf.data(), buf.size(), eof);
                    if (n > 0) res.err.append(buf.data(), static_cast<std::size_t>(n));
                    else break;
                }
                if (eof) proc.close_stderr();
            }
        }
    }
    const ExitStatus st = proc.terminate(500, 200);
    res.exit_code = st.exit_code;
    return res;
}

}  // namespace

TEST_CASE("End-to-end agy-lite CLI: preflight_fail exits 3, auth_required exits 2, stream-json exits 0", "[e2e]") {
    {
        ScopedEnv env("MOCK_SCENARIO", "preflight_fail");
        const auto res = run_cli_with_input({"--agy-bin", MOCK_AGY_BIN}, "");
        REQUIRE(res.exit_code == 3);
    }
    {
        ScopedEnv env("MOCK_SCENARIO", "auth_required");
        const auto res = run_cli_with_input(
            {"--agy-bin", MOCK_AGY_BIN, "--use-acp", "-p", "hi"}, "");
        REQUIRE(res.exit_code == 2);
        REQUIRE(res.out.find("agy acp --login") != std::string::npos);
    }
    {
        ScopedEnv env("MOCK_SCENARIO", "basic_stream");
        const auto res = run_cli_with_input(
            {"--agy-bin", MOCK_AGY_BIN, "-p", "hello world"}, "");
        REQUIRE(res.exit_code == 0);
        REQUIRE(res.out.find("Echo: hello world") != std::string::npos);
    }
    {
        ScopedEnv env("MOCK_SCENARIO", "session_error");
        const auto res = run_cli_with_input(
            {"--agy-bin", MOCK_AGY_BIN, "--use-acp", "-p", "hi"}, "");
        REQUIRE(res.exit_code == 1);
    }
    {
        const auto res_nan = run_cli_with_input({"--replay-speed", "nan"}, "");
        REQUIRE(res_nan.exit_code == 1);
        const auto res_inf = run_cli_with_input({"--replay-speed", "inf"}, "");
        REQUIRE(res_inf.exit_code == 1);
    }
    {
        // Colliding JSON-RPC id=3 between client set_model and agent->client permission request
        ScopedEnv env("MOCK_SCENARIO", "permission_gate");
        ScopedEnv env_id("MOCK_PERM_INT_ID", "3");
        const auto res = run_cli_with_input(
            {"--agy-bin", MOCK_AGY_BIN, "--model", "m1", "--use-acp", "-p", "perm", "--no-color"},
            "y\n");
        REQUIRE(res.exit_code == 0);
        REQUIRE(res.out.find("PERM_RESULT:ID_OK:selected:allow-once") != std::string::npos);
    }
}

TEST_CASE("End-to-end agy-lite CLI: /expand #2, /logs, and permission gate EOF fail-closed", "[e2e]") {
    {
        ScopedEnv env("MOCK_SCENARIO", "tool_lifecycle_and_diff");
        const auto res = run_cli_with_input(
            {"--agy-bin", MOCK_AGY_BIN, "--no-color"},
            "tools\n/expand #2\n/quit\n");
        REQUIRE(res.exit_code == 0);
        REQUIRE(res.out.find("Read 60 lines  (Ctrl+O or /expand #2)") != std::string::npos);
        REQUIRE(res.out.find("line 60: content") != std::string::npos);
    }
    {
        // Stage the input: waiting for the turn to finish before asking for /logs
        // keeps this test deterministic while the mock's 200-line stderr flood is
        // still being drained from the pipe.
        ScopedEnv env("MOCK_SCENARIO", "stderr_flood");
        ProcessPipe proc;
        SpawnOptions opts;
        opts.executable = AGY_LITE_BIN;
        opts.args = {"--agy-bin", MOCK_AGY_BIN, "--no-color"};
        std::string err;
        REQUIRE(proc.spawn(opts, err));
        REQUIRE(proc.queue_write("flood\n"));

        std::string out;
        std::array<char, 4096> buf{};
        auto pump = [&](int timeout_ms) {
            std::vector<struct pollfd> pfds;
            if (proc.stdout_fd() >= 0) pfds.push_back({proc.stdout_fd(), POLLIN, 0});
            if (proc.stderr_fd() >= 0) pfds.push_back({proc.stderr_fd(), POLLIN, 0});
            if (proc.has_pending_writes()) pfds.push_back({proc.stdin_fd(), POLLOUT, 0});
            if (pfds.empty()) return;
            const int rc = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), timeout_ms);
            if (rc <= 0) return;
            for (const auto& p : pfds) {
                if (p.revents == 0) continue;
                if (p.fd == proc.stdin_fd()) {
                    proc.flush_writes();
                } else if (p.fd == proc.stdout_fd()) {
                    bool eof = false;
                    while (true) {
                        const ssize_t n = proc.read_stdout(buf.data(), buf.size(), eof);
                        if (n > 0) out.append(buf.data(), static_cast<std::size_t>(n));
                        else break;
                    }
                    if (eof) proc.close_stdout();
                } else if (p.fd == proc.stderr_fd()) {
                    bool eof = false;
                    while (true) {
                        const ssize_t n = proc.read_stderr(buf.data(), buf.size(), eof);
                        if (n <= 0) break;
                    }
                    if (eof) proc.close_stderr();
                }
            }
        };
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (out.find("STDOUT_CLEAN_OK") == std::string::npos &&
               std::chrono::steady_clock::now() < deadline) {
            pump(50);
        }
        REQUIRE(out.find("STDOUT_CLEAN_OK") != std::string::npos);
        while (out.find("mock-stderr-line-200") == std::string::npos &&
               std::chrono::steady_clock::now() < deadline) {
            REQUIRE(proc.queue_write("/logs\n"));
            pump(50);
        }
        REQUIRE(proc.queue_write("/quit\n"));
        proc.close_stdin();
        while ((proc.stdout_fd() >= 0 || proc.stderr_fd() >= 0) &&
               std::chrono::steady_clock::now() < deadline) {
            pump(50);
        }
        const ExitStatus st = proc.terminate(500, 200);
        REQUIRE(st.exit_code == 0);
        const std::size_t ok_pos = out.find("STDOUT_CLEAN_OK");
        const std::size_t logs_pos = out.find("mock-stderr-line-200");
        REQUIRE(ok_pos != std::string::npos);
        REQUIRE(logs_pos != std::string::npos);
        REQUIRE(ok_pos < logs_pos);
    }
    {
        ScopedEnv env("MOCK_SCENARIO", "permission_gate");
        const auto res_y = run_cli_with_input(
            {"--agy-bin", MOCK_AGY_BIN, "--use-acp", "-p", "perm", "--no-color"},
            "y\n");
        REQUIRE(res_y.exit_code == 0);
        REQUIRE(res_y.out.find("PERM_RESULT:ID_OK:selected:allow-once") != std::string::npos);

        const auto res_n = run_cli_with_input(
            {"--agy-bin", MOCK_AGY_BIN, "--use-acp", "-p", "perm", "--no-color"},
            "n\n");
        REQUIRE(res_n.exit_code == 0);
        REQUIRE(res_n.out.find("PERM_RESULT:ID_OK:selected:reject-once") != std::string::npos);

        const auto res_esc = run_cli_with_input(
            {"--agy-bin", MOCK_AGY_BIN, "--use-acp", "-p", "perm", "--no-color"},
            "\x1b");
        REQUIRE(res_esc.exit_code == 0);
        REQUIRE(res_esc.out.find("PERM_RESULT:ID_OK:cancelled:") != std::string::npos);

        const auto res_eof = run_cli_with_input(
            {"--agy-bin", MOCK_AGY_BIN, "--use-acp", "-p", "perm", "--no-color"},
            "");
        REQUIRE(res_eof.exit_code == 0);
        REQUIRE(res_eof.out.find("PERM_RESULT:ID_OK:cancelled:") != std::string::npos);
    }
}

TEST_CASE("End-to-end agy-lite CLI: mid-turn SIGINT cancels turn and stays alive for prompt 2", "[e2e]") {
    ScopedEnv env("MOCK_SCENARIO", "mid_turn_cancel");
    ProcessPipe proc;
    SpawnOptions opts;
    opts.executable = AGY_LITE_BIN;
    opts.args = {"--agy-bin", MOCK_AGY_BIN, "--no-color"};
    std::string err;
    REQUIRE(proc.spawn(opts, err));

    REQUIRE(proc.queue_write("first prompt\n"));

    std::string out;
    std::array<char, 4096> buf{};
    auto read_until = [&](std::string_view sentinel, int timeout_ms) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (out.find(sentinel) == std::string::npos) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) return false;
            const int rem = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            std::vector<struct pollfd> pfds;
            if (proc.stdout_fd() >= 0) pfds.push_back({proc.stdout_fd(), POLLIN, 0});
            if (proc.has_pending_writes()) pfds.push_back({proc.stdin_fd(), POLLOUT, 0});
            const int rc = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), rem);
            if (rc <= 0) continue;
            for (const auto& p : pfds) {
                if (p.fd == proc.stdin_fd()) proc.flush_writes();
                if (p.fd == proc.stdout_fd()) {
                    bool eof = false;
                    while (true) {
                        const ssize_t n = proc.read_stdout(buf.data(), buf.size(), eof);
                        if (n > 0) out.append(buf.data(), static_cast<std::size_t>(n));
                        else break;
                    }
                    if (eof) proc.close_stdout();
                }
            }
        }
        return true;
    };

    REQUIRE(read_until("Streaming part 1...", 3000));
    const auto pid = proc.pid();
    REQUIRE(pid.has_value());
    REQUIRE(::kill(*pid, SIGINT) == 0);
    REQUIRE(read_until("Cancelled", 1000));

    REQUIRE(proc.queue_write("second prompt\n/quit\n"));
    REQUIRE(read_until("SECOND_TURN_OK", 3000));

    proc.close_stdin();
    const ExitStatus st = proc.terminate(1000, 200);
    REQUIRE(st.exit_code == 0);
}


TEST_CASE("End-to-end agy-lite CLI: /help lists server commands and forwards unknown slash commands", "[e2e]") {
    ScopedEnv env("MOCK_SCENARIO", "server_commands");
    const auto res = run_cli_with_input(
        {"--agy-bin", MOCK_AGY_BIN, "--no-color"},
        "warmup\n/help\n/review now\n/quit\n");
    REQUIRE(res.exit_code == 0);
    REQUIRE(res.out.find("Server commands:") != std::string::npos);
    REQUIRE(res.out.find("/review") != std::string::npos);
    REQUIRE(res.out.find("Review the diff") != std::string::npos);
    REQUIRE(res.out.find("ECHO:/review now") != std::string::npos);
}

TEST_CASE("End-to-end agy-lite CLI: /effort uses the ACP thought_level config option", "[e2e]") {
    ScopedEnv env("MOCK_SCENARIO", "thought_level");
    const auto res = run_cli_with_input(
        {"--agy-bin", MOCK_AGY_BIN, "--no-color"},
        "warmup\n/effort high\nhello\n/quit\n");
    REQUIRE(res.exit_code == 0);
    REQUIRE(res.out.find("CONFIG:thought_level:high") != std::string::npos);
}

TEST_CASE("Scenario 9: initialize exposes tier, embedded context and logout support", "[integration]") {
    ScopedEnv env("MOCK_SCENARIO", "telemetry");

    BackendOptions opts;
    opts.agy_bin = MOCK_AGY_BIN;
    opts.cwd = std::filesystem::current_path().string();

    AcpBackend backend(opts);
    SessionStore store;
    std::string err;
    REQUIRE(backend.start(err));
    REQUIRE(backend.send_prompt("hi"));

    auto events = pump_until(backend, store, [](const std::vector<UiEvent>& evs) {
        for (const auto& e : evs) {
            if (std::holds_alternative<TurnComplete>(e)) return true;
        }
        return false;
    });

    bool saw_init = false;
    bool saw_usage = false;
    for (const auto& e : events) {
        if (std::holds_alternative<SessionInit>(e)) {
            saw_init = true;
            const auto& init = std::get<SessionInit>(e);
            REQUIRE(init.tier == "Google AI Pro");
            REQUIRE(init.can_load_session);
            REQUIRE(init.can_logout);
            REQUIRE(init.embedded_context);
        }
        if (std::holds_alternative<TurnComplete>(e)) {
            const auto& tc = std::get<TurnComplete>(e);
            REQUIRE(tc.final);
            REQUIRE(tc.usage.has_value());
            if (tc.usage.has_value()) {
                REQUIRE(tc.usage->context_used == 100);
                REQUIRE(tc.usage->context_size == 1000);
                saw_usage = true;
            }
        }
    }
    REQUIRE(saw_init);
    REQUIRE(saw_usage);

    REQUIRE(backend.request_auth_logout());
    const auto logout_events = pump_until(backend, store, [](const std::vector<UiEvent>& evs) {
        for (const auto& e : evs) {
            if (std::holds_alternative<AuthLogoutResult>(e)) return true;
        }
        return false;
    });
    bool saw_logout = false;
    for (const auto& e : logout_events) {
        if (std::holds_alternative<AuthLogoutResult>(e)) {
            saw_logout = true;
            REQUIRE(std::get<AuthLogoutResult>(e).ok);
        }
    }
    REQUIRE(saw_logout);
    backend.stop();
}

TEST_CASE("Scenario 10: mid-turn steering dispatches immediately and marks only the last turn final", "[integration]") {
    ScopedEnv env("MOCK_SCENARIO", "steering");

    BackendOptions opts;
    opts.agy_bin = MOCK_AGY_BIN;
    opts.cwd = std::filesystem::current_path().string();

    AcpBackend backend(opts);
    SessionStore store;
    std::string err;
    REQUIRE(backend.start(err));
    REQUIRE(backend.send_prompt("first"));

    auto first_events = pump_until(backend, store, [](const std::vector<UiEvent>& evs) {
        for (const auto& e : evs) {
            if (std::holds_alternative<TextDelta>(e)) return true;
        }
        return false;
    });
    bool first_started = false;
    for (const auto& e : first_events) {
        if (std::holds_alternative<TextDelta>(e) &&
            std::get<TextDelta>(e).text == "first-start") {
            first_started = true;
        }
    }
    REQUIRE(first_started);

    REQUIRE(backend.send_prompt("second"));
    auto rest = pump_until(backend, store, [](const std::vector<UiEvent>& evs) {
        std::size_t completes = 0;
        for (const auto& e : evs) {
            if (std::holds_alternative<TurnComplete>(e)) ++completes;
        }
        return completes >= 2;
    });

    std::vector<bool> finals;
    std::string text;
    for (const auto& e : rest) {
        if (std::holds_alternative<TurnComplete>(e)) {
            finals.push_back(std::get<TurnComplete>(e).final);
        }
        if (std::holds_alternative<TextDelta>(e)) {
            text += std::get<TextDelta>(e).text;
        }
    }
    REQUIRE(finals.size() == 2);
    REQUIRE_FALSE(finals[0]);
    REQUIRE(finals[1]);
    REQUIRE(text.find("second") != std::string::npos);
    backend.stop();
}

TEST_CASE("Scenario 11: session/load falls back to session/resume on method-not-found", "[integration]") {
    ScopedEnv env("MOCK_SCENARIO", "resume_fallback");
    const std::string log_path =
        (std::filesystem::temp_directory_path() /
         ("agy-lite-resume-" + std::to_string(::getpid()) + ".log"))
            .string();
    std::filesystem::remove(log_path);
    ScopedEnv log_env("MOCK_LOG_FILE", log_path);

    BackendOptions opts;
    opts.agy_bin = MOCK_AGY_BIN;
    opts.cwd = std::filesystem::current_path().string();
    opts.resume_session_id = "old-session-id";

    AcpBackend backend(opts);
    SessionStore store;
    std::string err;
    REQUIRE(backend.start(err));

    const auto events = pump_until(backend, store, [](const std::vector<UiEvent>& evs) {
        for (const auto& e : evs) {
            if (std::holds_alternative<SessionInit>(e)) return true;
        }
        return false;
    });
    bool saw_init = false;
    for (const auto& e : events) {
        if (std::holds_alternative<SessionInit>(e)) {
            saw_init = true;
            REQUIRE(std::get<SessionInit>(e).session_id == "sess-mock-1");
        }
    }
    REQUIRE(saw_init);

    backend.stop();

    std::ifstream ifs(log_path);
    std::string log;
    std::string line;
    while (std::getline(ifs, line)) {
        log += line;
        log.push_back('\n');
    }
    std::filesystem::remove(log_path);
    const std::size_t load_pos = log.find("session/load");
    const std::size_t resume_pos = log.find("session/resume");
    REQUIRE(load_pos != std::string::npos);
    REQUIRE(resume_pos != std::string::npos);
    REQUIRE(load_pos < resume_pos);
}

TEST_CASE("Scenario 12: additional directories and embedded resources reach the wire", "[integration]") {
    ScopedEnv env("MOCK_SCENARIO", "basic_stream");
    const std::string log_path =
        (std::filesystem::temp_directory_path() /
         ("agy-lite-resources-" + std::to_string(::getpid()) + ".log"))
            .string();
    std::filesystem::remove(log_path);
    ScopedEnv log_env("MOCK_LOG_FILE", log_path);

    BackendOptions opts;
    opts.agy_bin = MOCK_AGY_BIN;
    opts.cwd = std::filesystem::current_path().string();
    opts.add_dirs = {"/tmp/agy-extra-dir"};

    AcpBackend backend(opts);
    SessionStore store;
    std::string err;
    REQUIRE(backend.start(err));

    (void)pump_until(backend, store, [](const std::vector<UiEvent>& evs) {
        for (const auto& e : evs) {
            if (std::holds_alternative<SessionInit>(e)) return true;
        }
        return false;
    });

    std::vector<PromptResource> resources;
    PromptResource resource;
    resource.uri = "file:///tmp/agy-extra-dir/notes.txt";
    resource.mime_type = "text/plain";
    resource.text = "embedded body";
    resources.push_back(std::move(resource));
    REQUIRE(backend.send_prompt_with_resources("describe", resources));

    (void)pump_until(backend, store, [](const std::vector<UiEvent>& evs) {
        for (const auto& e : evs) {
            if (std::holds_alternative<TurnComplete>(e)) return true;
        }
        return false;
    });

    REQUIRE(backend.add_directory("/tmp/agy-runtime-dir"));
    (void)pump_until(backend, store,
                     [](const std::vector<UiEvent>&) { return false; }, 250);
    backend.stop();

    std::ifstream ifs(log_path);
    std::string log;
    std::string line;
    while (std::getline(ifs, line)) {
        log += line;
        log.push_back('\n');
    }
    std::filesystem::remove(log_path);
    REQUIRE(log.find("additionalDirectories=[\"/tmp/agy-extra-dir\"]") !=
            std::string::npos);
    REQUIRE(log.find("resources=1") != std::string::npos);
    REQUIRE(log.find("additional_directories") != std::string::npos);
    REQUIRE(log.find("/tmp/agy-runtime-dir") != std::string::npos);
}

TEST_CASE("End-to-end agy-lite CLI: /usage and /context use live ACP telemetry", "[e2e]") {
    ScopedEnv env("MOCK_SCENARIO", "telemetry");
    const auto res = run_cli_with_input(
        {"--agy-bin", MOCK_AGY_BIN, "--no-color"},
        "hi\n/usage\n/context\n/quit\n");
    REQUIRE(res.exit_code == 0);
    REQUIRE(res.out.find("telemetry-ok") != std::string::npos);
    REQUIRE(res.out.find("Tier: Google AI Pro") != std::string::npos);
    REQUIRE(res.out.find("Input tokens:    10") != std::string::npos);
    REQUIRE(res.out.find("Output tokens:   5") != std::string::npos);
    REQUIRE(res.out.find("Total tokens:    15") != std::string::npos);
    REQUIRE(res.out.find("Context:         100 / 1000 (10%)") != std::string::npos);
    REQUIRE(res.out.find("Context window") != std::string::npos);
    REQUIRE(res.out.find("Used:  100 tokens") != std::string::npos);
    REQUIRE(res.out.find("Size:  1,000 tokens") != std::string::npos);
}

TEST_CASE("End-to-end agy-lite CLI: /quota is an alias for /usage", "[e2e]") {
    ScopedEnv env("MOCK_SCENARIO", "telemetry");
    const auto res = run_cli_with_input(
        {"--agy-bin", MOCK_AGY_BIN, "--no-color"},
        "hi\n/quota\n/quit\n");
    REQUIRE(res.exit_code == 0);
    REQUIRE(res.out.find("Usage telemetry") != std::string::npos);
    REQUIRE(res.out.find("Tier: Google AI Pro") != std::string::npos);
}

TEST_CASE("End-to-end agy-lite CLI: -i/--prompt-interactive sends its prompt on session init", "[e2e]") {
    ScopedEnv env("MOCK_SCENARIO", "telemetry");
    ProcessPipe proc;
    SpawnOptions opts;
    opts.executable = AGY_LITE_BIN;
    opts.args = {"--agy-bin", MOCK_AGY_BIN, "--no-color", "-i", "hello"};
    std::string err;
    REQUIRE(proc.spawn(opts, err));

    std::string out;
    std::array<char, 4096> buf{};
    auto read_until = [&](std::string_view sentinel, int timeout_ms) {
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        while (out.find(sentinel) == std::string::npos) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) return false;
            const int rem = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            std::vector<struct pollfd> pfds;
            if (proc.stdout_fd() >= 0) pfds.push_back({proc.stdout_fd(), POLLIN, 0});
            if (proc.has_pending_writes()) pfds.push_back({proc.stdin_fd(), POLLOUT, 0});
            const int rc = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), rem);
            if (rc <= 0) continue;
            for (const auto& p : pfds) {
                if (p.fd == proc.stdin_fd()) proc.flush_writes();
                if (p.fd == proc.stdout_fd()) {
                    bool eof = false;
                    while (true) {
                        const ssize_t n = proc.read_stdout(buf.data(), buf.size(), eof);
                        if (n > 0) out.append(buf.data(), static_cast<std::size_t>(n));
                        else break;
                    }
                    if (eof) proc.close_stdout();
                }
            }
        }
        return true;
    };

    REQUIRE(read_until("telemetry-ok", 3000));
    REQUIRE(proc.queue_write("/quit\n"));
    proc.close_stdin();
    const ExitStatus st = proc.terminate(1000, 200);
    REQUIRE(st.exit_code == 0);
}

TEST_CASE("End-to-end agy-lite CLI: invalid --print-timeout is rejected", "[e2e]") {
    const auto res = run_cli_with_input(
        {"--agy-bin", MOCK_AGY_BIN, "--print-timeout", "soon"}, "");
    REQUIRE(res.exit_code == 1);
    REQUIRE(res.err.find("invalid --print-timeout 'soon'") != std::string::npos);
}
