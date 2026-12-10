#!/usr/bin/env python3
"""End-to-end REPL/TUI interaction tests under a real Linux PTY.

Fifteen scenarios exercise the interactive surface that unit tests cannot cover:
streaming markdown, activity aggregation/expand, the command palette and
sidebar toggle, mode cycling with session titles, the permission gate,
bracketed paste, local `!cmd` shell execution, the live slash-command popup,
the zero-argument pickers (model/effort/mode/resume), bridged `agy`
subcommands, workspace commands, remote control, the `/help` reference card,
and `@` workspace file completion.

The tests drive the real `agy-lite` binary against `mock_agy`.
"""

from __future__ import annotations

import argparse
import fcntl
import os
import pty
import select
import shutil
import struct
import subprocess
import sys
import tempfile
import termios
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "visual"))
from verify_pty_golden import Vt100Screen  # noqa: E402

SPINNER_CHARS = "⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏"
REPO_ROOT = Path(__file__).resolve().parents[2]


class ScreenTimeout(AssertionError):
    pass


def _make_controlling_terminal() -> None:
    """Put the child in its own session with the PTY as controlling terminal.

    Without this, the line discipline swallows Ctrl+C: ISIG wants to signal a
    foreground process group, and a plain Popen child has none on this PTY.
    """
    os.setsid()
    try:
        fcntl.ioctl(0, termios.TIOCSCTTY, 0)
    except OSError:
        pass


