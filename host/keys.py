"""Text and key names to USB keyboard codes, for a US layout."""
CTRL, SHIFT, ALT, SUPER = 1, 2, 4, 8
MODIFIERS = {"ctrl": CTRL, "control": CTRL, "shift": SHIFT, "alt": ALT, "super": SUPER, "win": SUPER, "cmd": SUPER}

NAMED = {"enter": 0x28, "return": 0x28, "esc": 0x29, "escape": 0x29, "backspace": 0x2A, "tab": 0x2B, "space": 0x2C,
         "insert": 0x49, "home": 0x4A, "pageup": 0x4B, "delete": 0x4C, "end": 0x4D, "pagedown": 0x4E,
         "right": 0x4F, "left": 0x50, "down": 0x51, "up": 0x52}
NAMED.update({f"f{n}": 0x39 + n for n in range(1, 13)})

CHARS = {"\n": (0, 0x28), "\t": (0, 0x2B), " ": (0, 0x2C)}
for i in range(26):
    CHARS[chr(97 + i)] = (0, 4 + i)
    CHARS[chr(65 + i)] = (SHIFT, 4 + i)
for plain, shifted, code in zip("1234567890", "!@#$%^&*()", range(0x1E, 0x28)):
    CHARS[plain], CHARS[shifted] = (0, code), (SHIFT, code)
for plain, shifted, code in zip("-=[]\\;'`,./", "_+{}|:\"~<>?",
                                (0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38)):
    CHARS[plain], CHARS[shifted] = (0, code), (SHIFT, code)


def text_to_keys(text):
    missing = sorted({c for c in text if c not in CHARS})
    if missing:
        raise ValueError(f"cannot type {' '.join(map(repr, missing))} on a US keyboard")
    return [CHARS[c] for c in text]


def combo_to_key(combo):
    """"ctrl+shift+t" or "enter" """
    parts = combo.lower().split("+") if combo != "+" else ["+"]
    modifiers = 0
    for part in parts[:-1]:
        if part not in MODIFIERS:
            raise ValueError(f"unknown modifier {part!r}")
        modifiers |= MODIFIERS[part]
    if parts[-1] in NAMED:
        return modifiers, NAMED[parts[-1]]
    if parts[-1] in CHARS:
        extra, code = CHARS[parts[-1]]
        return modifiers | extra, code
    raise ValueError(f"unknown key {parts[-1]!r}")
