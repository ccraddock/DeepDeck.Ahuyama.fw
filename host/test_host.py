"""Run with: python3 -m unittest test_host"""
import io
import queue
import sys
import threading
import types
import unittest

import agents as ag
import deepdeckd
import keys

sys.stdin = io.StringIO()  # importing it runs it, with nothing to do
import hook  # noqa: E402


class States(unittest.TestCase):
    def after(self, *events):
        """Events are "name key=value ...", half a second apart unless they say t="""
        agent = ag.Agent(1, 0, "x", "/dev/pts/0")
        time = 0
        for event in events:
            name, _, rest = event.partition(" ")
            fields = dict(p.split("=") for p in rest.split())
            time = int(float(fields.pop("t")) * 1e9) if "t" in fields else time + int(5e8)
            ag.apply_event(agent, {"hook_event_name": name, "time": time, **fields})
        return agent

    def check(self, state, *events):
        self.assertEqual(ag.STATE_NAMES[self.after(*events).state], ag.STATE_NAMES[state])

    ASK = ("UserPromptSubmit", "PreToolUse tool_name=Bash", "PermissionRequest tool_name=Bash")

    def test_turn(self):
        self.check(ag.BUSY, "UserPromptSubmit")
        self.check(ag.DONE, "UserPromptSubmit", "PreToolUse", "PostToolUse", "Stop")
        self.check(ag.IDLE, "UserPromptSubmit", "Interrupt")
        self.check(ag.NEEDS, "UserPromptSubmit", "StopFailure")
        self.check(ag.DONE, "Stop", "Notification notification_type=idle_prompt")
        self.check(ag.DONE, "Stop", "PreToolUse agent_id=a", "SubagentStop agent_id=a")

    def test_permission(self):
        self.check(ag.NEEDS, *self.ASK)
        self.assertEqual(self.after(*self.ASK).question().kind, ag.ASK_PERMISSION)
        self.check(ag.BUSY, *self.ASK, "PostToolUse tool_name=Bash")
        self.check(ag.IDLE, *self.ASK, "Interrupt")
        # The notification that follows does not replace the question
        after = self.after(*self.ASK, "Notification notification_type=permission_prompt")
        self.assertEqual((len(after.questions), after.question().kind), (1, ag.ASK_PERMISSION))

    def test_others_carrying_on_do_not_answer(self):
        self.check(ag.NEEDS, *self.ASK, "PostToolUse tool_name=Read")
        self.check(ag.NEEDS, *self.ASK, "PreToolUse tool_name=Read")
        self.check(ag.NEEDS, *self.ASK, "PostToolUse tool_name=Bash agent_id=a")
        self.check(ag.NEEDS, *self.ASK, "PreToolUse tool_name=Bash agent_id=a t=60")
        self.check(ag.BUSY, *self.ASK, "PreToolUse tool_name=Read t=60")

    def test_two_questions_cannot_be_approved(self):
        agent = self.after(*self.ASK, "PermissionRequest tool_name=Edit")
        self.assertEqual(agent.question().kind, ag.ASK_OTHER)
        agent = self.after(*self.ASK, "PermissionRequest tool_name=Edit", "PostToolUse tool_name=Bash")
        self.assertEqual((agent.state, agent.question().kind), (ag.NEEDS, ag.ASK_PERMISSION))

    def test_questions_and_plans_cannot_be_approved(self):
        for tool in ag.ASKING_TOOLS:
            agent = self.after(f"PreToolUse tool_name={tool}", f"PermissionRequest tool_name={tool}")
            self.assertEqual((len(agent.questions), agent.question().kind), (1, ag.ASK_OTHER))
            self.check(ag.BUSY, f"PreToolUse tool_name={tool}", f"PostToolUse tool_name={tool}")

    def test_late_event_is_ignored(self):
        agents = ag.Agents()
        agents.by_pid[1] = ag.Agent(1, 0, "x", "/dev/pts/0")
        agents.event({"pid": 1, "time": 20, "hook_event_name": "Stop"})
        agents.event({"pid": 1, "time": 10, "hook_event_name": "PostToolUse"})
        self.assertEqual(agents.by_pid[1].state, ag.DONE)

    def test_layer_key_is_not_used(self):
        agents = ag.Agents()
        agents.look_up = lambda pid: ("/dev/pts/0", "/x", "claude")
        added = [agents.add(pid) for pid in range(1, 18)]
        self.assertEqual([a.slot for a in added if a], [0, 1, 2, *range(4, 16)])

    def test_codex_goes_by_folder(self):
        agents = ag.Agents()
        agents.by_pid = {n: ag.Agent(n, n, "x", "/dev/pts/0", "codex", f"/{n}") for n in (1, 2)}
        agents.event({"pid": 1, "cwd": "/2", "time": 1, "hook_event_name": "UserPromptSubmit"})
        self.assertEqual([agents.by_pid[n].state for n in (1, 2)], [ag.IDLE, ag.BUSY])