class PtyRepl:
    """Drives one agy-lite TUI process through a PTY."""

    def __init__(
        self,
        agy_bin: str,
        mock_bin: str,
        scenario: str,
        cols: int = 120,
        rows: int = 40,
        log_file: str | None = None,
        cwd: str | None = None,
        extra_args: list[str] | None = None,
    ) -> None:
        self.cols = cols
        self.rows = rows
        self.raw = bytearray()
        self._screen_len = -1
        self._screen_text = ""
        self._tmpdir = tempfile.mkdtemp(prefix="agy-pty-")
        self.log_file = log_file or os.path.join(self._tmpdir, "mock.log")

        master_fd, slave_fd = pty.openpty()
        fcntl.ioctl(
            slave_fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0)
        )
        env = os.environ.copy()
        env.pop("NO_COLOR", None)
        env["TERM"] = "xterm-256color"
        env["XDG_CONFIG_HOME"] = self._tmpdir
        env["MOCK_SCENARIO"] = scenario
        env["MOCK_LOG_FILE"] = self.log_file

        self.proc = subprocess.Popen(
            [
                str(Path(agy_bin).resolve()),
                "--agy-bin",
                str(Path(mock_bin).resolve()),
                "--cols",
                str(cols),
                *(extra_args or []),
            ],
            stdin=slave_fd,
            stdout=slave_fd,
            stderr=slave_fd,
            env=env,
            cwd=cwd,
            close_fds=True,
            preexec_fn=_make_controlling_terminal,
        )
        os.close(slave_fd)
        self.master_fd = master_fd

    # -- I/O ---------------------------------------------------------------
    def _pump(self, timeout: float = 0.05) -> bool:
        if self.master_fd < 0:
            return False
        try:
            ready, _, _ = select.select([self.master_fd], [], [], timeout)
        except (OSError, ValueError):
            return False
        if not ready:
            return False
        try:
            data = os.read(self.master_fd, 65536)
        except OSError:
            return False
        if not data:
            return False
        self.raw.extend(data)
        return True

    def send(self, data: bytes) -> None:
        os.write(self.master_fd, data)
        self._pump(0.02)

    def screen_text(self) -> str:
        if len(self.raw) != self._screen_len:
            screen = Vt100Screen(self.cols)
            screen.feed(bytes(self.raw))
            lines = screen.rendered_lines()
            self._screen_text = "\n".join(lines) + ("\n" if lines else "")
            self._screen_len = len(self.raw)
        return self._screen_text

    def wait_for(self, needles: str | list[str], timeout: float = 10.0) -> str:
        wanted = [needles] if isinstance(needles, str) else list(needles)
        deadline = time.time() + timeout
        text = ""
        while time.time() < deadline:
            self._pump(0.05)
            text = self.screen_text()
            for needle in wanted:
                if needle in text:
                    return needle
            if self.proc.poll() is not None:
                # Drain anything the child flushed on exit.
                while self._pump(0.05):
                    pass
                text = self.screen_text()
                for needle in wanted:
                    if needle in text:
                        return needle
                break
        raise ScreenTimeout(
            f"timed out waiting for {wanted!r}\n--- SCREEN ---\n{text}\n"
            f"--- TAIL RAW ---\n{bytes(self.raw[-2000:])!r}"
        )

    def wait_absent(self, needle: str, timeout: float = 8.0) -> None:
        deadline = time.time() + timeout
        text = ""
        while time.time() < deadline:
            self._pump(0.05)
            text = self.screen_text()
            if needle not in text:
                return
        raise ScreenTimeout(
            f"timed out waiting for {needle!r} to disappear\n"
            f"--- SCREEN ---\n{text}"
        )

    # -- teardown ----------------------------------------------------------
    def close(self) -> int:
        """Dismiss overlays/permissions, clear the composer, then Ctrl+D out.

        Ctrl+C is deliberately avoided: in a real terminal it signals the whole
        foreground process group, including the ACP child process.
        """
        try:
            self.send(b"\x1b")  # close palette / cancel permission / crash dialog
        except OSError:
            pass
        settle = time.time() + 0.15
        while time.time() < settle:
            self._pump(0.02)
        try:
            self.send(b"\x7f" * 96)  # clear any composer text
        except OSError:
            pass
        settle = time.time() + 0.15
        while time.time() < settle and self.proc.poll() is None:
            self._pump(0.02)
        deadline = time.time() + 6.0
        for _ in range(3):
            if self.proc.poll() is not None:
                break
            try:
                self.send(b"\x04")
            except OSError:
                break
            settle = time.time() + 0.35
            while time.time() < settle and self.proc.poll() is None:
                self._pump(0.05)
        while self.proc.poll() is None and time.time() < deadline:
            self._pump(0.05)
        while self.proc.poll() is None and time.time() < deadline:
            self._pump(0.05)
        rc = self.proc.poll()
        if rc is None:
            self.proc.terminate()
            try:
                rc = self.proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                rc = self.proc.wait(timeout=3)
        try:
            os.close(self.master_fd)
        except OSError:
            pass
        self.master_fd = -1
        shutil.rmtree(self._tmpdir, ignore_errors=True)
        return 0 if rc is None else rc

    def __enter__(self) -> "PtyRepl":
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        if self.proc.poll() is None or self.master_fd >= 0:
            self.close()


def assert_alt_screen(pty: PtyRepl, label: str) -> None:
    raw = bytes(pty.raw)
    if b"\x1b[?1049h" not in raw:
        raise AssertionError(f"{label}: missing alt-screen enter")
    if b"\x1b[?1049l" not in raw:
        raise AssertionError(f"{label}: missing alt-screen leave on exit")


def assert_no_spinner(pty: PtyRepl, label: str) -> None:
    text = pty.screen_text()
    for ch in SPINNER_CHARS:
        if ch in text:
            raise AssertionError(f"{label}: leftover spinner frame {ch!r}")


def assert_clean_exit(rc: int, label: str) -> None:
    # 0 = Ctrl+D, 130 = deliberate double Ctrl+C.
    if rc not in (0, 130):
        raise AssertionError(f"{label}: unexpected exit code {rc}")


def run_log_lines(pty: PtyRepl) -> list[str]:
    try:
        return Path(pty.log_file).read_text(encoding="utf-8").splitlines()
    except FileNotFoundError:
        return []


