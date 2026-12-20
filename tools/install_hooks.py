#!/usr/bin/env python3
"""Adds the desk pet hooks to your user-level Claude Code settings (~/.claude/settings.json).

- Only adds; never removes or changes anything already there (your statusLine,
  permissions, other hooks and any other hooks are untouched).
- Safe to run twice: it skips events that already have the desk pet hook.
- Saves a backup first: settings.json.bak-sprout
- Every desk pet hook is "async": true, so Claude Code never waits on it.

    python3 install_hooks.py            # show what would change
    python3 install_hooks.py --apply    # write it
    python3 install_hooks.py --remove   # take the desk pet hooks out again
"""
import json
import shutil
import sys
from pathlib import Path

SETTINGS = Path("~/.claude/settings.json").expanduser()
HOOK = Path(__file__).resolve().with_name("sprout_hook.py")
COMMAND = f"python3 {HOOK}"
MARK = "sprout_hook.py"

# event -> matcher ("*" = every tool; None = event has no matcher)
EVENTS = {
    "UserPromptSubmit": None,
    "PreToolUse": "*",
    "PostToolUse": "*",
    "PostToolUseFailure": "*",
    "PermissionRequest": "*",
    # only the notifications that mean Claude is waiting on you (not the idle reminder)
    "Notification": "permission_prompt|elicitation_dialog|agent_needs_input",
    "Stop": None,
    "StopFailure": None,
    "SessionEnd": None,
}


def entry(matcher) -> dict:
    e = {"hooks": [{"type": "command", "command": COMMAND, "async": True, "timeout": 5}]}
    if matcher is not None:
        e = {"matcher": matcher, **e}
    return e


def has_ours(entries) -> bool:
    return any(MARK in h.get("command", "") for e in entries for h in e.get("hooks", []))


def main():
    apply = "--apply" in sys.argv
    remove = "--remove" in sys.argv
    data = json.loads(SETTINGS.read_text()) if SETTINGS.exists() else {}
    hooks = data.setdefault("hooks", {})
    changes = []
    for ev, matcher in EVENTS.items():
        entries = hooks.setdefault(ev, [])
        if remove:
            kept = [e for e in entries if not any(MARK in h.get("command", "") for h in e.get("hooks", []))]
            if len(kept) != len(entries):
                changes.append(f"remove {ev}")
            hooks[ev] = kept
            if not kept:
                del hooks[ev]
        elif not has_ours(entries):
            entries.append(entry(matcher))
            changes.append(f"add {ev}")
    if not hooks:
        del data["hooks"]

    if not changes:
        print("Nothing to change.")
        return
    print("\n".join(changes))
    if not (apply or remove):
        print(f"\nDry run. Hook command: {COMMAND}\nRun again with --apply to write {SETTINGS}")
        return
    if SETTINGS.exists():
        shutil.copy2(SETTINGS, SETTINGS.with_name("settings.json.bak-sprout"))
    SETTINGS.parent.mkdir(parents=True, exist_ok=True)
    SETTINGS.write_text(json.dumps(data, indent=2) + "\n")
    print(f"\nWrote {SETTINGS} (backup: settings.json.bak-sprout). Restart Claude Code sessions to pick it up.")


if __name__ == "__main__":
    main()