class Actions(unittest.TestCase):
    def setUp(self):
        self.deck = deck = deepdeckd.DeepDeck.__new__(deepdeckd.DeepDeck)
        deck.agents, deck.lock, deck.linked = ag.Agents(), threading.RLock(), True
        self.sent, self.shown = [], []
        deck.link = types.SimpleNamespace(send=self.sent.append)
        deck.desktop = types.SimpleNamespace(show=lambda agent: self.shown.append(agent))
        self.agent = deck.agents.by_pid[1] = ag.Agent(1, 3, "x", "/dev/pts/0")
        deepdeckd.log = lambda *args: None

    def ask(self, tool="Bash", number=1):
        for i in range(number):
            ag.apply_event(self.agent, {"hook_event_name": "PermissionRequest", "tool_name": tool, "question": ("a", "b")})
        return self.agent.question().id

    def press(self, action, question):
        self.sent.clear()
        self.deck.action(9, 3, action, question)
        return bytes([deepdeckd.GO, 9]) in self.sent

    def test_approve(self):
        question = self.ask()
        self.assertFalse(self.press(deepdeckd.APPROVE, question + 1))
        self.assertFalse(self.press(deepdeckd.ENTER, question))
        self.assertFalse(self.press(deepdeckd.TYPE_PROMPT, question))
        self.assertEqual(self.shown, [])
        self.assertTrue(self.press(deepdeckd.APPROVE, question))
        self.assertEqual(self.agent.state, ag.BUSY)
        self.assertFalse(self.press(deepdeckd.APPROVE, question))

    def test_not_approved_if_it_cannot_be_sure(self):
        self.assertFalse(self.press(deepdeckd.APPROVE, self.ask("ExitPlanMode")))
        self.agent.settle(ag.BUSY)
        self.assertFalse(self.press(deepdeckd.APPROVE, self.ask(number=2)))
        self.agent.settle(ag.BUSY)
        question = self.ask()
        self.deck.desktop.show = lambda agent: "its window was not found"
        self.assertFalse(self.press(deepdeckd.APPROVE, question))
        self.assertEqual(self.agent.state, ag.NEEDS)
        # Another question while the window was coming up
        self.deck.desktop.show = lambda agent: self.ask("Edit") and None
        self.assertFalse(self.press(deepdeckd.APPROVE, question))

    def test_stop_and_enter(self):
        self.assertFalse(self.press(deepdeckd.STOP, 0))
        self.agent.state = ag.BUSY
        self.assertTrue(self.press(deepdeckd.STOP, 0))
        self.assertTrue(self.press(deepdeckd.ENTER, 0))
        self.assertTrue(self.press(deepdeckd.TYPE_PROMPT, 0))