# ---------------------------------------------------------------------------
# Scenarios
# ---------------------------------------------------------------------------
def scenario_streaming_markdown(agy: str, mock: str) -> None:
    label = "streaming_markdown"
    with PtyRepl(agy, mock, "basic_stream") as pty:
        pty.wait_for("ctrl+p commands")
        pty.send(b"hello\r")
        pty.wait_for(["Here is", "bold code"])
        text = pty.screen_text()
        if "日本語" not in text:
            raise AssertionError(f"{label}: split UTF-8 glyphs were corrupted")
        if "1,240 tokens" not in text:
            raise AssertionError(f"{label}: context usage missing from sidebar")
        pty.wait_for("ctrl+p commands")
        assert_no_spinner(pty, label)
        rc = pty.close()
        assert_clean_exit(rc, label)
        assert_alt_screen(pty, label)


def scenario_activity_aggregation(agy: str, mock: str) -> None:
    label = "activity_aggregation"
    with PtyRepl(agy, mock, "tool_lifecycle_and_diff") as pty:
        pty.wait_for("ctrl+p commands")
        pty.send(b"inspect the file\r")
        pty.wait_for("+ 1 command, 1 edit, 1 thought, 1 tool")
        collapsed = pty.screen_text()
        if "Read (src/demo.cpp)" in collapsed:
            raise AssertionError(f"{label}: activity was expanded before Ctrl+O")
        pty.send(b"\x0f")  # Ctrl+O expands the latest activity block
        pty.wait_for("Read")
        expanded = pty.screen_text()
        if expanded == collapsed:
            raise AssertionError(f"{label}: Ctrl+O did not change the rendered activity")
        rc = pty.close()
        assert_clean_exit(rc, label)
        assert_alt_screen(pty, label)


def scenario_palette_and_sidebar(agy: str, mock: str) -> None:
    label = "palette_sidebar"
    with PtyRepl(agy, mock, "basic_stream") as pty:
        pty.wait_for("Context")
        pty.send(b"\x10")  # Ctrl+P
        pty.wait_for("Switch mode: Build")
        pty.send(b"sidebar")
        pty.wait_for("Toggle sidebar")
        pty.send(b"\r")
        pty.wait_absent("Context")
        # Palette can also quit cleanly.
        pty.send(b"\x10")
        pty.wait_for("Switch mode: Build")
        pty.send(b"quit")
        pty.wait_for("Quit")
        pty.send(b"\r")
        rc = pty.close()
        assert_clean_exit(rc, label)
        assert_alt_screen(pty, label)


def scenario_mode_cycle_and_title(agy: str, mock: str) -> None:
    label = "mode_title"
    with PtyRepl(agy, mock, "basic_stream") as pty:
        pty.wait_for("Mock Session Title")
        pty.wait_for("Build")
        pty.send(b"\x1b[Z")  # Shift+Tab
        pty.wait_for("Accept edits")
        log = "\n".join(run_log_lines(pty))
        if "session/set_mode" not in log or "accept-edits" not in log:
            raise AssertionError(
                f"{label}: backend did not receive session/set_mode: {log!r}"
            )
        rc = pty.close()
        assert_clean_exit(rc, label)
        assert_alt_screen(pty, label)


def scenario_permission_approve(agy: str, mock: str) -> None:
    label = "permission_approve"
    with PtyRepl(agy, mock, "permission_gate") as pty:
        pty.wait_for("ctrl+p commands")
        pty.send(b"run it\r")
        pty.wait_for(["Run echo approved", "Permission"])
        pty.send(b"y")
        pty.wait_for("selected:allow-once")
        pty.wait_for("Allowed once")
        rc = pty.close()
        assert_clean_exit(rc, label)
        assert_alt_screen(pty, label)


