#!/usr/bin/env bash
set -euo pipefail

AGY_BIN="${1:-./build/agy-lite}"
MOCK_BIN="${2:-$(dirname "$AGY_BIN")/tests/mock_agy}"
FRAME_BIN="${3:-$(dirname "$AGY_BIN")/tests/tui_frame_bench}"

if [[ ! -x "$AGY_BIN" ]]; then
    echo "ERROR: agy-lite binary not found or not executable: $AGY_BIN" >&2
    exit 1
fi
if [[ ! -x "$MOCK_BIN" ]]; then
    echo "ERROR: mock_agy binary not found or not executable: $MOCK_BIN" >&2
    exit 1
fi
if [[ ! -x "$FRAME_BIN" ]]; then
    echo "ERROR: tui_frame_bench not found or not executable: $FRAME_BIN" >&2
    exit 1
fi

WORK_DIR="$(mktemp -d)"
trap 'rm -rf "$WORK_DIR"' EXIT

STRESS_FILE="$WORK_DIR/stress_10k.jsonl"
EMPTY_FILE="$WORK_DIR/empty.jsonl"
: > "$EMPTY_FILE"

echo "==> Generating stress_10k.jsonl (10,000 chunks + 50 x 1,000-line tool outputs)..."
python3 - "$STRESS_FILE" <<'PY'
import json, sys

out_path = sys.argv[1]
tool_payload = "\n".join(f"tool output line {i}: 0123456789abcdef" for i in range(1, 1001))

with open(out_path, "w", encoding="utf-8") as f:
    ts = 1000
    f.write(json.dumps({
        "ts_ms": ts, "dir": "out",
        "payload": {"jsonrpc": "2.0", "id": 3, "method": "session/prompt", "params": {"sessionId": "s1", "prompt": [{"type": "text", "text": "Stress benchmark"}]}}
    }) + "\n")
    for i in range(50):
        tc_id = f"tc-{i}"
        f.write(json.dumps({
            "ts_ms": ts, "dir": "in",
            "payload": {"jsonrpc": "2.0", "method": "session/update", "params": {"sessionId": "s1", "update": {"sessionUpdate": "tool_call", "toolCallId": tc_id, "title": f"Read file_{i}.txt", "kind": "read", "status": "in_progress"}}}
        }) + "\n")
        f.write(json.dumps({
            "ts_ms": ts, "dir": "in",
            "payload": {"jsonrpc": "2.0", "method": "session/update", "params": {"sessionId": "s1", "update": {"sessionUpdate": "tool_call_update", "toolCallId": tc_id, "status": "completed", "content": [{"type": "content", "content": {"type": "text", "text": tool_payload}}]}}}
        }) + "\n")
    for i in range(5000):
        f.write(json.dumps({
            "ts_ms": ts, "dir": "in",
            "payload": {"jsonrpc": "2.0", "method": "session/update", "params": {"sessionId": "s1", "update": {"sessionUpdate": "agent_thought_chunk", "content": {"type": "text", "text": "t "}}}}
        }) + "\n")
    for i in range(5000):
        txt = "word " if (i % 16 != 15) else "word\n"
        f.write(json.dumps({
            "ts_ms": ts, "dir": "in",
            "payload": {"jsonrpc": "2.0", "method": "session/update", "params": {"sessionId": "s1", "update": {"sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": txt}}}}
        }) + "\n")
    f.write(json.dumps({
        "ts_ms": ts + 100, "dir": "in",
        "payload": {"jsonrpc": "2.0", "id": 3, "result": {"stopReason": "end_turn", "usage": {"input_tokens": 50000, "output_tokens": 10000, "cache_read_tokens": 25000}}}
    }) + "\n")
PY

