#!/usr/bin/env python3
"""Tells the DeepDeck program what a coding agent is doing.

Claude Code and Codex run this on their hook events. It passes on the event's
name, a few labels, and when the agent asks for something, the start of what it
asks. Prompts, answers, results and file contents are never passed on. It never
fails and never holds the agent up: with no DeepDeck program running it does
nothing.
"""
import json
import os
import socket
import sys
import time

KEEP = ("hook_event_name", "session_id", "agent_id", "tool_name", "notification_type", "session_title")
ASKING_TOOLS = ("AskUserQuestion", "ExitPlanMode")
TEXT_LENGTH = 120


def on_terminal(pid):
    for number in (0, 1, 2):
        try:
            if os.readlink(f"/proc/{pid}/fd/{number}").startswith("/dev/pts/"):
                return True
        except OSError:
            pass
    return False


def agent_pid():
    """The agent is the nearest parent process that goes by its name and has a
    terminal. Codex also has one without, which runs the hooks."""
    pid = os.getppid()
    while pid > 1:
        try:
            with open(f"/proc/{pid}/stat") as f:
                stat = f.read()
        except OSError:
            return None
        if stat[stat.index("(") + 1:stat.rindex(")")] in ("claude", "codex") and on_terminal(pid):
            return pid
        pid = int(stat[stat.rindex(")") + 2:].split()[1])
    return None


def question(event):
    """What the agent wants, as a title and one line of text"""
    tool, given = event.get("tool_name", ""), event.get("tool_input")
    given = given if isinstance(given, dict) else {}
    command = given.get("command")
    if isinstance(command, list):
        command = " ".join(map(str, command))
    path = given.get("file_path") or given.get("notebook_path")
    if tool == "AskUserQuestion":
        asked = given.get("questions") or [{}]
        title, text = "Asks you", asked[0].get("question", "")
    elif tool == "ExitPlanMode":
        title, text = "Has a plan", "Read it in its window"
    elif tool == "apply_patch":
        title, text = "Wants to", "change files"
    elif command:
        title, text = "Wants to run", command
    elif path:
        title, text = "Wants to " + ("read" if tool == "Read" else "change"), os.path.basename(path)
    elif given.get("url"):
        title, text = "Wants to open", given["url"]
    else:
        title, text = "Wants to use", tool
    text = " ".join(str(text).split()).encode("ascii", "replace").decode()
    return title, text[:TEXT_LENGTH]


def main():
    when = time.time_ns()
    data = json.load(sys.stdin)
    message = {key: data[key] for key in KEEP if data.get(key)}
    message.update(cmd="hook", time=when, pid=agent_pid(), cwd=data.get("cwd"))
    if message.get("hook_event_name") == "PermissionRequest" or message.get("tool_name") in ASKING_TOOLS:
        message["question"] = question(data)
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
        s.settimeout(1)
        s.connect(os.path.join(os.environ["XDG_RUNTIME_DIR"], "deepdeck.sock"))
        s.sendall(json.dumps(message).encode() + b"\n")


try:
    main()
except Exception:
    pass