def scenario_bracketed_paste(agy: str, mock: str) -> None:
    label = "bracketed_paste"
    with PtyRepl(agy, mock, "basic_stream") as pty:
        pty.wait_for("ctrl+p commands")
        payload = b"\x1b[200~" + b"\n".join(
            f"pasted line {i}".encode() for i in range(1, 7)
        ) + b"\x1b[201~"
        pty.send(payload)
        pty.wait_for("[Pasted 6 lines]")
        if "pasted line 6" in pty.screen_text():
            raise AssertionError(f"{label}: raw pasted lines leaked into the composer")
        rc = pty.close()
        assert_clean_exit(rc, label)
        assert_alt_screen(pty, label)


def scenario_local_shell(agy: str, mock: str) -> None:
    label = "local_shell"
    with PtyRepl(agy, mock, "basic_stream") as pty:
        pty.wait_for("ctrl+p commands")
        pty.send(b"!echo PTY_LOCAL_OK\r")
        pty.wait_for("PTY_LOCAL_OK")
        log = run_log_lines(pty)
        if any(line.startswith("session/prompt") for line in log):
            raise AssertionError(
                f"{label}: local !cmd was forwarded to the ACP backend: {log!r}"
            )
        rc = pty.close()
        assert_clean_exit(rc, label)
        assert_alt_screen(pty, label)


def scenario_slash_popup(agy: str, mock: str) -> None:
    label = "slash_popup"
    with PtyRepl(agy, mock, "server_commands") as pty:
        pty.wait_for("ctrl+p commands")
        pty.wait_for("Mock Session Title")
        pty.send(b"/")
        for needle in ("/help", "/model", "/resume"):
            pty.wait_for(needle)
        text = pty.screen_text()
        help_line = next((line for line in text.splitlines() if "/help" in line), "")
        if "local" not in help_line:
            raise AssertionError(f"{label}: /help was not tagged local: {help_line!r}")

        # Enter runs the selected local command instead of submitting "/".
        pty.send(b"help")
        pty.wait_for("/help")
        pty.send(b"\r")
        pty.wait_for(["Keyboard shortcuts", "Commands"])
        if any(line.startswith("session/prompt|/") for line in run_log_lines(pty)):
            raise AssertionError(f"{label}: bare slash text reached the backend")

        # Server-advertised commands are forwarded verbatim. Type a prefix so
        # the filtered popup surfaces the server entry, which sits below the
        # fold of the unfiltered catalogue.
        pty.send(b"/compact")
        pty.wait_for("/compact")
        pty.wait_for("server")
        text = pty.screen_text()
        compact_line = next(
            (
                line
                for line in text.splitlines()
                if "/compact" in line and "server" in line
            ),
            "",
        )
        if not compact_line:
            raise AssertionError(
                f"{label}: /compact was not tagged server: {text!r}"
            )
        pty.send(b"\r")
        pty.wait_for("ECHO:/compact")
        log = run_log_lines(pty)
        if "session/prompt|/compact" not in log:
            raise AssertionError(
                f"{label}: /compact was not forwarded to session/prompt: {log!r}"
            )
        rc = pty.close()
        assert_clean_exit(rc, label)
        assert_alt_screen(pty, label)