echo "==> Measuring Cold Startup Latency (--version & empty replay)..."
COLD_MS=$(python3 - "$AGY_BIN" "$EMPTY_FILE" <<'PY'
import subprocess, sys, time

agy, empty = sys.argv[1], sys.argv[2]
samples = []
for args in ([agy, "--version"], [agy, "--replay", empty, "--replay-speed", "0"]):
    for _ in range(5):
        t0 = time.perf_counter()
        subprocess.run(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
        samples.append((time.perf_counter() - t0) * 1000.0)
samples.sort()
print(f"{samples[len(samples)//2]:.2f}")
PY
)

echo "==> Measuring Idle RSS (post-handshake with mock_agy)..."
IDLE_RSS_KB=$(MOCK_SCENARIO=basic_stream python3 - "$AGY_BIN" "$MOCK_BIN" <<'PY'
import os, select, subprocess, sys

agy, mock = sys.argv[1], sys.argv[2]
proc = subprocess.Popen(
    [agy, "--agy-bin", mock, "--no-color"],
    stdin=subprocess.PIPE,
    stdout=subprocess.PIPE,
    stderr=subprocess.PIPE,
)
assert proc.stdin and proc.stdout
proc.stdin.write(b"/model\n")
proc.stdin.flush()

buf = b""
while b"Active model:" not in buf:
    r, _, _ = select.select([proc.stdout], [], [], 5.0)
    if not r:
        raise RuntimeError(f"Timed out waiting for handshake; got={buf!r}")
    chunk = os.read(proc.stdout.fileno(), 4096)
    if not chunk:
        raise RuntimeError(f"Unexpected EOF; got={buf!r}")
    buf += chunk

rss_kb = 0
with open(f"/proc/{proc.pid}/status", "r", encoding="utf-8") as sf:
    for line in sf:
        if line.startswith("VmRSS:"):
            rss_kb = int(line.split()[1])
            break

proc.stdin.write(b"/quit\n")
proc.stdin.flush()
proc.stdin.close()
rc = proc.wait(timeout=5)
if rc != 0:
    raise RuntimeError(f"agy-lite exited with {rc}")
print(rss_kb)
PY
)

echo "==> Measuring 10k-Chunk Stress Replay Wall Time & Peak RSS..."
TIME_OUT="$WORK_DIR/time.txt"
STRESS_WALL_MS=$(python3 - "$AGY_BIN" "$STRESS_FILE" "$TIME_OUT" <<'PY'
import subprocess, sys, time

agy, stress, time_out = sys.argv[1], sys.argv[2], sys.argv[3]
t0 = time.perf_counter()
subprocess.run(
    ["/usr/bin/time", "-v", "-o", time_out, agy, "--replay", stress, "--replay-speed", "0", "--no-color"],
    stdout=subprocess.DEVNULL,
    stderr=subprocess.DEVNULL,
    check=True,
)
elapsed_ms = (time.perf_counter() - t0) * 1000.0
print(f"{elapsed_ms:.2f}")
PY
)

PEAK_RSS_KB=$(awk '/Maximum resident set size/{print $NF}' "$TIME_OUT")

echo "==> Measuring worst-case full-frame render + present latency..."
FRAME_REPORT=$("$FRAME_BIN")
FRAME_MEDIAN_MS=$(printf '%s\n' "$FRAME_REPORT" | awk -F= '/FRAME_MEDIAN_MS/{print $2}')
FRAME_P95_MS=$(printf '%s\n' "$FRAME_REPORT" | awk -F= '/FRAME_P95_MS/{print $2}')
if [[ -z "$FRAME_MEDIAN_MS" || -z "$FRAME_P95_MS" ]]; then
    echo "ERROR: tui_frame_bench produced no measurements: $FRAME_REPORT" >&2
    exit 1
fi

STRIPPED_COPY="$WORK_DIR/agy-lite.stripped"
cp "$AGY_BIN" "$STRIPPED_COPY"
strip "$STRIPPED_COPY"
STRIPPED_BYTES=$(stat -c%s "$STRIPPED_COPY")

echo ""
echo "=== Performance & Footprint Report ==="
echo "Idle RSS (post-handshake): ${IDLE_RSS_KB} KB (budget < 15360 KB)"
echo "Peak RSS (10k stress):     ${PEAK_RSS_KB} KB (budget < 25600 KB)"
echo "Cold startup latency:      ${COLD_MS} ms (budget < 25 ms)"
echo "10k stress replay time:    ${STRESS_WALL_MS} ms (budget < 500 ms)"
echo "TUI frame render (median): ${FRAME_MEDIAN_MS} ms (budget < 2 ms)"
echo "TUI frame render (p95):    ${FRAME_P95_MS} ms"
echo "Stripped binary size:      ${STRIPPED_BYTES} bytes"

python3 - "$IDLE_RSS_KB" "$PEAK_RSS_KB" "$COLD_MS" "$STRESS_WALL_MS" "$FRAME_MEDIAN_MS" <<'PY'
import sys

idle_kb = int(sys.argv[1])
peak_kb = int(sys.argv[2])
cold_ms = float(sys.argv[3])
stress_ms = float(sys.argv[4])
frame_ms = float(sys.argv[5])

failures = []
if idle_kb >= 15360:
    failures.append(f"Idle RSS {idle_kb} KB >= 15360 KB")
if peak_kb >= 25600:
    failures.append(f"Peak RSS {peak_kb} KB >= 25600 KB")
if cold_ms >= 25.0:
    failures.append(f"Cold startup {cold_ms} ms >= 25 ms")
if stress_ms >= 500.0:
    failures.append(f"Stress replay {stress_ms} ms >= 500 ms")
if frame_ms >= 2.0:
    failures.append(f"TUI frame render {frame_ms} ms >= 2 ms")

if failures:
    print("BUDGET FAILURE: " + "; ".join(failures), file=sys.stderr)
    sys.exit(1)
print("ALL PERFORMANCE & MEMORY BUDGETS PASSED")
PY
