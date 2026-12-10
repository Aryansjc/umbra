#!/usr/bin/env python3
"""Real Linux PTY & VT100 visual golden verifier for agy-lite."""

from __future__ import annotations

import argparse
import fcntl
import os
import pty
import re
import select
import struct
import subprocess
import sys
import termios
import time
import unicodedata
from pathlib import Path

SPINNER_CHARS = set("⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏")
ALT_SCREEN_PATTERNS = (b"\x1b[?1049h", b"\x1b[?47h")
CSI_RE = re.compile(r"\x1b\[([0-9;?]*)([A-Za-z])")
REPO_ROOT = Path(__file__).resolve().parents[2]


def char_display_width(ch: str) -> int:
    code = ord(ch)
    if code < 0x20 or (0x7F <= code <= 0x9F):
        return 0
    if unicodedata.combining(ch):
        return 0
    if code in (0x200B, 0x200C, 0x200D, 0xFEFF) or (0xFE00 <= code <= 0xFE0F):
        return 0
    eaw = unicodedata.east_asian_width(ch)
    if eaw in ("W", "F"):
        return 2
    # Standard terminal wide emoji blocks
    if (
        0x1F300 <= code <= 0x1FAFF
        or 0x2600 <= code <= 0x26FF
        or code in (0x2705, 0x270A, 0x270B, 0x2728, 0x274C, 0x274E, 0x2757, 0x2B50, 0x2B55)
    ):
        # Note: U+2713 (✓), U+276F (❯), U+2500 (─) are narrow (1 col)
        if code not in (0x2713, 0x276F, 0x2500):
            return 2
    return 1


def str_display_width(s: str) -> int:
    return sum(char_display_width(c) for c in s)


class Vt100Screen:
    """Scrollback-capable VT100 cursor/erase simulator."""

    def __init__(self, cols: int) -> None:
        self.cols = cols
        self.rows: list[list[str]] = [[]]
        self.cur_row = 0
        self.cur_col = 0
        self.pending_wrap = False

    def _ensure_row(self, r: int) -> None:
        while len(self.rows) <= r:
            self.rows.append([])

    def _put_char(self, ch: str) -> None:
        w = char_display_width(ch)
        if w == 0:
            return
        if self.pending_wrap or self.cur_col + w > self.cols:
            self.cur_row += 1
            self.cur_col = 0
            self.pending_wrap = False
        self._ensure_row(self.cur_row)
        row = self.rows[self.cur_row]
        while len(row) < self.cur_col:
            row.append(" ")
        if self.cur_col == len(row):
            row.append(ch)
            if w == 2:
                row.append("")  # placeholder for second half of wide glyph
        else:
            row[self.cur_col] = ch
            if w == 2:
                if self.cur_col + 1 == len(row):
                    row.append("")
                else:
                    row[self.cur_col + 1] = ""
        self.cur_col += w
        if self.cur_col >= self.cols:
            self.pending_wrap = True

    def feed(self, data: bytes) -> None:
        text = data.decode("utf-8", errors="replace")
        i = 0
        n = len(text)
        while i < n:
            ch = text[i]
            if ch == "\x1b":
                if i + 1 < n and text[i + 1] == "[":
                    j = i + 2
                    while j < n and not (0x40 <= ord(text[j]) <= 0x7E):
                        j += 1
                    if j < n:
                        params = text[i + 2 : j]
                        cmd = text[j]
                        self._handle_csi(params, cmd)
                        i = j + 1
                        continue
                elif i + 1 < n and text[i + 1] == "]":
                    j = i + 2
                    while j < n:
                        if text[j] == "\x07":
                            j += 1
                            break
                        if text[j] == "\x1b" and j + 1 < n and text[j + 1] == "\\":
                            j += 2
                            break
                        j += 1
                    i = j
                    continue
                i += 2
                continue
            if ch == "\r":
                self.cur_col = 0
                self.pending_wrap = False
                i += 1
                continue
            if ch == "\n":
                self.cur_row += 1
                self.pending_wrap = False
                self._ensure_row(self.cur_row)
                i += 1
                continue
            self._put_char(ch)
            i += 1

    def _handle_csi(self, params: str, cmd: str) -> None:
        if cmd == "m":
            return  # SGR color/style
        if cmd in ("H", "f"):
            parts = params.split(";") if params else []
            row = int(parts[0]) if len(parts) > 0 and parts[0].isdigit() else 1
            col = int(parts[1]) if len(parts) > 1 and parts[1].isdigit() else 1
            self.cur_row = max(0, row - 1)
            self.cur_col = max(0, col - 1)
            self.pending_wrap = False
            self._ensure_row(self.cur_row)
            return
        if cmd == "G":
            col = int(params) if params.isdigit() else 1
            self.cur_col = max(0, col - 1)
            self.pending_wrap = False
            return
        if cmd == "d":
            row = int(params) if params.isdigit() else 1
            self.cur_row = max(0, row - 1)
            self.pending_wrap = False
            self._ensure_row(self.cur_row)
            return
        if cmd == "A":
            cnt = int(params) if params.isdigit() else 1
            self.cur_row = max(0, self.cur_row - max(1, cnt))
            self.pending_wrap = False
        elif cmd == "B":
            cnt = int(params) if params.isdigit() else 1
            self.cur_row += max(1, cnt)
            self.pending_wrap = False
            self._ensure_row(self.cur_row)
        elif cmd == "J":
            mode = int(params) if params.isdigit() else 0
            if mode == 0:
                self._ensure_row(self.cur_row)
                self.rows[self.cur_row] = self.rows[self.cur_row][: self.cur_col]
                del self.rows[self.cur_row + 1 :]
            elif mode == 1:
                self._ensure_row(self.cur_row)
                self.rows[self.cur_row] = [""] * self.cur_col + self.rows[self.cur_row][self.cur_col :]
                for r in range(self.cur_row):
                    self.rows[r] = []
            elif mode in (2, 3):
                self.rows = [[]]
                self.cur_row = 0
                self.cur_col = 0
                self.pending_wrap = False
        elif cmd == "K":
            mode = int(params) if params.isdigit() else 0
            self._ensure_row(self.cur_row)
            row = self.rows[self.cur_row]
            if mode == 0:
                self.rows[self.cur_row] = row[: self.cur_col]
            elif mode == 1:
                self.rows[self.cur_row] = [""] * self.cur_col + row[self.cur_col :]
            elif mode == 2:
                self.rows[self.cur_row] = []

    def rendered_lines(self) -> list[str]:
        out = ["".join(r).rstrip() for r in self.rows]
        while out and out[-1] == "":
            out.pop()
        return out