def scenario_zero_arg_pickers(agy: str, mock: str) -> None:
    label = "zero_arg_pickers"
    with PtyRepl(agy, mock, "basic_stream") as pty:
        pty.wait_for("ctrl+p commands")
        pty.wait_for("Mock Session Title")

        pty.send(b"/model\r")
        pty.wait_for("Select model")
        pty.wait_for("mock-model-b")
        pty.send(b"\x1b[B")  # Down: mock-model-a -> mock-model-b
        pty.send(b"\r")
        pty.wait_for("Model set to mock-model-b")

        pty.send(b"/effort\r")
        pty.wait_for("Select reasoning effort")
        pty.wait_for("xhigh")
        pty.send(b"\x1b[B")  # Down: high -> xhigh
        pty.send(b"\r")
        pty.wait_for("Effort set to xhigh")

        pty.send(b"/mode\r")
        pty.wait_for("Select execution mode")
        pty.send(b"\x1b[B")  # Down: Build -> Accept edits
        pty.send(b"\r")
        pty.wait_for("Mode set to accept-edits")

        pty.send(b"/resume\r")
        pty.wait_for("Resume session")
        pty.wait_for("Mock Session Title")
        pty.send(b"\r")
        pty.wait_for("Resuming session")
        pty.wait_for("Resumed Mock Session")

        log = "\n".join(run_log_lines(pty))
        expected = [
            "session/set_config_option|sess-mock-1,model,mock-model-b",
            "session/set_config_option|sess-mock-1,thought_level,xhigh",
            "session/set_mode|sess-mock-1,accept-edits",
            "session/list",
            "session/load|sess-mock-1",
        ]
        for needle in expected:
            if needle not in log:
                raise AssertionError(
                    f"{label}: missing RPC {needle!r} in mock log:\n{log}"
                )
        rc = pty.close()
        assert_clean_exit(rc, label)
        assert_alt_screen(pty, label)


def scenario_agent_picker(agy: str, mock: str) -> None:
    label = "agent_picker"
    with PtyRepl(agy, mock, "basic_stream") as pty:
        pty.wait_for("ctrl+p commands")
        pty.send(b"/agent\r")
        pty.wait_for("Select agent")
        pty.wait_for("reviewer")
        pty.send(b"\x1b[B")  # Down: default -> reviewer
        pty.send(b"\r")
        pty.wait_for("Agent set to reviewer")
        rc = pty.close()
        assert_clean_exit(rc, label)
        assert_alt_screen(pty, label)


def scenario_bridged_commands(agy: str, mock: str) -> None:
    label = "bridged_commands"
    with PtyRepl(agy, mock, "basic_stream") as pty:
        pty.wait_for("ctrl+p commands")
        pty.send(b"/models\r")
        pty.wait_for("mock-model-a")
        pty.wait_for("agy models")
        pty.send(b"/mcp\r")
        pty.wait_for("mock-mcp: connected")
        pty.send(b"/plugin\r")
        pty.wait_for("mock-plugin: enabled")
        pty.send(b"/conversations\r")
        pty.wait_for("Mock conversation")
        pty.send(b"/changelog\r")
        pty.wait_for("v0.1.0 mock changelog")
        rc = pty.close()
        assert_clean_exit(rc, label)
        assert_alt_screen(pty, label)


def scenario_workspace_and_side_query(agy: str, mock: str) -> None:
    label = "workspace_and_side_query"
    with PtyRepl(agy, mock, "basic_stream", cwd=str(REPO_ROOT)) as pty:
        pty.wait_for("ctrl+p commands")
        pty.send(b"/permissions\r")
        pty.wait_for("Auto-approve")
        pty.send(b"/context\r")
        pty.wait_for("Context window")
        pty.send(b"/skills\r")
        pty.wait_for("Skills (")
        pty.send(b"/codesearch TuiApp\r")
        pty.wait_for("TuiApp")
        pty.send(b"/diff\r")
        pty.wait_for("Workspace diff")
        pty.wait_for("not a git repository")
        pty.send(b"/config\r")
        pty.wait_for("opencode-amoled")
        pty.send(b"/title Workspace Session\r")
        pty.wait_for("Session title set to Workspace Session")
        pty.send(b"/add-dir /tmp\r")
        pty.wait_for("Added workspace directory /tmp")
        pty.send(b"/btw hello\r")
        pty.wait_for("btw")
        rc = pty.close()
        assert_clean_exit(rc, label)
        assert_alt_screen(pty, label)


