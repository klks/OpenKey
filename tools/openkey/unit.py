#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Talk to a unit running OpenKey. Needs pyserial.

    unit.py info                 any command of the unit, one shot
    unit.py key OK
    unit.py install FILE.uf2     copy to the OPENKEY drive, confirm, wait, check
    unit.py shot FILE.png        screenshot
    unit.py keys [--solver NAME] find the missing Mifare Classic keys of the card in memory (docs/KEYS.md)
    unit.py capture [--solver NAME] [--add] find a reader's keys from the captured logins (docs/KEYS.md)

--port and --drive override the search by USB IDs and drive label.
"""
import argparse
import base64
import os
import shutil
import struct
import sys
import threading
import time
import zlib
from pathlib import Path

USB_VID, USB_PID = 0x6300, 0x5200
LABEL = "OPENKEY"
REPLY_S = 5.0      # silence after which an answer counts as lost
COMMAND_S = 30.0   # one command, all of it
COPY_S = 90.0
RECEIVE_S = 60.0
INSTALL_S = 120.0


class Failed(Exception):
    pass


class Unit:
    """The command port. port: anything with write(), read(), in_waiting and a read timeout."""

    def __init__(self, port):
        self.port = port

    def command(self, text):
        """Send one command; returns its lines without the final ok."""
        if hasattr(self.port, "reset_input_buffer"):
            self.port.reset_input_buffer()
        self.port.write(text.encode("ascii") + b"\n")
        lines = []
        end = time.monotonic() + COMMAND_S
        quiet = time.monotonic() + REPLY_S
        part = b""
        while time.monotonic() < min(end, quiet):
            # in blocks: data gets lost on Windows when it is fetched byte by byte
            part += self.port.read(max(1, self.port.in_waiting))
            *whole, part = part.split(b"\n")
            for raw in whole:
                line = raw.decode("ascii", "replace").rstrip("\r")
                quiet = time.monotonic() + REPLY_S
                if line == "ok":
                    return lines
                if line.startswith("error "):
                    raise Failed("%s: %s" % (text, line[6:]))
                lines.append(line)
        raise Failed("%s: no answer from the unit" % text)

    def value(self, lines, key):
        return next((s[len(key) + 1:] for s in lines if s.startswith(key + " ")), None)


def find_port():
    from serial.tools import list_ports

    ports = [p.device for p in list_ports.comports() if (p.vid, p.pid) == (USB_VID, USB_PID)]
    if len(ports) > 1:
        raise Failed("several units: %s; use --port" % ", ".join(ports))
    return ports[0] if ports else None


def open_unit(name=None):
    import serial

    name = name or find_port()
    if not name:
        raise Failed("no unit found (USB %04x:%04x)" % (USB_VID, USB_PID))
    try:
        return Unit(serial.Serial(name, 115200, timeout=0.2, write_timeout=REPLY_S))
    except serial.SerialException as e:
        raise Failed("cannot open %s: %s" % (name, e))


def find_drive():
    """Mount point of the drive labelled OPENKEY, or None."""
    found = []
    if os.name == "nt":
        import ctypes

        kernel = ctypes.windll.kernel32
        kernel.SetErrorMode(1)  # no "insert a disk" dialogs
        mask = kernel.GetLogicalDrives()
        for i in range(26):
            root = "%c:\\" % (65 + i)
            if not mask >> i & 1 or kernel.GetDriveTypeW(root) != 2:  # removable only
                continue
            label = ctypes.create_unicode_buffer(64)
            if kernel.GetVolumeInformationW(root, label, 64, None, None, None, None, 0) and \
                    label.value.upper() == LABEL:
                found.append(Path(root))
    else:
        for base in (Path("/Volumes"), *Path("/media").glob("*"), *Path("/run/media").glob("*")):
            if (base / LABEL).is_dir():
                found.append(base / LABEL)
    if len(found) > 1:
        raise Failed("several drives named %s; use --drive" % LABEL)
    return found[0] if found else None


def read_captured(drive=None, port=None):
    """The captured logins as text lines: the drive file logs/captured.txt, else the unit's command."""
    root = Path(drive) if drive else find_drive()
    if root:
        f = root / "logs" / "captured.txt"
        if f.is_file():
            return f.read_text(errors="replace").splitlines()
    return open_unit(port).command("capture")


