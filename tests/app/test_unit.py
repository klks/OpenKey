# SPDX-License-Identifier: MIT
"""tools/openkey/unit.py against a fake port; no unit is touched."""
import base64
import builtins
import struct
import sys
import zlib
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).absolute().parents[2] / "tools" / "openkey"))
import unit  # noqa: E402


class Port:
    def __init__(self, answer):
        self.answer, self.sent, self.out = answer, b"", []

    def write(self, data):
        self.sent += data
        self.out = [self.answer[i:i + 7] for i in range(0, len(self.answer), 7)]  # in pieces

    @property
    def in_waiting(self):
        return len(self.out[0]) if self.out else 0

    def read(self, size):
        if not self.out:
            return b""
        got, rest = self.out[0][:size], self.out[0][size:]
        self.out[:1] = [rest] if rest else []
        return got


def fails(f):
    try:
        f()
    except unit.Failed:
        return True
    return False


class FakeStdin:
    def __init__(self, tty):
        self.tty = tty

    def isatty(self):
        return self.tty


def captured_key_cases(check):
    """unit.py capture: --add adds the keys; without a terminal it does not fail for want of input."""
    keys = ["A0A1A2A3A4A5", "FFFFFFFFFFFF"]
    added = []
    old = unit.add_captured_keys, sys.stdin, builtins.input
    unit.add_captured_keys = lambda ks, drive=None, say=print: added.append(list(ks))
    try:
        # --add / --yes: added at once, no terminal needed
        sys.stdin = FakeStdin(False)
        unit.offer_captured_keys(keys, True, say=lambda s: None)
        check(added == [keys], "--add adds without asking")

        # no terminal, no flag: not added, said so, no exception
        added.clear()
        said = []
        unit.offer_captured_keys(keys, False, say=said.append)
        check(not added and any("not added" in s for s in said), "no tty: not added and reported")

        # a terminal, "y" adds; "n" does not
        sys.stdin = FakeStdin(True)
        added.clear()
        builtins.input = lambda *a: "y"
        unit.offer_captured_keys(keys, False, say=lambda s: None)
        check(added == [keys], "terminal y adds")
        added.clear()
        builtins.input = lambda *a: "n"
        unit.offer_captured_keys(keys, False, say=lambda s: None)
        check(not added, "terminal n does not add")

        # a terminal whose input hits end of file: not added, no traceback
        added.clear()

        def eof(*a):
            raise EOFError

        builtins.input = eof
        unit.offer_captured_keys(keys, False, say=lambda s: None)
        check(not added, "EOFError: not added, no traceback")

        # no keys: nothing added, nothing asked
        added.clear()

        def asked(*a):
            raise AssertionError("asked with no keys")

        builtins.input = asked
        unit.offer_captured_keys([], False, say=lambda s: None)
        check(not added, "no keys: nothing to do")
    finally:
        unit.add_captured_keys, sys.stdin, builtins.input = old


def run():
    bad = 0
    count = 0

    def check(cond, what):
        nonlocal bad, count
        count += 1
        if not cond:
            print("FAIL unit.py:", what)
            bad += 1

    unit.REPLY_S = 0.2
    u = unit.Unit(Port(b"version 0.1.0\r\nlayout yes\r\nok\r\n"))
    lines = u.command("info")
    check(u.port.sent == b"info\n" and u.value(lines, "version") == "0.1.0", "lines and values")
    check(fails(lambda: unit.Unit(Port(b"error no update\r\n")).command("update ok")), "error answer")
    check(fails(lambda: unit.Unit(Port(b"half an ans")).command("info")), "no end: time limit")

    pixels = struct.pack("<4H", 0xF800, 0x07E0, 0x001F, 0xFFFF)
    shot = ["2 2 rgb565", base64.b64encode(pixels).decode()]
    w, h, got = unit.decode_shot(shot)
    check((w, h, got) == (2, 2, pixels), "screenshot")
    check(fails(lambda: unit.decode_shot(["2 3 rgb565", shot[1]])), "short screenshot")
    check(fails(lambda: unit.decode_shot(["x"])), "damaged size line")
    data = unit.png(w, h, got)
    at = data.index(b"IDAT")
    rows = zlib.decompress(data[at + 4:at + 4 + struct.unpack(">I", data[at - 4:at])[0]])
    check(rows == b"\0\xff\0\0\0\xff\0\0\0\0\xff\xff\xff\xff", "png colours")
    captured_key_cases(check)
    print("  unit.py: %d cases, %d failures" % (count, bad))
    return bad