def run_under_pty(cmd: list[str], cols: int, env_extra: dict[str, str] | None = None) -> tuple[int, bytes]:
    master_fd, slave_fd = pty.openpty()
    fcntl.ioctl(slave_fd, termios.TIOCSWINSZ, struct.pack("HHHH", 40, cols, 0, 0))

    env = os.environ.copy()
    env["TERM"] = "xterm-256color"
    env.pop("NO_COLOR", None)
    if env_extra:
        env.update(env_extra)

    proc = subprocess.Popen(
        cmd,
        stdin=slave_fd,
        stdout=slave_fd,
        stderr=slave_fd,
        env=env,
        close_fds=True,
        cwd=str(REPO_ROOT),
    )
    os.close(slave_fd)

    chunks: list[bytes] = []
    try:
        while True:
            rlist, _, _ = select.select([master_fd], [], [], 5.0)
            if not rlist:
                if proc.poll() is not None:
                    break
                continue
            try:
                data = os.read(master_fd, 65536)
            except OSError:
                break
            if not data:
                break
            chunks.append(data)
    finally:
        os.close(master_fd)
    rc = proc.wait(timeout=5)
    return rc, b"".join(chunks)


def run_tui_under_pty(
    cmd: list[str], cols: int, rows: int = 40, timeout: float = 8.0
) -> tuple[int, bytes]:
    """Run an interactive TUI under a PTY, quit with `q` once output settles."""
    master_fd, slave_fd = pty.openpty()
    fcntl.ioctl(slave_fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))

    env = os.environ.copy()
    env["TERM"] = "xterm-256color"
    env.pop("NO_COLOR", None)

    proc = subprocess.Popen(
        cmd,
        stdin=slave_fd,
        stdout=slave_fd,
        stderr=slave_fd,
        env=env,
        close_fds=True,
        cwd=str(REPO_ROOT),
    )
    os.close(slave_fd)

    chunks: list[bytes] = []
    started = time.time()
    last_data = time.time()
    sent_quit = False
    try:
        while time.time() - started < timeout:
            rlist, _, _ = select.select([master_fd], [], [], 0.05)
            if rlist:
                try:
                    data = os.read(master_fd, 65536)
                except OSError:
                    break
                if not data:
                    break
                chunks.append(data)
                last_data = time.time()
            else:
                quiet_for = time.time() - last_data
                if chunks and not sent_quit and quiet_for > 0.35:
                    os.write(master_fd, b"q")
                    sent_quit = True
                if proc.poll() is not None:
                    break
                if not sent_quit and quiet_for > timeout - 1.5:
                    os.write(master_fd, b"q")
                    sent_quit = True
    finally:
        os.close(master_fd)
    try:
        rc = proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()
        rc = proc.wait(timeout=5)
    return rc, b"".join(chunks)