def add_captured_keys(keys, drive=None, say=print):
    """Append new keys to keys/captured.dic on the drive, so READ tries them later (docs/KEYS.md)."""
    root = Path(drive) if drive else find_drive()
    if not root:
        say("no OPENKEY drive: add the keys to a file in keys/ yourself")
        return
    folder = root / "keys"
    folder.mkdir(exist_ok=True)
    dic = folder / "captured.dic"
    have = {ln.strip().upper() for ln in dic.read_text(errors="replace").splitlines()} if dic.is_file() else set()
    new = [k for k in keys if k not in have]
    if not new:
        say("all of them are in keys/captured.dic already")
        return
    with open(dic, "a") as out:
        out.write("".join(k + "\n" for k in new))
    say("added %d key(s) to keys/captured.dic" % len(new))


def offer_captured_keys(keys, add, drive=None, say=print):
    """Add the recovered keys to captured.dic. add: do it without asking. Otherwise ask in a
    terminal; with no tty (a script) report they were not added, rather than fail on no input."""
    if not keys:
        return
    if not add and sys.stdin.isatty():
        try:
            add = input("add %d key(s) to keys/captured.dic? [y/N] " % len(keys)).strip().lower() == "y"
        except EOFError:
            add = False
    if add:
        add_captured_keys(keys, drive, say)
    else:
        say("%d key(s) not added; rerun with --add to add them to keys/captured.dic" % len(keys))


def wait_for(what, seconds, probe, pause=0.5):
    end = time.monotonic() + seconds
    while True:
        got = probe()
        if got:
            return got
        if time.monotonic() > end:
            raise Failed("%s: nothing after %d s" % (what, seconds))
        time.sleep(pause)


def copy(source, target):
    """Copy and push it out of the PC's cache, with a time limit."""
    error = []

    def run():
        try:
            with open(source, "rb") as src, open(target, "wb") as dst:
                shutil.copyfileobj(src, dst, 4096)
                dst.flush()
                os.fsync(dst.fileno())
        except OSError as e:
            error.append(e)

    t = threading.Thread(target=run, daemon=True)
    t.start()
    t.join(COPY_S)
    if t.is_alive():
        raise Failed("copy did not end after %d s" % COPY_S)
    if error:
        raise Failed("copy failed: %s" % error[0])


def file_version(path):
    sys.path.insert(0, str(Path(__file__).absolute().parent))
    import image

    try:
        raw = Path(path).read_bytes()
        _, _, v, _ = image.check(image.from_uf2(raw)[0])
    except (image.Bad, OSError) as e:
        raise Failed("%s: %s" % (path, e))
    return "%d.%d.%d" % (v >> 24, v >> 16 & 255, v & 0xFFFF)


