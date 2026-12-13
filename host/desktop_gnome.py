"""Windows, mouse pointer and idle time on GNOME.

GNOME on Wayland only lets the shell itself bring up another program's window,
so that part is done by the small extension in gnome-extension/. Another desktop
needs the same three methods: idle_minutes(), pointer() and show(agent).
"""
import json
import time
import uuid

from gi.repository import Gio, GLib

SHELL = ("org.gnome.Shell", "/org/deepdeck/Windows", "org.deepdeck.Windows")
ACTIONS = "org.gtk.Actions"
TERMINAL = "org.gnome.Terminal"


class Desktop:
    def __init__(self):
        self.bus = Gio.bus_get_sync(Gio.BusType.SESSION)

    def _call(self, name, path, interface, method, args=None):
        return self.bus.call_sync(name, path, interface, method, args, None,
                                  Gio.DBusCallFlags.NONE, 2000, None).unpack()

    def idle_minutes(self):
        try:
            ms = self._call("org.gnome.Mutter.IdleMonitor", "/org/gnome/Mutter/IdleMonitor/Core",
                            "org.gnome.Mutter.IdleMonitor", "GetIdletime")[0]
        except GLib.Error:
            return 0
        return min(255, ms // 60000)

    def pointer(self):
        return self._call(*SHELL, "Pointer")

    def _windows(self):
        return json.loads(self._call(*SHELL, "List")[0])

    def show(self, agent):
        """Bring up the terminal tab an agent is in. @return an error, or None

        Nothing links a terminal's tty to its window, so the tab is given a
        title nobody else has for a moment, and that is looked for.
        """
        try:
            before = {w["id"]: w["title"] for w in self._windows()}
        except GLib.Error:
            return "the GNOME extension is not running"
        marker = f"deepdeck-{uuid.uuid4().hex[:8]}"
        restore = agent.name
        self._title(agent.tty, marker)
        try:
            window = self._wait_for(marker)
            if window:
                restore = before.get(window["id"], restore)
            else:
                window = self._search_tabs(marker)
            if not window:
                return "its window was not found"
            self._call(*SHELL, "Activate", GLib.Variant("(t)", (window["id"],)))
            for _ in range(20):
                if any(w["id"] == window["id"] and w["focused"] for w in self._windows()):
                    break
                time.sleep(0.03)
            else:
                return "its window did not come forward"
        finally:
            self._title(agent.tty, restore)
        return None

    @staticmethod
    def _title(tty, text):
        clean = "".join(c for c in text if c.isprintable())
        with open(tty, "w") as f:
            f.write(f"\033]0;{clean}\007")

    def _wait_for(self, marker, tries=6):
        for _ in range(tries):
            time.sleep(0.03)
            for window in self._windows():
                if window["title"] == marker:
                    return window
        return None

    def _search_tabs(self, marker):
        for window in self._windows():
            path = window["gtk_path"]
            if not path or not path.startswith("/org/gnome/Terminal/window/"):
                continue
            enabled, _, state = self._call(TERMINAL, path, ACTIONS, "Describe", GLib.Variant("(s)", ("active-tab",)))[0]
            if not enabled:
                continue  # only one tab
            original = state[0]
            for tab in range(20):
                self._tab(path, tab)
                found = self._wait_for(marker, 3)
                if found:
                    return found
                now = self._call(TERMINAL, path, ACTIONS, "Describe", GLib.Variant("(s)", ("active-tab",)))[0][2][0]
                if now != tab:
                    break  # past the last one
            self._tab(path, original)
        return None

    def _tab(self, path, number):
        self._call(TERMINAL, path, ACTIONS, "SetState",
                   GLib.Variant("(sva{sv})", ("active-tab", GLib.Variant("i", number), {})))