def verify_tui_fixture(
    agy_bin: str, fixture_path: Path, cols: int, update_golden: bool
) -> None:
    rc, raw = run_tui_under_pty(
        [
            agy_bin,
            "--replay",
            str(fixture_path),
            "--replay-speed",
            "0",
            "--replay-tui",
            "--cols",
            str(cols),
        ],
        cols,
    )
    if rc != 0:
        raise AssertionError(f"TUI {fixture_path.name}@{cols}: exited with {rc}")

    # Alternate-screen lifecycle and absolute cursor addressing are mandatory.
    if b"\x1b[?1049h" not in raw:
        raise AssertionError(f"TUI {fixture_path.name}@{cols}: missing alt-screen enter")
    if b"\x1b[?1049l" not in raw:
        raise AssertionError(f"TUI {fixture_path.name}@{cols}: missing alt-screen leave")
    if re.search(rb"\x1b\[\d+;\d+H", raw) is None:
        raise AssertionError(f"TUI {fixture_path.name}@{cols}: no CUP cursor addressing emitted")

    screen = Vt100Screen(cols)
    screen.feed(raw)
    lines = screen.rendered_lines()
    final_text = "\n".join(lines) + "\n"

    for ch in SPINNER_CHARS:
        if ch in final_text:
            raise AssertionError(
                f"TUI {fixture_path.name}@{cols}: leftover spinner frame {ch!r}"
            )
    if "Thinking…" in final_text:
        raise AssertionError(f"TUI {fixture_path.name}@{cols}: leftover live 'Thinking…' timer")
    if "file:///" in final_text:
        raise AssertionError(f"TUI {fixture_path.name}@{cols}: raw file URL leaked into the TUI")

    for idx, line in enumerate(lines, start=1):
        width = str_display_width(line)
        if width > cols:
            raise AssertionError(
                f"TUI {fixture_path.name}@{cols} line {idx}: width {width} > {cols}: {line!r}"
            )

    if "ctrl+p commands" not in final_text:
        raise AssertionError(f"TUI {fixture_path.name}@{cols}: footer hint missing")
    if "Build" not in final_text:
        raise AssertionError(f"TUI {fixture_path.name}@{cols}: mode badge missing")
    if cols >= 120:
        if "Context" not in final_text:
            raise AssertionError(f"TUI {fixture_path.name}@{cols}: sidebar Context panel missing")
        if fixture_path.name == "tools_and_diffs.jsonl" and "Modified Files" not in final_text:
            raise AssertionError(f"TUI {fixture_path.name}@{cols}: sidebar files panel missing")
    else:
        if "Context" in final_text:
            raise AssertionError(f"TUI {fixture_path.name}@{cols}: sidebar should collapse")

    golden_path = fixture_path.parent / f"{fixture_path.stem}.tui.golden.{cols}.txt"
    if update_golden:
        golden_path.write_text(final_text, encoding="utf-8")
    else:
        if not golden_path.exists():
            raise AssertionError(f"Missing TUI golden file: {golden_path}")
        expected = golden_path.read_text(encoding="utf-8")
        if final_text != expected:
            raise AssertionError(
                f"TUI {fixture_path.name}@{cols} golden mismatch!\n"
                f"--- EXPECTED ---\n{expected}\n--- ACTUAL ---\n{final_text}"
            )