def install(path, port=None, drive=None, say=print):
    version = file_version(path)
    unit = open_unit(port)
    info = unit.command("info")
    say("unit runs %s, file is %s" % (unit.value(info, "version"), version))
    if unit.value(info, "layout") != "yes":
        raise Failed("the unit has no drive yet: run the first setup")
    unit.command("update cancel")
    root = Path(drive) if drive else wait_for("drive " + LABEL, 20, find_drive)
    folder = root / "update"
    target = (folder if folder.is_dir() else root) / "openkey.uf2"
    say("copying")
    copy(path, target)

    def received():
        lines = unit.command("update")
        for s in lines:
            if s.startswith("ready ") or s == "assets installed":
                return s
            if s.startswith("bad "):
                raise Failed("the unit refused the file: " + s[4:])
        return None

    if wait_for("the file on the unit", RECEIVE_S, received) == "assets installed":
        unit.command("update cancel")
        assets_ok(unit)
        say("the unit runs %s already; its asset pack is installed now" % version)
        return
    unit.command("update ok")
    say("installing")
    unit.port.close()
    time.sleep(2)  # it restarts

    def back():
        try:
            u = open_unit(port)
            try:
                lines = u.command("update")
            finally:
                u.port.close()
        except (Failed, OSError):
            return None
        if "report returned" in lines:
            raise Failed("the new version did not run; the unit went back to the old one")
        return lines if "state good" in lines else None

    lines = wait_for("the unit after the restart", INSTALL_S, back, 1.0)
    present = unit.value(lines, "present")
    if present != version:
        raise Failed("the unit runs %s, not %s" % (present, version))
    u = open_unit(port)
    try:
        assets_ok(u)
    finally:
        u.port.close()
    say("installed " + version)


def assets_ok(unit):
    """Fails if the unit's app names an asset pack it does not have."""
    state = unit.value(unit.command("info"), "assets")
    if state is not None and not state.startswith("ok"):
        raise Failed("the unit has no asset pack for its app (assets %s)" % state)


def rgb888(c):
    r, g, b = c >> 11, c >> 5 & 63, c & 31
    return bytes((r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2))


def png(width, height, pixels):
    """pixels: little-endian RGB565."""
    rows = b"".join(
        b"\0" + b"".join(rgb888(c) for c in struct.unpack_from("<%dH" % width, pixels, y * width * 2))
        for y in range(height))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    head = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", head) + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b"")


def decode_shot(lines):
    """The answer to "shot" as (width, height, RGB565 bytes)."""
    try:
        width, height, kind = lines[0].split()
        width, height = int(width), int(height)
        pixels = b"".join(base64.b64decode(s, validate=True) for s in lines[1:])
    except (IndexError, ValueError) as e:
        raise Failed("damaged screenshot: %s" % e)
    if kind != "rgb565" or len(pixels) != width * height * 2:
        raise Failed("damaged screenshot: %d bytes" % len(pixels))
    return width, height, pixels


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0],
                                 epilog=__doc__.split("\n", 2)[2], formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("--port")
    ap.add_argument("--drive")
    ap.add_argument("--solver", default="own",
                    help="keys: own (default), staticnested_2nt or fm11rf08s; capture: own or mfkey32v2")
    ap.add_argument("--add", "--yes", dest="add", action="store_true",
                    help="capture: add the recovered keys to keys/captured.dic without asking")
    ap.add_argument("command", nargs="+")
    args = ap.parse_args()
    cmd, rest = args.command[0], args.command[1:]
    try:
        if cmd == "install":
            if len(rest) != 1:
                ap.error("install FILE")
            install(rest[0], args.port, args.drive)
        elif cmd == "keys" and not rest:
            sys.path.insert(0, str(Path(__file__).absolute().parent))
            import findkeys

            try:
                findkeys.run(open_unit(args.port), solver=args.solver)
            except findkeys.Failed as e:
                raise Failed(str(e))
        elif cmd == "capture" and not rest:
            sys.path.insert(0, str(Path(__file__).absolute().parent))
            import capturekeys
            import findkeys

            try:
                found = capturekeys.run(read_captured(args.drive, args.port), solver=args.solver)
            except findkeys.Failed as e:
                raise Failed(str(e))
            offer_captured_keys(capturekeys.all_keys(found), args.add, args.drive)
        elif cmd == "shot" and len(rest) == 1:
            data = png(*decode_shot(open_unit(args.port).command("shot")))
            Path(rest[0]).write_bytes(data)
        else:
            for line in open_unit(args.port).command(" ".join(args.command)):
                print(line)
    except (Failed, OSError) as e:
        sys.exit("error: %s" % e)


if __name__ == "__main__":
    main()
