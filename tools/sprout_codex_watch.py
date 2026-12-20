#!/usr/bin/env python3
"""Codex watcher for the desk pet.

Started by sprout_hook.py when Claude runs `codex exec ...`. Claude Code has no
hook for "a background command finished", so this watches the process list
instead: every few seconds it counts running `codex exec` processes. When the
last one exits it:

  1. tells the board "Codex done" (POST /activity), and
  2. reads your latest Codex limits from Codex's own session files on this machine
     (~/.codex/sessions/**/rollout-*.jsonl, which Codex writes after each turn) and
     pushes them to the board (POST /update with a "codex" key).

It only reads the process list and Codex's local files. It never talks to OpenAI,
never uses your login, and never touches Codex itself. Only one copy runs at a time,
and it gives up after 4 hours.

Manual use:
    python3 sprout_codex_watch.py --limits     # just push the latest Codex limits
    python3 sprout_codex_watch.py --show       # print what it would push, send nothing
"""
import json
import os
import sys
import time
import urllib.request
from datetime import datetime
from pathlib import Path

CONFIG_PATH = Path("~/.config/sprout/config.json").expanduser()
CACHE_DIR = Path("~/.cache/sprout").expanduser()
PID_PATH = CACHE_DIR / "codex_watch.pid"
CODEX_HOME = Path(os.environ.get("CODEX_HOME", "~/.codex")).expanduser()
POLL_S = 3
NOT_SEEN_GIVE_UP_S = 60      # codex exited before we ever saw it (a very quick run)
MAX_S = 4 * 3600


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
        urllib.request.urlopen(req, timeout=3).read()
    except Exception:
        pass


def is_codex_exec(args) -> bool:
    if any("sprout_" in a for a in args):
        return False
    for i, a in enumerate(args):
        if os.path.basename(a).startswith("codex") and "exec" in args[i + 1:i + 3]:
            return True
    return False


def count_codex() -> int:
    n = 0
    proc = Path("/proc")
    if proc.is_dir():
        for p in proc.iterdir():
            if not p.name.isdigit():
                continue
            try:
                args = (p / "cmdline").read_bytes().split(b"\0")
                args = [a.decode(errors="replace") for a in args if a]
            except Exception:
                continue
            if is_codex_exec(args):
                n += 1
        return n
    # No /proc (macOS): fall back to ps
    import subprocess
    out = subprocess.run(["ps", "-axo", "args="], capture_output=True, text=True).stdout
    return sum(1 for line in out.splitlines() if is_codex_exec(line.split()))


# ----------------------------------------------------------------- Codex limits
def _parse_ts(s):
    try:
        return datetime.fromisoformat(str(s).replace("Z", "+00:00")).timestamp()
    except Exception:
        return None


def _window(w: dict, event_ts, now):
    if not isinstance(w, dict) or w.get("used_percent") is None:
        return None
    if w.get("resets_at") is not None:
        resets_in = float(w["resets_at"]) - now
    elif w.get("resets_in_seconds") is not None:
        resets_in = float(w["resets_in_seconds"]) - ((now - event_ts) if event_ts else 0)
    else:
        resets_in = 0
    return {"pct": int(round(float(w["used_percent"]))), "resets_in": int(max(0, resets_in))}


def latest_limits(now=None):
    """Most recent rate_limits snapshot from Codex's session files, as the board wants it."""
    now = now or time.time()
    root = CODEX_HOME / "sessions"
    if not root.is_dir():
        return None
    files = sorted(root.rglob("rollout-*.jsonl"), key=lambda p: p.stat().st_mtime, reverse=True)[:5]
    for f in files:
        try:
            with f.open("rb") as fh:
                fh.seek(0, 2)
                size = fh.tell()
                fh.seek(max(0, size - 512 * 1024))
                lines = fh.read().decode(errors="replace").splitlines()
        except Exception:
            continue
        for line in reversed(lines):
            if "rate_limits" not in line:
                continue
            try:
                obj = json.loads(line)
            except Exception:
                continue
            payload = obj.get("payload") if isinstance(obj.get("payload"), dict) else obj
            rl = payload.get("rate_limits") or (payload.get("info") or {}).get("rate_limits")
            if not isinstance(rl, dict):
                continue
            ts = _parse_ts(obj.get("timestamp"))
            out = {}
            for key in ("primary", "secondary"):
                w = rl.get(key)
                win = _window(w, ts, now)
                if not win:
                    continue
                mins = (w or {}).get("window_minutes")
                if mins is None:
                    slot = "five_hour" if key == "primary" else "weekly"
                else:
                    slot = "five_hour" if float(mins) <= 600 else "weekly"
                out[slot] = win
            if out:
                return out
    return None


def push_limits(board, token):
    lim = latest_limits()
    if lim:
        post(board, token, "/update", {"codex": lim})
    return lim


# ----------------------------------------------------------------- main loop
def already_running() -> bool:
    try:
        pid = int(PID_PATH.read_text().strip())
        if pid != os.getpid():
            os.kill(pid, 0)
            return True
    except Exception:
        pass
    return False


def watch(board, token):
    start = time.time()
    seen = False
    while True:
        time.sleep(POLL_S)
        n = count_codex()
        if seen and n == 0:          # double-check, in case the next codex exec starts straight away
            time.sleep(POLL_S)
            n = count_codex()
        if n:
            seen = True
        elapsed = time.time() - start
        if (seen and n == 0) or (not seen and elapsed > NOT_SEEN_GIVE_UP_S) or elapsed > MAX_S:
            break
    post(board, token, "/activity", {"src": "codex", "state": "done"})
    time.sleep(1)   # give Codex a moment to flush its session file
    push_limits(board, token)


def main():
    if "--show" in sys.argv:
        print(json.dumps(latest_limits(), indent=2))
        return
    board, token = load_config()
    if not board:
        print("No ~/.config/sprout/config.json", file=sys.stderr)
        return
    if "--limits" in sys.argv:
        print(json.dumps(push_limits(board, token), indent=2))
        return
    if already_running():
        return
    CACHE_DIR.mkdir(parents=True, exist_ok=True)
    PID_PATH.write_text(str(os.getpid()))
    try:
        watch(board, token)
    finally:
        try:
            if PID_PATH.read_text().strip() == str(os.getpid()):
                PID_PATH.unlink()
        except Exception:
            pass


if __name__ == "__main__":
    main()