def verify_fixture(agy_bin: str, fixture_path: Path, cols: int, update_golden: bool) -> None:
    rc, raw = run_under_pty(
        [agy_bin, "--replay", str(fixture_path), "--replay-speed", "0", "--cols", str(cols)],
        cols,
    )
    if rc != 0:
        raise AssertionError(f"{fixture_path.name}@{cols}: exited with {rc}, output={raw!r}")

    # Assert 2: zero alternate screen buffer escapes
    for pat in ALT_SCREEN_PATTERNS:
        if pat in raw:
            raise AssertionError(f"{fixture_path.name}@{cols}: found forbidden alt-screen escape {pat!r}")

    screen = Vt100Screen(cols)
    screen.feed(raw)
    lines = screen.rendered_lines()
    final_text = "\n".join(lines) + "\n"

    # Assert 1: zero leftover spinner frames or live "Thinking..." timers
    for ch in SPINNER_CHARS:
        if ch in final_text:
            raise AssertionError(f"{fixture_path.name}@{cols}: leftover spinner frame {ch!r} in final screen")
    if "Thinking…" in final_text:
        raise AssertionError(f"{fixture_path.name}@{cols}: leftover live 'Thinking…' timer in final screen")

    # Assert 3: every visible line has display width <= cols
    for idx, line in enumerate(lines, start=1):
        w = str_display_width(line)
        if w > cols:
            raise AssertionError(
                f"{fixture_path.name}@{cols} line {idx}: display width {w} > {cols}: {line!r}"
            )

    # Assert 4: links render as labels; raw file URLs never reach the screen.
    if "file:///" in final_text:
        raise AssertionError(f"{fixture_path.name}@{cols}: raw file:/// URL leaked into the screen")

    # Assert 5: prompt bar keeps the AMOLED card background and bold chevron on color TTYs.
    if b"\x1b[48;2;22;22;22m" not in raw:
        raise AssertionError(f"{fixture_path.name}@{cols}: prompt bar missing card background")
    if b"\x1b[1m\xe2\x9d\xaf" not in raw:
        raise AssertionError(f"{fixture_path.name}@{cols}: prompt chevron is not bold")

    if fixture_path.name == "live_acp_sample.jsonl":
        required = [
            "● Summary",
            "  The file has 60 lines. See project docs.",
            "  ⎿  Read 60 lines  (Ctrl+O or /expand #2)",
            "∴ Thought  (Ctrl+O or /expand #3)",
            "● No streamed thoughts this time.",
            "  ✓ 1.0s · 1 tool · 16.3k in / 200 out / 10.4k cache · 72 thought · ctx 1.4%",
            "  ✓ 0.2s · 0 tools · 510 in / 18 out / 300 cache · 17 thought · ctx 1.5%",
        ]
        for needle in required:
            if needle not in final_text:
                raise AssertionError(
                    f"{fixture_path.name}@{cols}: missing expected output {needle!r}\n--- ACTUAL ---\n{final_text}"
                )
        if "\n\n\n" in final_text:
            raise AssertionError(f"{fixture_path.name}@{cols}: found more than one blank line between blocks")
        anchor = final_text.find("● Summary\n")
        if anchor < 0 or not final_text[anchor + len("● Summary\n"):].startswith("  "):
            raise AssertionError(f"{fixture_path.name}@{cols}: answer continuation is not in the 2-space lane")

    # Assert 4: exact golden match
    stem = fixture_path.stem
    golden_path = fixture_path.parent / f"{stem}.golden.{cols}.txt"
    if update_golden:
        golden_path.write_text(final_text, encoding="utf-8")
    else:
        if not golden_path.exists():
            raise AssertionError(f"Missing golden file: {golden_path}")
        expected = golden_path.read_text(encoding="utf-8")
        if final_text != expected:
            raise AssertionError(
                f"{fixture_path.name}@{cols} golden mismatch!\n--- EXPECTED ---\n{expected}\n--- ACTUAL ---\n{final_text}"
            )

    # Assert 5: NO_COLOR=1 piped (non-TTY) produces zero ESC bytes
    pipe_env = os.environ.copy()
    pipe_env["NO_COLOR"] = "1"
    res = subprocess.run(
        [agy_bin, "--replay", str(fixture_path), "--replay-speed", "0", "--cols", str(cols)],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=pipe_env,
        timeout=5,
        check=True,
    )
    if b"\x1b" in res.stdout:
        raise AssertionError(f"{fixture_path.name}@{cols}: NO_COLOR=1 piped output contains ESC bytes")

    # Assert 6: NO_COLOR=1 under a TTY also emits zero ESC bytes.
    nrc, nraw = run_under_pty(
        [agy_bin, "--replay", str(fixture_path), "--replay-speed", "0", "--cols", str(cols)],
        cols,
        {"NO_COLOR": "1"},
    )
    if nrc != 0:
        raise AssertionError(f"{fixture_path.name}@{cols}: NO_COLOR=1 exited with {nrc}")
    if b"\x1b" in nraw:
        raise AssertionError(f"{fixture_path.name}@{cols}: NO_COLOR=1 TTY output contains ESC bytes")
    ns = Vt100Screen(cols)
    ns.feed(nraw)
    nl = ns.rendered_lines()
    if not any("❯" in line for line in nl):
        raise AssertionError(f"{fixture_path.name}@{cols}: NO_COLOR prompt missing ❯ prefix")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("agy_lite_bin", help="Path to agy-lite binary")
    parser.add_argument("--update-golden", action="store_true", help="Write golden files")
    args = parser.parse_args()

    fixtures_dir = Path(__file__).resolve().parent / "fixtures"
    fixtures = [
        fixtures_dir / "multi_turn_markdown.jsonl",
        fixtures_dir / "tools_and_diffs.jsonl",
        fixtures_dir / "long_wrapping_utf8.jsonl",
        fixtures_dir / "live_acp_sample.jsonl",
    ]
    for fx in fixtures:
        for cols in (80, 160):
            verify_fixture(args.agy_lite_bin, fx, cols, args.update_golden)
            print(f"PASS {fx.name} @ {cols} cols (inline)")
            verify_tui_fixture(args.agy_lite_bin, fx, cols, args.update_golden)
            print(f"PASS {fx.name} @ {cols} cols (tui)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