class Hook(unittest.TestCase):
    def test_question(self):
        ask = hook.question
        self.assertEqual(ask({"tool_name": "Bash", "tool_input": {"command": "ls\n -l"}}), ("Wants to run", "ls -l"))
        self.assertEqual(ask({"tool_name": "shell", "tool_input": {"command": ["ls", "-l"]}})[1], "ls -l")
        self.assertEqual(ask({"tool_name": "Edit", "tool_input": {"file_path": "/a/b.c"}}), ("Wants to change", "b.c"))
        self.assertEqual(ask({"tool_name": "AskUserQuestion", "tool_input": {"questions": [{"question": "Why?"}]}})[1], "Why?")
        self.assertEqual(ask({"tool_name": "mcp__x"}), ("Wants to use", "mcp__x"))
        self.assertEqual(len(ask({"tool_name": "Bash", "tool_input": {"command": "x" * 500}})[1]), hook.TEXT_LENGTH)


class Input(unittest.TestCase):
    """What goes to the DeepDeck for each command, with one that answers at once"""

    def setUp(self):
        self.deck = deck = deepdeckd.DeepDeck.__new__(deepdeckd.DeepDeck)
        self.sent, self.position, self.allowed = [], [0, 0], 1
        deck.sequence, deck.ack = 254, queue.Queue()
        deck.check_allowed = lambda: None
        deck.desktop = types.SimpleNamespace(pointer=lambda: tuple(self.position))
        deck.link = types.SimpleNamespace(send=self.send)

    def send(self, data):
        self.sent.append(data)
        if data[0] == 0x12:
            for i in range(3, len(data), 3):
                for axis in (0, 1):
                    self.position[axis] += (data[i + axis] + 128) % 256 - 128
        self.deck.ack.put((data[1], self.allowed))
        return True

    def test_type(self):
        self.deck.input("type", {"text": "ab" * 30})
        self.assertEqual([len(m) for m in self.sent], [82, 42])
        self.assertEqual([m[:2] for m in self.sent], [b"\x13\xff", b"\x13\0"])

    def test_key(self):
        self.deck.input("key", {"keys": ["ctrl+s"]})
        self.assertEqual(self.sent, [b"\x13\xff\x01\x16"])

    def test_move(self):
        self.deck.input("move", {"x": -250, "y": 30, "relative": True})
        self.assertEqual(self.position, [-250, 30])
        self.deck.input("move", {"x": 400, "y": 300})
        self.assertTrue(abs(self.position[0] - 400) <= 1 and abs(self.position[1] - 300) <= 1)

    def test_click(self):
        self.deck.input("click", {"x": 50, "y": 50, "button": "right", "count": 2})
        self.assertEqual([m[2] for m in self.sent[-4:]], [2, 0, 2, 0])
        self.assertTrue(abs(self.position[0] - 50) <= 1)

    def test_drag_lets_go_at_the_end(self):
        self.deck.input("drag", {"x": 90, "y": 0})
        self.assertEqual({m[2] for m in self.sent[:-1]}, {1})
        self.assertEqual(self.sent[-1][2], 0)

    def test_scroll(self):
        self.deck.input("scroll", {"amount": -3})
        self.assertEqual(self.sent[0][2:], b"\0" + b"\0\0\xff" * 3)

    def test_stopped(self):
        self.allowed = 0
        with self.assertRaises(RuntimeError):
            self.deck.input("type", {"text": "a" * 100})
        self.assertEqual(len(self.sent), 1)


class Keys(unittest.TestCase):
    def test_text(self):
        self.assertEqual(keys.text_to_keys("aA1!\n"), [(0, 4), (2, 4), (0, 0x1E), (2, 0x1E), (0, 0x28)])
        self.assertEqual(keys.text_to_keys("0)/?"), [(0, 0x27), (2, 0x27), (0, 0x38), (2, 0x38)])
        self.assertRaises(ValueError, keys.text_to_keys, "é")

    def test_combo(self):
        self.assertEqual(keys.combo_to_key("ctrl+shift+t"), (3, 0x17))
        self.assertEqual(keys.combo_to_key("F12"), (0, 0x45))
        self.assertRaises(ValueError, keys.combo_to_key, "hyper+a")

    def test_every_printable_character(self):
        self.assertEqual(len(keys.text_to_keys("".join(map(chr, range(32, 127))))), 95)


if __name__ == "__main__":
    unittest.main()
