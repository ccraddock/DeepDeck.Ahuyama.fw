"""Typing and mouse commands as messages for the DeepDeck, however they get there."""
import keys

MOUSE, KEYS = 0x12, 0x13
CONTROL, ACK = 0x82, 0x84
OUTPUT = 0x85  # what the computer on the USB cable wrote to its serial port

CHUNK = 40  # keys or mouse steps in one message, about a second's worth
BUTTONS = {"left": 1, "right": 2, "middle": 4}
MODES = ("type", "key", "move", "click", "scroll")


def actions(command, message):
    """Yield (kind, prefix, steps) for everything that does not need to know
    where the pointer is"""
    if command == "type":
        yield KEYS, b"", keys.text_to_keys(message["text"])
    elif command == "key":
        yield KEYS, b"", [keys.combo_to_key(c) for c in message["keys"]]
    elif command == "move":
        yield from move(message["x"], message["y"])
    elif command == "click":
        button = BUTTONS[message.get("button", "left")]
        for _ in range(message.get("count", 1)):
            yield MOUSE, bytes([button]), [(0, 0, 0)]
            yield MOUSE, b"\0", [(0, 0, 0)]
    elif command == "scroll":
        step = 1 if message["amount"] > 0 else -1
        yield MOUSE, b"\0", [(0, 0, step)] * abs(message["amount"])
    else:
        raise ValueError(f"unknown command {command!r}")


def move(x, y, button=0):
    steps = []
    while x or y:
        dx, dy = max(-100, min(100, x)), max(-100, min(100, y))
        steps.append((dx, dy, 0))
        x, y = x - dx, y - dy
    yield MOUSE, bytes([button]), steps


def messages(kind, prefix, steps, sequence):
    """Split into messages, each with the next sequence number after the given one"""
    for i in range(0, len(steps), CHUNK):
        sequence = (sequence + 1) % 256
        body = b"".join(bytes(v & 0xFF for v in step) for step in steps[i:i + CHUNK])
        yield sequence, bytes([kind, sequence]) + prefix + body
