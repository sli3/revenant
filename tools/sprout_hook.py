#!/usr/bin/env python3
"""Claude Code hook -> desk pet activity.

Claude Code runs this on each hook event (configured in ~/.claude/settings.json,
see install_hooks.py). It reads the event JSON on stdin, works out what Claude is
doing (thinking, reading, writing, running a command, waiting for you, done) and
tells the board with POST /activity.

When the event is the Bash tool starting `codex exec ...`, it also tells the board
that Codex has started (writing, fixing or reviewing, from the command's form) and
starts sprout_codex_watch.py, which reports when Codex finishes and pushes your
Codex limits.

It never blocks or changes anything: the hook is registered with "async": true,
it always exits 0 and it prints nothing.

Config: ~/.config/sprout/config.json (shared with sprout_statusline.py)
    {"board": "http://BOARD-IP", "token": "<SPROUT_TOKEN from secrets.h>"}
"""
import json
import os
import re
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

CONFIG_PATH = Path("~/.config/sprout/config.json").expanduser()
CACHE_DIR = Path("~/.cache/sprout").expanduser()
LAST_PATH = CACHE_DIR / "hook_last.json"
WATCHER = Path(__file__).resolve().with_name("sprout_codex_watch.py")
WATCH_PID = CACHE_DIR / "codex_watch.pid"

READ_TOOLS = {"Read", "Grep", "Glob", "LS", "WebFetch", "WebSearch", "NotebookRead", "BashOutput"}
WRITE_TOOLS = {"Edit", "Write", "MultiEdit", "NotebookEdit"}
# Matches any `codex exec` command; codex_role() below tells the three forms apart
CODEX_RE = re.compile(r"^\s*codex\s+exec\b")
DEDUPE_S = 3          # skip repeating the same state for the same session within this many seconds
ALWAYS_SEND = {"input", "error", "done", "idle"}


def load_config():
    try:
        cfg = json.loads(CONFIG_PATH.read_text())
        return cfg["board"].rstrip("/"), cfg["token"]
    except Exception:
        return None, None


def post(board, token, path, payload):
    req = urllib.request.Request(
        board + path,
        data=json.dumps(payload).encode(),
        headers={"Content-Type": "application/json", "X-Sprout-Token": token},
        method="POST",
    )
    try:
        urllib.request.urlopen(req, timeout=1.5).read()
    except Exception:
        pass   # board offline or asleep: the desk pet is never worth slowing Claude down for


def codex_role(cmd: str) -> str:
    if re.search(r"\bexec\s+resume\b", cmd):
        return "fix"        # follow-up on an earlier Codex session
    if re.search(r"(^|\s)-m\s", cmd):
        return "review"     # reviewer / debugger model
    return "write"


def classify(ev: dict):
    """Returns (claude_state or None, codex_role or None)."""
    name = ev.get("hook_event_name", "")
    tool = ev.get("tool_name", "") or ""
    if name == "UserPromptSubmit":
        return "think", None
    if name == "PreToolUse":
        if tool == "Bash":
            cmd = str((ev.get("tool_input") or {}).get("command", ""))
            if CODEX_RE.match(cmd):
                return "delegate", codex_role(cmd)
            return "run", None
        if tool in READ_TOOLS or tool.startswith("mcp__"):
            return "read", None
        if tool in WRITE_TOOLS:
            return "write", None
        return "think", None
    if name == "PostToolUse":
        return "think", None
    if name in ("PostToolUseFailure", "StopFailure"):
        return "error", None
    if name == "PermissionRequest":
        return "input", None
    if name == "Notification":
        # install_hooks.py registers this only for permission_prompt, elicitation_dialog and
        # agent_needs_input; skip anything else in case the matcher was edited
        kind = str(ev.get("notification_type", "")).lower()
        if kind in ("idle_prompt", "auth_success", "agent_completed") or kind.startswith("quota_"):
            return None, None
        return "input", None
    if name == "Stop":
        return "done", None
    if name in ("SessionEnd", "Interrupt"):
        return "idle", None
    return None, None


def is_duplicate(state: str, session: str, now: float) -> bool:
    if state in ALWAYS_SEND:
        return False
    try:
        last = json.loads(LAST_PATH.read_text())
        if last.get("s") == state and last.get("id") == session and now - last.get("t", 0) < DEDUPE_S:
            return True
    except Exception:
        pass
    return False


def remember(state: str, session: str, now: float):
    try:
        CACHE_DIR.mkdir(parents=True, exist_ok=True)
        LAST_PATH.write_text(json.dumps({"s": state, "id": session, "t": now}))
    except Exception:
        pass


def watcher_running() -> bool:
    try:
        pid = int(WATCH_PID.read_text().strip())
        os.kill(pid, 0)
        return True
    except Exception:
        return False


def start_watcher():
    if watcher_running() or not WATCHER.exists():
        return
    subprocess.Popen(
        [sys.executable, str(WATCHER)],
        stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        start_new_session=True,   # outlives this hook and the Claude Code turn
    )


def main():
    try:
        ev = json.load(sys.stdin)
    except Exception:
        return
    state, role = classify(ev)
    if state is None:
        return
    board, token = load_config()
    if not board:
        return
    session = str(ev.get("session_id", ""))[:36]
    now = time.time()

    if role is not None:
        post(board, token, "/activity", {"src": "codex", "state": "start", "role": role})
        start_watcher()
    if is_duplicate(state, session, now):
        return
    remember(state, session, now)
    post(board, token, "/activity", {"src": "claude", "state": state, "session": session})


if __name__ == "__main__":
    try:
        main()
    except Exception:
        pass
    sys.exit(0)
