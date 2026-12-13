"""Which agents are running, what each is doing, and which key it is on."""
import os
import re

NONE, IDLE, BUSY, DONE, NEEDS = range(5)
STATE_NAMES = ("none", "idle", "busy", "finished", "needs you")
SLOTS = [slot for slot in range(16) if slot != 3]  # 3 is the layer key
NAME_BYTES = 20

# Tools that are themselves a question to the user
ASKING_TOOLS = ("AskUserQuestion", "ExitPlanMode")
ASKING_NOTIFICATIONS = ("permission_prompt", "elicitation_dialog", "elicitation_url_dialog", "agent_needs_input")


# Kinds of question, as the DeepDeck knows them
ASK_NOTHING, ASK_PERMISSION, ASK_OTHER = range(3)


class Question:
    number = 0  # of the last one

    def __init__(self, kind, title, text, sub=None, tool=None, time=0):
        Question.number = Question.number % 255 + 1
        self.id = Question.number
        self.kind, self.title, self.text = kind, title, text
        self.sub, self.tool, self.time = sub, tool, time


class Agent:
    def __init__(self, pid, slot, name, tty, program="claude", cwd=""):
        self.pid, self.slot, self.name, self.tty = pid, slot, name, tty
        self.program, self.cwd = program, cwd
        self.state = IDLE
        self.questions = []  # not answered yet
        self.last_event = 0

    def question(self):
        """What to show on the DeepDeck, or None"""
        if self.state != NEEDS or not self.questions:
            return None
        if len(self.questions) > 1:
            # No telling which of them its window shows first
            last = self.questions[-1]
            several = Question.__new__(Question)
            several.id, several.kind = last.id, ASK_OTHER
            several.title, several.text = "Asks several things", "Answer them in its window"
            return several
        return self.questions[0]

    def settle(self, state):
        self.questions = []
        self.state = state


def apply_event(agent, event):
    """Update an agent's state and questions after a hook event."""
    name, tool, sub = event.get("hook_event_name"), event.get("tool_name"), event.get("agent_id")
    time = event.get("time", 0)
    title, text = event.get("question") or ("Needs you", "Look at its window")

    if name == "PermissionRequest" or (name == "PreToolUse" and tool in ASKING_TOOLS):
        kind = ASK_OTHER if tool in ASKING_TOOLS else ASK_PERMISSION
        if tool in ASKING_TOOLS:  # both events can come for the same question
            agent.questions = [q for q in agent.questions if (q.sub, q.tool) != (sub, tool)]
        agent.questions.append(Question(kind, title, text, sub, tool, time))
        agent.state = NEEDS
    elif name == "Notification":
        if event.get("notification_type") in ASKING_NOTIFICATIONS and agent.state != NEEDS:
            agent.questions = [Question(ASK_OTHER, title, text, sub, None, time)]
            agent.state = NEEDS
    elif name in ("PreToolUse", "PostToolUse", "PostToolUseFailure"):
        if agent.state == NEEDS:
            # Tools run side by side, so only the one that asked, or the same
            # agent carrying on a while later, means the question was answered
            for q in list(agent.questions):
                finished = name != "PreToolUse" and (q.sub, q.tool) == (sub, tool)
                if finished or (q.sub == sub and (q.tool is None or (name == "PreToolUse" and time - q.time > 2e9))):
                    agent.questions.remove(q)
                    if finished:
                        break
            if not agent.questions:
                agent.state = BUSY
        elif not sub:  # background work after the agent has finished is not news
            agent.state = BUSY
    elif not sub and name in ("UserPromptSubmit", "Stop", "StopFailure", "Interrupt", "SessionStart"):
        agent.settle({"UserPromptSubmit": BUSY, "Stop": DONE, "StopFailure": NEEDS}.get(name, IDLE))


def short_name(text):
    text = re.sub(r"[^ -~]+", "", text).strip() or "agent"
    return text[:NAME_BYTES]


class Agents:
    def __init__(self):
        self.by_pid = {}

    def add(self, pid):
        """@return the agent, or None if it has no terminal or there is no key left"""
        if pid in self.by_pid:
            return self.by_pid[pid]
        tty, cwd, program = self.look_up(pid)
        used = {a.slot for a in self.by_pid.values()}
        free = [s for s in SLOTS if s not in used]
        if tty is None or not free:
            return None
        agent = self.by_pid[pid] = Agent(pid, free[0], short_name(os.path.basename(cwd)), tty, program, cwd)
        return agent

    @staticmethod
    def look_up(pid):
        try:
            # Codex has /dev/tty as its input, which does not say which one it is
            files = [os.readlink(f"/proc/{pid}/fd/{n}") for n in (0, 1, 2)]
            cwd = os.readlink(f"/proc/{pid}/cwd")
            with open(f"/proc/{pid}/comm") as f:
                program = f.read().strip()
        except OSError:
            return None, "", ""
        return next((f for f in files if f.startswith("/dev/pts/")), None), cwd, program

    def find(self, event):
        """Codex sessions can share the process that runs their hooks, so go by folder"""
        agent = event.get("pid") and self.add(event["pid"])
        if agent and agent.program == "codex" and agent.cwd != event.get("cwd"):
            same = [a for a in self.by_pid.values() if a.program == "codex" and a.cwd == event.get("cwd")]
            return same[0] if len(same) == 1 else agent
        return agent

    def event(self, event):
        """@return the agent if anything about it changed"""
        agent = self.find(event)
        # Hooks run side by side, so a late one must not undo a newer one
        if not agent or event["time"] < agent.last_event:
            return None
        agent.last_event = event["time"]
        before = (agent.state, agent.name, [q.id for q in agent.questions])
        if event.get("session_title"):
            agent.name = short_name(event["session_title"])
        apply_event(agent, event)
        return agent if (agent.state, agent.name, [q.id for q in agent.questions]) != before else None

    def refresh(self):
        """Add agents already running, drop the ones that have gone. @return changed slots"""
        running = set()
        for entry in os.listdir("/proc"):
            if entry.isdigit():
                try:
                    with open(f"/proc/{entry}/comm") as f:
                        if f.read().strip() in ("claude", "codex"):
                            running.add(int(entry))
                except OSError:
                    pass
        changed = [a.slot for pid, a in self.by_pid.items() if pid not in running]
        for pid in [p for p in self.by_pid if p not in running]:
            del self.by_pid[pid]
        for pid in sorted(running - set(self.by_pid)):
            agent = self.add(pid)
            if agent:
                changed.append(agent.slot)
        return changed

    def in_slot(self, slot):
        return next((a for a in self.by_pid.values() if a.slot == slot), None)
