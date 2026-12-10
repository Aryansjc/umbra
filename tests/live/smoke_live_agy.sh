#!/usr/bin/env bash
set -euo pipefail

if [[ "${RUN_LIVE_AGY_TESTS:-0}" != "1" ]]; then
    echo "Skipping live agy smoke test (set RUN_LIVE_AGY_TESTS=1 to run)."
    exit 0
fi

AGY_LITE_BIN="${1:-./build/agy-lite}"
CAPTURE_FILE="$(mktemp --tmpdir agy_live_capture.XXXXXX.jsonl)"
trap 'rm -f "$CAPTURE_FILE"' EXIT

if [[ ! -x "$AGY_LITE_BIN" ]]; then
    echo "ERROR: agy-lite binary not found: $AGY_LITE_BIN" >&2
    exit 1
fi

echo "==> Checking 'agy acp --help'..."
agy acp --help >/dev/null

echo "==> Running live ACP prompt with --dump-events..."
OUT=$("$AGY_LITE_BIN" --dump-events "$CAPTURE_FILE" --use-acp -p "Reply with exactly the word PONG and nothing else.")
echo "$OUT"

if [[ "$OUT" != *"PONG"* ]]; then
    echo "ERROR: Expected PONG in live output" >&2
    exit 1
fi

if [[ ! -s "$CAPTURE_FILE" ]]; then
    echo "ERROR: Capture file was not written: $CAPTURE_FILE" >&2
    exit 1
fi

python3 - "$CAPTURE_FILE" <<'PY'
import json, sys

count = 0
with open(sys.argv[1], "r", encoding="utf-8") as f:
    for idx, line in enumerate(f, start=1):
        obj = json.loads(line)
        assert "ts_ms" in obj and obj["dir"] in ("in", "out") and "payload" in obj, f"bad line {idx}"
        count += 1
assert count > 0, "capture file empty"
print(f"Validated {count} NDJSON frames in {sys.argv[1]}")
PY

echo "==> Replaying captured session offline..."
"$AGY_LITE_BIN" --replay "$CAPTURE_FILE" --replay-speed 0 >/dev/null
echo "Live smoke + replay PASS"