def scenario_remote_control(agy: str, mock: str) -> None:
    label = "remote_control"
    with PtyRepl(
        agy,
        mock,
        "basic_stream",
        extra_args=["--remote-control"],
    ) as pty:
        pty.wait_for("ctrl+p commands")
        pty.wait_for("Remote control daemon started.")
        pty.wait_for("● RC")
        pty.send(b"/remote-control status\r")
        pty.wait_for("Daemon status: active")
        pty.send(b"/remote-control stop\r")
        pty.wait_for("Daemon stopped.")
        rc = pty.close()
        assert_clean_exit(rc, label)
        assert_alt_screen(pty, label)


def scenario_help_card(agy: str, mock: str) -> None:
    label = "help_card"
    with PtyRepl(agy, mock, "long_output") as pty:
        pty.wait_for("ctrl+p commands")
        pty.send(b"scroll\r")
        pty.wait_for("Scrollable transcript line 70")
        pty.send(b"/help\r")
        pty.wait_for("Keyboard shortcuts")
        text = pty.screen_text()
        for needle in ("/thinking", "/sidebar", "/copy", "/resume", "ctrl+p"):
            if needle not in text:
                raise AssertionError(
                    f"{label}: {needle!r} missing from the visible help card"
                )
        rc = pty.close()
        assert_clean_exit(rc, label)
        assert_alt_screen(pty, label)


def scenario_file_completion(agy: str, mock: str) -> None:
    label = "file_completion"
    with PtyRepl(agy, mock, "server_commands", cwd=str(REPO_ROOT)) as pty:
        pty.wait_for("ctrl+p commands")
        pty.send(b"@README")
        pty.wait_for(["Files", "README.md"])
        pty.send(b"\t")
        pty.wait_for("@README.md")
        pty.wait_absent("Files")
        pty.send(b"\r")
        pty.wait_for("ECHO:@README.md")
        rc = pty.close()
        assert_clean_exit(rc, label)
        assert_alt_screen(pty, label)


SCENARIOS = [
    ("streaming markdown + usage", scenario_streaming_markdown),
    ("activity aggregation + Ctrl+O", scenario_activity_aggregation),
    ("Ctrl+P palette + sidebar toggle", scenario_palette_and_sidebar),
    ("Shift+Tab modes + session title", scenario_mode_cycle_and_title),
    ("permission gate approval", scenario_permission_approve),
    ("bracketed paste placeholder", scenario_bracketed_paste),
    ("local !cmd shell", scenario_local_shell),
    ("slash popup + server forwarding", scenario_slash_popup),
    ("zero-arg model/effort/mode/resume pickers", scenario_zero_arg_pickers),
    ("/agent picker", scenario_agent_picker),
    ("bridged agy subcommands", scenario_bridged_commands),
    ("workspace commands + side query", scenario_workspace_and_side_query),
    ("remote-control startup and command", scenario_remote_control),
    ("/help reference card", scenario_help_card),
    ("@ workspace file completion", scenario_file_completion),
]


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--agy", default="build/agy-lite", help="agy-lite binary")
    parser.add_argument(
        "--mock", default="build/tests/mock_agy", help="mock_agy binary"
    )
    parser.add_argument(
        "--only", action="append", default=[], help="substring of scenario to run"
    )
    args = parser.parse_args()

    if not Path(args.agy).is_file():
        print(f"ERROR: agy-lite binary not found: {args.agy}", file=sys.stderr)
        return 2
    if not Path(args.mock).is_file():
        print(f"ERROR: mock_agy binary not found: {args.mock}", file=sys.stderr)
        return 2

    failed = 0
    total = len(SCENARIOS)
    for index, (name, fn) in enumerate(SCENARIOS, start=1):
        if args.only and not any(term in name for term in args.only):
            continue
        try:
            fn(args.agy, args.mock)
        except Exception as exc:  # noqa: BLE001 - report and continue
            failed += 1
            print(f"FAIL [{index}/{total}] {name}: {exc}", file=sys.stderr)
        else:
            print(f"PASS [{index}/{total}] {name}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
