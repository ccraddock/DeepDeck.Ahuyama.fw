#!/usr/bin/python3
"""Install the DeepDeck program for this user, or remove it with --remove.

  ~/.local/share/deepdeck        the program, and ~/.local/bin/deepdeck
  systemd user service           starts it when you log in
  GNOME extension                brings windows up. Needs one log out and in
  ~/.claude/settings.json and    hooks that report status. Backed up first. In Codex,
  ~/.codex/hooks.json            type /hooks once to trust them
  ~/.config/deepdeck/prompts.txt prompts to type with one key, kept by --remove
"""
import ast
import json
import shutil
import subprocess
import sys
import time
from pathlib import Path

HERE, HOME = Path(__file__).resolve().parent, Path.home()
PROGRAM = HOME / ".local/share/deepdeck"
COMMAND = HOME / ".local/bin/deepdeck"
SERVICE = HOME / ".config/systemd/user/deepdeck.service"
UUID = "deepdeck@deepdeck.local"
EXTENSION = HOME / ".local/share/gnome-shell/extensions" / UUID
COMMON = ("SessionStart", "UserPromptSubmit", "PreToolUse", "PostToolUse", "PermissionRequest", "Stop", "Interrupt")
HOOK_FILES = {HOME / ".claude/settings.json": COMMON + ("PostToolUseFailure", "Notification", "StopFailure"),
              HOME / ".codex/hooks.json": COMMON}
PROMPTS = HOME / ".config/deepdeck/prompts.txt"
DEFAULT_PROMPTS = """\
# Up to three prompts for the DeepDeck, one on each line, 80 plain characters at most
Please continue
Run the tests and fix whatever fails
Summarize what you changed and what is left to do
"""
HOOK = f"/usr/bin/python3 -I -S {PROGRAM}/hook.py"


def run(*args):
    return subprocess.run(args, check=True, capture_output=True, text=True).stdout.strip()


def set_hooks(path, events, wanted):
    if not path.parent.exists():
        return  # that agent is not installed
    settings = json.loads(path.read_text()) if path.exists() else {}
    before = json.dumps(settings)
    hooks = settings.setdefault("hooks", {})
    for event in events:
        # Leave anybody else's hooks alone
        others = [g for g in hooks.get(event, []) if all(h.get("command") != HOOK for h in g.get("hooks", []))]
        if wanted:
            others.append({"hooks": [{"type": "command", "command": HOOK, "async": True, "timeout": 3}]})
        hooks[event] = others
        if not others:
            del hooks[event]
    if not hooks:
        del settings["hooks"]
    if json.dumps(settings) == before:
        return
    if path.exists():
        backup = path.with_name(f"{path.name}.before-deepdeck-{time.strftime('%Y%m%d-%H%M%S')}")
        shutil.copy2(path, backup)
        print("backed up", backup)
    path.write_text(json.dumps(settings, indent=2) + "\n")


def set_extension(wanted):
    key = ("org.gnome.shell", "enabled-extensions")
    names = [n for n in ast.literal_eval(run("gsettings", "get", *key).removeprefix("@as ")) if n != UUID]
    if wanted:
        names.append(UUID)
    run("gsettings", "set", *key, str(names))


def main():
    remove = "--remove" in sys.argv
    if remove:
        for path, events in HOOK_FILES.items():
            set_hooks(path, events, False)
        set_extension(False)
        subprocess.run(["systemctl", "--user", "disable", "--now", "deepdeck"], check=False)
        for path in (SERVICE, COMMAND):
            path.unlink(missing_ok=True)
        for path in (PROGRAM, EXTENSION):
            shutil.rmtree(path, ignore_errors=True)
        return
    PROGRAM.mkdir(parents=True, exist_ok=True)
    for name in ("deepdeckd.py", "agents.py", "keys.py", "inputs.py", "link_bluez.py", "desktop_gnome.py", "hook.py", "deepdeck",
                 "deepdeck-remote"):
        shutil.copy2(HERE / name, PROGRAM / name)
    shutil.copytree(HERE / "gnome-extension" / UUID, EXTENSION, dirs_exist_ok=True)
    for path in (SERVICE, COMMAND):
        path.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(HERE / "deepdeck.service", SERVICE)
    if not PROMPTS.exists():
        PROMPTS.parent.mkdir(parents=True, exist_ok=True)
        PROMPTS.write_text(DEFAULT_PROMPTS)
    COMMAND.unlink(missing_ok=True)
    COMMAND.symlink_to(PROGRAM / "deepdeck")
    run("systemctl", "--user", "daemon-reload")
    run("systemctl", "--user", "enable", "deepdeck")
    run("systemctl", "--user", "restart", "deepdeck")
    # Last, so the hooks never point at something that is not there yet
    set_extension(True)
    for path, events in HOOK_FILES.items():
        set_hooks(path, events, True)


main()
