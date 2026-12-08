# `agy-lite`

Ultra-lightweight native C++17 Linux/POSIX terminal harness for Google Antigravity CLI (`agy`). Interactive TTY sessions use an AMOLED alternate-screen TUI, while `-p`/piped/`NO_COLOR` runs stay scrollback-native, over `agy acp` (JSON-RPC 2.0 over stdio) and `agy -p --output-format stream-json` (NDJSON).

## Design Guarantees

- **Dual-mode output:** Interactive TTY sessions use the alternate screen TUI (`\x1b[?1049h`); `-p`, piped stdout, `NO_COLOR=1`, and `TERM=dumb` emit plain inline output with zero ANSI bytes.
- **Scrollback-native fallback:** The inline REPL never enters the alternate screen; native terminal scrollback, selection, and copy-paste always work there.
- **Sandboxed server tools:** Advertises `fs.readTextFile: false`, `fs.writeTextFile: false`, and `terminal: false` during ACP `initialize` so `agy acp` uses its own permission engine and sandbox.
- **Fail-closed permissions:** Non-interactive EOF or signal cancel always replies with `cancelled`.
- **Clean inward-only architecture:** `agy_core` -> `agy_config` / `agy_transport` / `agy_render` -> `agy_app` -> `agy-lite` (`nlohmann_json` private to `agy_transport`).

## Build

Requires CMake 3.20+, Ninja (or Make), and a C++17 compiler (GCC or Clang).

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

## Configuration (`~/.config/agy-lite/config.toml`)

```toml
theme = "opencode-amoled"    # opencode-amoled | catppuccin-mocha | tokyo-night | ansi16 | none
max_preview_lines = 4
collapse_thinking = true
default_model = ""
default_effort = ""          # low | medium | high | xhigh | max
agy_flags = []
notify_on_complete = false
notify_threshold_sec = 30
```

Environment overrides: `NO_COLOR=1`, `TERM=dumb`, or piped (non-TTY) stdout automatically disables ANSI escape sequences.

## CLI Options & Exit Codes

```text
agy-lite [OPTIONS]
  -p, --print <prompt>                One-shot turn (stream-json, or ACP with --use-acp)
  -i, --prompt-interactive <prompt>   Start interactively and run this prompt first
      --use-acp                       Use 'agy acp' even in -p mode
  -r, --resume <session_id>           Resume a previous session
  -c, --continue                      Continue the most recent session
      --model <id>                    Override model slug
      --effort <level>                low | medium | high | xhigh
      --mode <mode>                   default | accept-edits | auto | plan
      --agent <name>                  Select agent
      --sandbox                       Enable terminal sandbox
      --add-dir <path>                Add workspace directory (repeatable)
      --dangerously-skip-permissions  Auto-approve tool permissions
      --disable-telemetry             Disable telemetry in 'agy acp'
      --disable-slash-commands        Disable slash command expansion in print mode
      --process-per-session           Serve each ACP session from an isolated worker
      --project <id>                  Project ID or name for this session
      --new-project                   Create a new project for this session
      --remote-control                Start the remote-control daemon on startup
      --remote-agent <project>        Run conversations with remote agents
      --settings <json|path>          Session-only settings object or file (print mode)
      --json-schema <schema>          JSON schema string or path for structured output (print mode)
      --print-timeout <dur>           Print-mode limit (e.g. 30s, 2m; 0 = wait forever)
      --log-file <path>               Override the Antigravity CLI log file path
      --agy-bin <path>                Override 'agy' executable path
      --dump-events <path>            Record inbound/outbound frames to .jsonl
      --replay <path>                 Replay recorded .jsonl stream offline
      --replay-speed <float>          0 = instant (default), 1.0 = real-time
      --cols <int>                    Override terminal width
      --no-color                      Disable ANSI escape sequences
      --version                       Print version and exit
  -h, --help                          Show help and exit
```

Exit codes: `0` success, `1` CLI/runtime error, `2` auth required (`-32000`), `3` ACP preflight failed, `130` interrupted (`SIGINT`).

## Interactive Keybindings & Slash Commands

- `Alt+Enter` or trailing `\` + `Enter`: Multiline prompt editing
- `Ctrl+O`: Expand latest collapsed thinking/tool/diff step
- `Tab` after `@<prefix>`: Workspace file completion
- `Up`/`Down`: Persisted history (`~/.local/state/agy-lite/history`, 500 entries)
- `Ctrl+C`: Cancel in-flight turn (double `Ctrl+C` within 1.5s aborts and offers restart)
- `Ctrl+D`: Exit on empty prompt
- Permission prompt keys: `[y]` allow once, `[a]` allow always, `[n]` deny, `[v]` expand full preview, `[Esc]` cancel

Slash commands:
- `/model [id]` — Show or switch active model (zero-arg opens the model picker)
- `/effort [level]` — Set reasoning effort; zero-arg opens the effort picker
- `/mode [mode]` — Set execution mode; zero-arg opens the mode picker
- `/agent [name]` — Select an agent; zero-arg opens the agent picker
- `/new` / `/resume [id]` — Start a fresh session or resume one (picker when omitted)
- `/usage` / `/credits` / `/quota` — Live ACP tier, token, cost, and context telemetry
- `/context` — Context-window fill and token totals
- `/diff` — Workspace `git diff --stat` summary
- `/skills` — List `.agents/skills` entries
- `/permissions [allow-all on|off]` — Inspect or change auto-approve policy
- `/config [set <key> <value>]` — Show or persist configuration keys
- `/codesearch <query>` — `rg -n` search with a filesystem fallback
- `/btw <question>` — Isolated side question that leaves the main session intact
- `/title <text>` — Set the session and terminal (OSC 0) title
- `/add-dir <path>` — Add a workspace directory to the live session
- `/remote-control [start|status|stop]` — Manage the remote-control daemon
- `/mcp`, `/plugin`, `/models`, `/conversations`, `/changelog` — Bridged `agy` subcommands
- `/login` / `/logout` — Interactive Google login or ACP logout
- `/expand [id]` — Print full archived step (`#id` or latest)
- `/thinking [on|off]`, `/sidebar`, `/copy`, `/clear`, `/logs`, `/quit` / `/exit`
- `/help` — Keyboard shortcuts and the local + server-advertised command catalogue
- Unknown `/command` — Forwarded verbatim to `session/prompt`
- Typing `/` opens the live, filterable command popup; `@path` completes workspace files

## Testing & Verification

```bash
# Unit & integration suite
cmake --build --preset release
ctest --preset release --output-on-failure

# Real Linux PTY + VT100 golden tests (80 & 160 cols)
python3 tests/visual/verify_pty_golden.py build/release/agy-lite

# ASan + UBSan build & tests
cmake --build --preset asan
ctest --preset asan --output-on-failure

# Stress & memory footprint benchmark
bash tests/perf/run_stress_bench.sh build/release/agy-lite

# Opt-in live smoke test (spends live API quota)
RUN_LIVE_AGY_TESTS=1 bash tests/live/smoke_live_agy.sh ./build/agy-lite
```
