#!/usr/bin/env python3
"""The DeepDeck program for the computer: agents to the keys, input from agents.

Listens on $XDG_RUNTIME_DIR/deepdeck.sock, which only this user can open. Each
request is one line of JSON, see hook.py and the deepdeck command.
"""
import json
import os
import queue
import socket
import socketserver
import sys
import threading
import time

import agents as ag
import keys
from desktop_gnome import Desktop
from link_bluez import Link

# Messages, see main/agent_mode.c
AGENT, DETAIL, CLEAR, HEARTBEAT, PROMPT, GO, NOTE, MOUSE, KEYS = 0x01, 0x02, 0x03, 0x04, 0x06, 0x07, 0x08, 0x12, 0x13
SELECT, CONTROL, ACTION, ACK = 0x81, 0x82, 0x83, 0x84
APPROVE, ENTER, REJECT, STOP, DICTATE, TYPE_PROMPT = range(1, 7)

PROMPTS_FILE = os.path.expanduser("~/.config/deepdeck/prompts.txt")
PROMPT_NUMBER, PROMPT_LENGTH = 3, 80

CHUNK = 40  # keys or mouse steps in one message, about a second's worth
BUTTONS = {"left": 1, "right": 2, "middle": 4}


def log(*args):
    print(*args, flush=True)


