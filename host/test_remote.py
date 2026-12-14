"""deepdeck-remote against a stand-in for the DeepDeck. Needs Python 3.13:
python3 -m unittest test_remote"""
import importlib.machinery
import importlib.util
import os
import re
import socket
import ssl
import stat
import tempfile
import threading
import unittest
from pathlib import Path

import inputs
import keys

loader = importlib.machinery.SourceFileLoader("remote", str(Path(__file__).with_name("deepdeck-remote")))
remote = importlib.util.module_from_spec(importlib.util.spec_from_loader("remote", loader))
loader.exec_module(remote)

CODE = "ABCD-EFGH-JKLM-NPQR-STUV"
KEY = bytes(range(32))
TYPED = {pair: char for char, pair in keys.CHARS.items()}


class FakeDeepDeck:
    def __init__(self, allowed=True, shell=None):
        """shell, if given, plays the other computer: it gets each line typed
        and returns what that line writes to the serial port"""
        self.allowed, self.received, self.shell, self.typed = allowed, [], shell, ""
        self.context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.context.maximum_version = ssl.TLSVersion.TLSv1_2
        self.context.set_ciphers("ECDHE-PSK-CHACHA20-POLY1305")
        self.context.set_psk_server_callback(self.find_key)
        self.listener = socket.create_server(("127.0.0.1", 0))
        self.host = "127.0.0.1:%d" % self.listener.getsockname()[1]
        threading.Thread(target=self.run, daemon=True).start()

    def find_key(self, name):
        self.name = name
        return {"pair": remote.code_key(CODE), "2": KEY}.get(name, b"")

    def run(self):
        while True:
            try:
                raw, _ = self.listener.accept()
            except OSError:
                return
            try:
                with self.context.wrap_socket(raw, server_side=True) as s:
                    self.serve(s)
            except OSError:
                pass

    def serve(self, s):
        def send(message):
            s.sendall(bytes([len(message)]) + message)

        if self.name == "pair":
            send(b"\x90\x02" + KEY)
        send(bytes([inputs.CONTROL, 1, 44, 1]))
        data = b""
        while part := s.recv(1024):
            data += part
            while data and len(data) > data[0]:
                message, data = data[1:data[0] + 1], data[data[0] + 1:]
                self.received.append(message)
                send(bytes([inputs.ACK, message[1], self.allowed]))
                if message[0] == inputs.KEYS and self.shell:
                    self.type(message[2:], send)

    def type(self, body, send):
        self.typed += "".join(TYPED[body[i], body[i + 1]] for i in range(0, len(body), 2))
        while "\n" in self.typed:
            line, self.typed = self.typed.split("\n", 1)
            out = self.shell(line)
            for i in range(0, len(out), 5):  # in pieces, as the serial port might
                send(bytes([inputs.OUTPUT]) + out[i:i + 5])


class Remote(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        remote.FILE = Path(folder.name) / "deepdeck" / "remote.json"

    def deck(self, **options):
        deck = FakeDeepDeck(**options)
        self.addCleanup(deck.listener.close)
        return deck

    def test_pair_then_type(self):
        deck = self.deck()
        remote.pair(deck.host, CODE.lower())
        self.assertEqual(stat.S_IMODE(os.stat(remote.FILE).st_mode), 0o600)
        connection = remote.connect()
        self.assertEqual(connection.control, 300)
        connection.run("type", {"text": "a" * 100})
        self.assertEqual([len(m) for m in deck.received], [82, 82, 42])
        self.assertEqual([m[1] for m in deck.received], [1, 2, 3])

    def test_wrong_code(self):
        with self.assertRaises(remote.Refused):
            remote.pair(self.deck().host, "ABCD-EFGH-JKLM-NPQR-STUW")
        self.assertFalse(remote.FILE.exists())

    def test_short_code(self):
        with self.assertRaises(remote.Refused):
            remote.pair("127.0.0.1:1", "ABCD")

    def test_control_off(self):
        deck = self.deck(allowed=False)
        remote.pair(deck.host, CODE)
        with self.assertRaises(remote.Refused):
            remote.connect().run("type", {"text": "a" * 100})
        self.assertEqual(len(deck.received), 1)

    def test_forgotten(self):
        deck = self.deck()
        remote.pair(deck.host, CODE)
        remote.FILE.write_text(remote.FILE.read_text().replace('"name": "2"', '"name": "1"'))
        with self.assertRaises(remote.Refused):
            remote.connect()

    def test_exec(self):
        def shell(line):
            if line.startswith("{ "):
                self.assertEqual(line, "{ ls /nope")
                return b"ls: cannot access '/nope'\n"
            self.assertTrue(line.startswith("} >/dev/ttyUSB0 2>&1; echo"), line)
            marker = re.search(r'echo "(\S+) \$\?" >/dev/ttyUSB0$', line)[1]
            return marker.encode() + b" 2\n"

        deck = self.deck(shell=shell)
        remote.pair(deck.host, CODE)
        output, status = remote.connect().shell("ls /nope", "/dev/ttyUSB0", 5)
        self.assertEqual((output, status), (b"ls: cannot access '/nope'\n", 2))

    def test_exec_nothing_back(self):
        deck = self.deck(shell=lambda line: b"")
        remote.pair(deck.host, CODE)
        with self.assertRaisesRegex(remote.Refused, "serial-setup"):
            remote.connect().shell("true", "/dev/ttyUSB0", 0.5)

    def test_setup_text_is_typeable(self):
        keys.text_to_keys(remote.setup_text("/dev/ttyUSB0"))

    def test_not_paired(self):
        with self.assertRaises(remote.Refused):
            remote.connect()


if __name__ == "__main__":
    unittest.main()
