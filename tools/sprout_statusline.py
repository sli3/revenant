#!/usr/bin/env python3
"""Claude Code status line that also feeds the Sprout desk pet.

Claude Code runs this after each response and passes session data as JSON on
stdin, including rate_limits.five_hour / seven_day for Pro and Max plans.
This script:
  1. prints a short status line for the terminal, and
  2. if the percentages changed, or a minute has passed, sends them to the
     board in a detached background process, so Claude Code never waits on
     the network.

To keep an existing status line, wrap it:
    python3 sprout_statusline.py --wrap ~/.claude/statusline.sh
The wrapped command gets the same JSON on stdin and its output is printed
unchanged; this script only adds the background push to the board.

Config: ~/.config/sprout/config.json
    {"board": "http://BOARD-IP", "token": "<SPROUT_TOKEN from secrets.h>"}

Standard library only.
"""

import json
import os
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

CONFIG_PATH = Path("~/.config/sprout/config.json").expanduser()
STATE_PATH = Path("~/.cache/sprout/last_push.json").expanduser()
PUSH_EVERY_S = 60


def limits_payload(data: dict, now: float) -> dict:
    out = {}
    rl = data.get("rate_limits") or {}
    for src, dst in (("five_hour", "five_hour"), ("seven_day", "weekly")):
        w = rl.get(src) or {}
        pct = w.get("used_percentage")
        if pct is None:
            continue
        out[dst] = {"pct": round(pct), "resets_in": max(0, int((w.get("resets_at") or now) - now))}
    return out


def should_push(payload: dict, now: float) -> bool:
    if not payload:
        return False
    pcts = {k: v["pct"] for k, v in payload.items()}
    try:
        last = json.loads(STATE_PATH.read_text())
    except (FileNotFoundError, ValueError):
        last = {}
    if last.get("pcts") == pcts and now - last.get("at", 0) < PUSH_EVERY_S:
        return False
    STATE_PATH.parent.mkdir(parents=True, exist_ok=True)
    STATE_PATH.write_text(json.dumps({"pcts": pcts, "at": now}))
    return True


def push(payload_json: str) -> None:
    """Runs in the background child process."""
    try:
        cfg = json.loads(CONFIG_PATH.read_text())
        req = urllib.request.Request(
            cfg["board"].rstrip("/") + "/update",
            data=payload_json.encode(),
            method="POST",
            headers={"Content-Type": "application/json", "X-Sprout-Token": cfg["token"]},
        )
        with urllib.request.urlopen(req, timeout=5) as resp:
            resp.read()
    except Exception:
        pass  # the board may be off; never bother Claude Code about it


def status_text(data: dict) -> str:
    parts = [f"[{(data.get('model') or {}).get('display_name', 'Claude')}]"]
    ctx = (data.get("context_window") or {}).get("used_percentage")
    if ctx is not None:
        parts.append(f"ctx {round(ctx)}%")
    rl = data.get("rate_limits") or {}
    for key, label in (("five_hour", "5h"), ("seven_day", "7d")):
        pct = (rl.get(key) or {}).get("used_percentage")
        if pct is not None:
            parts.append(f"{label} {round(pct)}%")
    return " | ".join(parts)


def run_wrapped(cmd: str, raw: str) -> str:
    """Run the user's own status line command with the same input; return its output."""
    try:
        res = subprocess.run(cmd, shell=True, input=raw, capture_output=True, text=True, timeout=5)
        return res.stdout.rstrip("\n")
    except Exception:
        return ""


def main() -> None:
    if len(sys.argv) == 3 and sys.argv[1] == "--push":
        push(sys.argv[2])
        return
    wrap = sys.argv[2] if len(sys.argv) == 3 and sys.argv[1] == "--wrap" else None

    raw = sys.stdin.read()
    try:
        data = json.loads(raw)
    except ValueError:
        data = None

    if wrap:
        print(run_wrapped(os.path.expanduser(wrap), raw))
    else:
        print(status_text(data) if data is not None else "[Claude]")
    if data is None:
        return

    now = time.time()
    payload = limits_payload(data, now)
    if CONFIG_PATH.exists() and should_push(payload, now):
        subprocess.Popen(
            [sys.executable, os.path.abspath(__file__), "--push", json.dumps(payload)],
            stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            start_new_session=True,
        )


if __name__ == "__main__":
    main()