class DeepDeck:
    def __init__(self):
        self.agents = ag.Agents()
        self.lock = threading.RLock()
        self.jobs = queue.Queue()
        self.desktop = Desktop()
        self.linked = False
        self.control_until = 0
        self.input_lock = threading.Lock()
        self.ack = queue.Queue()
        self.sequence = 0
        self.prompts_time = None
        self.link = Link(self.on_message, self.on_link)

    def run(self):
        self.agents.refresh()
        self.link.start()
        threading.Thread(target=self.work, daemon=True).start()
        while True:
            self.jobs.put(self.tick)
            time.sleep(5)

    def work(self):
        while True:
            job = self.jobs.get()
            try:
                job()
            except Exception as error:
                log("error:", repr(error))

    # --- DeepDeck side ---

    def on_link(self, up):
        log("DeepDeck", "connected" if up else "gone")
        self.linked = up
        if up:
            self.jobs.put(self.send_all)
        else:
            self.control_until = 0

    def on_message(self, data):
        if data[0] == SELECT and len(data) == 2:
            self.jobs.put(lambda: self.select(data[1]))
        elif data[0] == ACTION and len(data) == 5:
            self.jobs.put(lambda: self.action(*data[1:]))
        elif data[0] == CONTROL and len(data) == 4:
            left = data[2] | data[3] << 8
            self.control_until = time.monotonic() + left if data[1] else 0
            log("agent control", f"on for {left} s" if data[1] else "off")
        elif data[0] == ACK and len(data) == 3:
            self.ack.put((data[1], data[2]))

    def heartbeat(self):
        self.link.send(bytes([HEARTBEAT, self.desktop.idle_minutes()]))

    def send_all(self):
        self.heartbeat()
        self.link.send(bytes([CLEAR]))
        with self.lock:
            slots = [a.slot for a in self.agents.by_pid.values()]
        for slot in slots:
            self.send_slot(slot)
        self.prompts_time = None
        self.send_prompts()

    def send_prompts(self):
        """The first lines of the prompts file, again whenever it changes"""
        try:
            changed = os.stat(PROMPTS_FILE).st_mtime
            if changed == self.prompts_time:
                return
            with open(PROMPTS_FILE) as f:
                lines = [line.strip() for line in f if line.strip() and not line.startswith("#")]
        except OSError:
            changed, lines = None, []
        self.prompts_time = changed
        for i in range(PROMPT_NUMBER):
            text = lines[i] if i < len(lines) else ""
            if len(text) > PROMPT_LENGTH or not text.isascii():
                log(f"prompt {i + 1} left out: at most {PROMPT_LENGTH} plain characters")
                text = ""
            self.link.send(bytes([PROMPT, i]) + text.encode())

    def send_slot(self, slot):
        with self.lock:
            agent = self.agents.in_slot(slot)
            state, name = (agent.state, agent.name) if agent else (ag.NONE, "")
            question = agent and agent.question()
        if self.linked:
            if state == ag.NEEDS:
                # First, so the old question is never shown as the new one
                head = [question.id, question.kind] if question else [0, ag.ASK_NOTHING]
                text = f"{question.title}\0{question.text}" if question else "\0"
                self.link.send(bytes([DETAIL, slot, *head]) + text.encode("ascii", "replace"))
            self.link.send(bytes([AGENT, slot, state]) + name.encode())

    def tick(self):
        with self.lock:
            changed = self.agents.refresh()
        for slot in changed:
            self.send_slot(slot)
        if self.linked:
            self.heartbeat()
            self.send_prompts()

    def select(self, slot):
        with self.lock:
            agent = self.agents.in_slot(slot)
        if not agent:
            return
        error = self.desktop.show(agent)
        log(f"key {slot}: {agent.name}:", error or "shown")
        with self.lock:
            if not error and agent.state == ag.DONE:
                agent.state = ag.IDLE  # seen now
        self.send_slot(slot)

    def refusal(self, slot, action, question_id):
        """Why a key press should not reach the agent, or None. The DeepDeck's
        screen can be a moment behind, so this is checked here too."""
        agent = self.agents.in_slot(slot)
        if not agent:
            return "That agent has gone"
        question = agent.question()
        if action in (APPROVE, REJECT):
            if not question or question.kind != ag.ASK_PERMISSION or question.id != question_id:
                return "The question has changed, look again"
        elif action == ENTER:
            if question and (question.kind == ag.ASK_PERMISSION or question.id != question_id):
                return "It has asked something new, look again"
        elif action == STOP:
            if agent.state != ag.BUSY:
                return "It is not busy any more"
        elif agent.state == ag.NEEDS:
            return "It needs an answer first"
        return None

    def action(self, sequence, slot, action, question_id):
        """A key for one agent. The DeepDeck types it once the window is ready."""
        with self.lock:
            problem = self.refusal(slot, action, question_id)
            agent = self.agents.in_slot(slot)
        if not problem:
            error = self.desktop.show(agent)
            problem = error and error[0].upper() + error[1:]
        with self.lock:
            problem = problem or self.refusal(slot, action, question_id)
            if not problem:
                self.link.send(bytes([GO, sequence]))
                # No hook tells when a question is answered, but this did
                if action == APPROVE:
                    agent.settle(ag.BUSY)
                elif action == REJECT or agent.state == ag.DONE:
                    agent.settle(ag.IDLE)
        if problem:
            self.link.send(bytes([NOTE]) + problem.encode("ascii", "replace")[:39])
        log(f"key {slot}: action {action}:", problem or "sent")
        self.send_slot(slot)

    # --- Requests from this computer ---

    def request(self, message):
        command = message.get("cmd")
        if command == "hook":
            with self.lock:
                agent = self.agents.event(message)
            if agent:
                log(f"key {agent.slot}: {agent.name}: {ag.STATE_NAMES[agent.state]} ({message['hook_event_name']})")
                self.jobs.put(lambda: self.send_slot(agent.slot))
            return {}
        if command == "status":
            with self.lock:
                return {"connected": self.linked,
                        "agent_control_seconds": max(0, round(self.control_until - time.monotonic())),
                        "agents": [{"key": a.slot + 1, "name": a.name, "state": ag.STATE_NAMES[a.state]}
                                   for a in sorted(self.agents.by_pid.values(), key=lambda a: a.slot)]}
        if command == "show":
            self.jobs.put(lambda: self.select(int(message["key"]) - 1))
            return {}
        with self.input_lock:
            self.input(command, message)
        return {}

    def input(self, command, message):
        if command == "type":
            self.send_input(KEYS, b"", keys.text_to_keys(message["text"]))
        elif command == "key":
            self.send_input(KEYS, b"", [keys.combo_to_key(c) for c in message["keys"]])
        elif command == "move":
            self.move(message["x"], message["y"], message.get("relative", False), 0)
        elif command == "click":
            if "x" in message:
                self.move(message["x"], message["y"], False, 0)
            button = BUTTONS[message.get("button", "left")]
            for _ in range(message.get("count", 1)):
                self.send_input(MOUSE, bytes([button]), [(0, 0, 0)])
                self.send_input(MOUSE, b"\0", [(0, 0, 0)])
        elif command == "drag":
            button = BUTTONS[message.get("button", "left")]
            self.send_input(MOUSE, bytes([button]), [(0, 0, 0)])
            try:
                self.move(message["x"], message["y"], False, button)
            finally:
                self.send_input(MOUSE, b"\0", [(0, 0, 0)])
        elif command == "scroll":
            step = 1 if message["amount"] > 0 else -1
            self.send_input(MOUSE, b"\0", [(0, 0, step)] * abs(message["amount"]))
        else:
            raise ValueError(f"unknown command {command!r}")

    def send_input(self, kind, prefix, steps):
        for i in range(0, len(steps), CHUNK):
            self.check_allowed()
            self.sequence = (self.sequence + 1) % 256
            while not self.ack.empty():
                self.ack.get()
            body = b"".join(bytes(v & 0xFF for v in step) for step in steps[i:i + CHUNK])
            if not self.link.send(bytes([kind, self.sequence]) + prefix + body):
                raise RuntimeError("the DeepDeck is not connected")
            try:
                while True:
                    sequence, done = self.ack.get(timeout=5)
                    if sequence == self.sequence:
                        break
            except queue.Empty:
                raise RuntimeError("the DeepDeck did not answer") from None
            if not done:
                raise RuntimeError("stopped at the DeepDeck, only part of it may have been entered")

    def check_allowed(self):
        if not self.linked:
            raise RuntimeError("the DeepDeck is not connected")
        # The DeepDeck enforces this itself. Checked here for a clear message.
        if time.monotonic() > self.control_until:
            raise RuntimeError("agent control is off. The user has to switch it on in the DeepDeck's menu")
        with self.lock:
            waiting = [a.name for a in self.agents.by_pid.values() if a.state == ag.NEEDS]
        if waiting:
            raise RuntimeError(f"refused while an agent is waiting for the user's answer ({', '.join(waiting)})")

    def move(self, x, y, relative, button):
        if relative:
            while x or y:
                dx, dy = max(-100, min(100, x)), max(-100, min(100, y))
                self.send_input(MOUSE, bytes([button]), [(dx, dy, 0)])
                x, y = x - dx, y - dy
            return
        # The desktop speeds the pointer up, so look where it went and correct
        for _ in range(60):
            now_x, now_y = self.desktop.pointer()
            dx, dy = x - now_x, y - now_y
            if abs(dx) <= 1 and abs(dy) <= 1:
                return
            step = [int(max(-60, min(60, d / 2))) or (d > 0) - (d < 0) for d in (dx, dy)]
            self.send_input(MOUSE, bytes([button]), [(*step, 0)])
            time.sleep(0.03)
        raise RuntimeError("the pointer did not get there, is it on the screen?")


class Handler(socketserver.StreamRequestHandler):
    def handle(self):
        try:
            reply = self.server.deck.request(json.loads(self.rfile.readline(100_000)))
        except Exception as error:
            reply = {"error": str(error) or repr(error)}
        try:
            self.wfile.write(json.dumps(reply).encode() + b"\n")
        except OSError:
            pass  # hooks do not wait for it


class Server(socketserver.ThreadingMixIn, socketserver.UnixStreamServer):
    daemon_threads = True


def main():
    path = os.path.join(os.environ["XDG_RUNTIME_DIR"], "deepdeck.sock")
    with socket.socket(socket.AF_UNIX) as probe:
        if probe.connect_ex(path) == 0:
            sys.exit("already running")
    if os.path.exists(path):
        os.unlink(path)
    os.umask(0o177)
    server = Server(path, Handler)
    server.deck = DeepDeck()
    threading.Thread(target=server.serve_forever, daemon=True).start()
    server.deck.run()


if __name__ == "__main__":
    main()
