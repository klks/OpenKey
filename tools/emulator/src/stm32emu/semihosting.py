# SPDX-License-Identifier: GPL-3.0-or-later
"""ARM semihosting: firmware calling back into the emulator.

Semihosting is the debugger-assisted I/O channel every ARM toolchain ships
with. Firmware executes ``BKPT 0xAB`` with an operation number in ``r0`` and a
pointer to its arguments in ``r1``; the debugger -- us -- performs the
operation and puts the result back in ``r0``.

Why it earns its place here: an arm-none-eabi toolchain (``compiler/``) builds
firmware against newlib, and linking with ``--specs=rdimon.specs`` makes
``printf`` come out through this channel. Without a handler, ``BKPT`` halted
the run, so the first ``printf`` in a test firmware looked like a crash. With
one, ``printf`` works before a single line of UART setup exists, and
``exit()`` ends the run with a status the harness can assert on::

    arm-none-eabi-gcc ... --specs=rdimon.specs -lrdimon

    with Target.from_mcu("stm32f103c8", firmware="app.elf.bin") as t:
        t.run(max_instructions=1_000_000)
        assert b"self test passed" in t.semihosting.output
        assert t.semihosting.exit_code == 0

What is implemented
-------------------

The console and exit operations, which is what a hosted-newlib firmware
actually uses, plus enough of the file operations to make ``stdout``/``stderr``
work as files. Real file access is deliberately *not* implemented: firmware
under emulation opening arbitrary host paths is a sharp edge nobody asked for,
so anything but the special ``:tt`` console stream is refused. That refusal is
a legitimate semihosting answer -- the host is allowed to say a file cannot be
opened -- so firmware handles it on a path it already has.
"""

from __future__ import annotations

import logging
from typing import TYPE_CHECKING

from unicorn import UcError
from unicorn import arm_const as ac

if TYPE_CHECKING:
    from .emulator import Emulator

log = logging.getLogger(__name__)

#: The immediate in `BKPT 0xAB` that marks a semihosting call, per the spec.
SEMIHOST_IMM = 0xAB
#: Thumb encoding of `bkpt 0xab`.
BKPT_AB = 0xBEAB

# Operation numbers (ARM semihosting specification, "SYS_" calls).
SYS_OPEN = 0x01
SYS_CLOSE = 0x02
SYS_WRITEC = 0x03
SYS_WRITE0 = 0x04
SYS_WRITE = 0x05
SYS_READ = 0x06
SYS_READC = 0x07
SYS_ISERROR = 0x08
SYS_ISTTY = 0x09
SYS_SEEK = 0x0A
SYS_FLEN = 0x0C
SYS_REMOVE = 0x0E
SYS_RENAME = 0x0F
SYS_CLOCK = 0x10
SYS_TIME = 0x11
SYS_ERRNO = 0x13
SYS_GET_CMDLINE = 0x15
SYS_HEAPINFO = 0x16
SYS_EXIT = 0x18
SYS_EXIT_EXTENDED = 0x20
SYS_ELAPSED = 0x30
SYS_TICKFREQ = 0x31

OP_NAMES = {
    SYS_OPEN: "OPEN", SYS_CLOSE: "CLOSE", SYS_WRITEC: "WRITEC",
    SYS_WRITE0: "WRITE0", SYS_WRITE: "WRITE", SYS_READ: "READ",
    SYS_READC: "READC", SYS_ISERROR: "ISERROR", SYS_ISTTY: "ISTTY",
    SYS_SEEK: "SEEK", SYS_FLEN: "FLEN", SYS_REMOVE: "REMOVE",
    SYS_RENAME: "RENAME", SYS_CLOCK: "CLOCK", SYS_TIME: "TIME",
    SYS_ERRNO: "ERRNO", SYS_GET_CMDLINE: "GET_CMDLINE",
    SYS_HEAPINFO: "HEAPINFO", SYS_EXIT: "EXIT",
    SYS_EXIT_EXTENDED: "EXIT_EXTENDED", SYS_ELAPSED: "ELAPSED",
    SYS_TICKFREQ: "TICKFREQ",
}

#: ADP_Stopped_ApplicationExit -- a clean `exit()`, with the code in r1.
ADP_STOPPED_APPLICATION_EXIT = 0x20026

#: File handles we hand out for the console streams. Real files get nothing.
STDIN_HANDLE = 1
STDOUT_HANDLE = 2
STDERR_HANDLE = 3
#: The magic file below, which is not a stream at all.
FEATURES_HANDLE = 4

#: ``:semihosting-features`` -- the ARM specification's capability probe.
#:
#: A hosted newlib opens this *before* deciding how to exit. Refusing it is a
#: legal answer meaning "no extensions", and the cost of that answer is
#: concrete: newlib falls back to plain SYS_EXIT, which on a 32-bit target has
#: nowhere to put an exit code, so every ``exit(n)`` arrives as 0. Advertising
#: the extensions is what makes ``exit(3)`` actually report 3.
#:
#: Four magic bytes, then one flag byte per feature group.
FEATURES_MAGIC = b"SHFB"
SH_EXT_EXIT_EXTENDED = 1 << 0    # SYS_EXIT_EXTENDED is understood
SH_EXT_STDOUT_STDERR = 1 << 1    # :tt can be opened separately for stderr
FEATURES_DATA = FEATURES_MAGIC + bytes(
    [SH_EXT_EXIT_EXTENDED | SH_EXT_STDOUT_STDERR]
)


class Semihosting:
    """Handles ``BKPT 0xAB`` calls from firmware."""

    def __init__(self, emulator: "Emulator", enabled: bool = True):
        self.emulator = emulator
        self.enabled = enabled
        #: Everything firmware has written to stdout and stderr.
        self.output = bytearray()
        self.stderr = bytearray()
        #: Bytes firmware can read back through SYS_READC / SYS_READ.
        self.input = bytearray()
        #: Set by SYS_EXIT. None until firmware exits.
        self.exit_code: int | None = None
        self.calls = 0
        self._line = bytearray()
        #: Read position within the :semihosting-features pseudo-file.
        self._features_pos = 0
        #: True once firmware has read the capability probe. Worth exposing:
        #: it is the difference between an exit status that survives and one
        #: that silently becomes 0.
        self.features_read = False
        #: Which exit call firmware chose, once it has exited.
        self.exit_extended = False

    # -- console ------------------------------------------------------------

    def feed(self, data: bytes | str) -> None:
        """Queue input for firmware's ``getchar``."""
        if isinstance(data, str):
            data = data.encode()
        self.input.extend(data)

    def _emit(self, data: bytes, error_stream: bool = False) -> None:
        (self.stderr if error_stream else self.output).extend(data)
        for byte in data:
            if byte in (0x0A, 0x0D):
                if self._line:
                    log.info("[semihosting] %s", self._line.decode("utf-8", "replace"))
                    self._line.clear()
            else:
                self._line.append(byte)

    def flush(self) -> None:
        """Log a partial final line. Called when the run ends."""
        if self._line:
            log.info("[semihosting] %s", self._line.decode("utf-8", "replace"))
            self._line.clear()

    # -- memory helpers -----------------------------------------------------

    def _u32(self, addr: int) -> int:
        return int.from_bytes(self.emulator.uc.mem_read(addr, 4), "little")

    def _args(self, block: int, count: int) -> list[int]:
        """The argument block SYS_ calls point at: `count` words at `block`."""
        return [self._u32(block + 4 * i) for i in range(count)]

    def _cstring(self, addr: int, length: int | None = None) -> bytes:
        uc = self.emulator.uc
        if length is not None:
            return bytes(uc.mem_read(addr, length))
        out = bytearray()
        # Read in pages: a NUL-terminated string of unknown length would
        # otherwise be one Unicorn call per byte.
        while len(out) < 4096:
            try:
                chunk = bytes(uc.mem_read(addr + len(out), 64))
            except UcError:
                # The 64 bytes run past the end of mapped memory -- a string
                # near the top of SRAM, where the stack lives. Fall back to
                # bytes, stopping at the NUL or the end of the region. (A
                # failure here used to reject a perfectly good string.)
                chunk = bytearray()
                while len(chunk) < 64:
                    try:
                        byte = uc.mem_read(addr + len(out) + len(chunk), 1)
                    except UcError:
                        break
                    chunk += byte
                    if byte[0] == 0:
                        break
                if not chunk:
                    raise
                chunk = bytes(chunk)
                if b"\x00" not in chunk and len(chunk) < 64:
                    out.extend(chunk)
                    break
            nul = chunk.find(b"\x00")
            if nul >= 0:
                out.extend(chunk[:nul])
                break
            out.extend(chunk)
        return bytes(out)

    # -- dispatch -----------------------------------------------------------

    def is_semihosting_call(self, pc: int) -> bool:
        """Was the halted instruction ``bkpt 0xab``?

        Unicorn reports every ``BKPT`` through the same hook, and a debugger
        breakpoint planted by firmware is not ours to answer. The immediate is
        the only thing that distinguishes them, so it has to be read back out
        of memory.
        """
        try:
            insn = int.from_bytes(self.emulator.uc.mem_read(pc, 2), "little")
        except UcError:
            return False
        return insn == BKPT_AB

    def handle(self, pc: int) -> int | None:
        """Service the call at `pc`.

        Returns the address to resume at -- the halfword after the ``BKPT``,
        which the hook reports PC still sitting on -- or None if the call
        ended the run.

        The caller resumes through the same ``redirect_pc`` path exception
        entry uses rather than writing PC here. Writing it from inside the
        hook looks like it works and does not: the Thumb bit is not part of
        the value, so execution resumes in ARM state and the next instruction
        decodes as garbage. ``run()`` restarts the chunk with ``pc | 1``,
        which is what makes it come back in Thumb.
        """
        if not self.enabled:
            return None
        uc = self.emulator.uc
        op = uc.reg_read(ac.UC_ARM_REG_R0)
        arg = uc.reg_read(ac.UC_ARM_REG_R1)
        self.calls += 1

        try:
            result = self._dispatch(op, arg)
        except UcError as exc:
            log.warning("semihosting %s: bad pointer (%s)",
                        OP_NAMES.get(op, hex(op)), exc)
            result = -1

        if result is None:
            return None         # the call stopped the run (SYS_EXIT)

        uc.reg_write(ac.UC_ARM_REG_R0, result & 0xFFFF_FFFF)
        return pc + 2

    def _dispatch(self, op: int, arg: int) -> int | None:
        if op == SYS_WRITEC:
            self._emit(bytes(self.emulator.uc.mem_read(arg, 1)))
            return 0
        if op == SYS_WRITE0:
            self._emit(self._cstring(arg))
            return 0
        if op == SYS_WRITE:
            handle, buf, length = self._args(arg, 3)
            self._emit(
                bytes(self.emulator.uc.mem_read(buf, length)),
                error_stream=handle == STDERR_HANDLE,
            )
            return 0            # 0 = every byte written
        if op == SYS_READ:
            handle, buf, length = self._args(arg, 3)
            if handle == FEATURES_HANDLE:
                chunk = FEATURES_DATA[self._features_pos:self._features_pos + length]
                self.emulator.uc.mem_write(buf, chunk)
                self._features_pos += len(chunk)
                self.features_read = True
                return length - len(chunk)
            take = min(length, len(self.input))
            if take:
                self.emulator.uc.mem_write(buf, bytes(self.input[:take]))
                del self.input[:take]
            return length - take    # bytes *not* read
        if op == SYS_READC:
            if not self.input:
                return -1
            return self.input.pop(0)
        if op == SYS_OPEN:
            name_ptr, mode, name_len = self._args(arg, 3)
            name = self._cstring(name_ptr, name_len)
            if name == b":tt":
                # The console. Mode 0-3 is read, 4-7 write, 8-11 append.
                return STDIN_HANDLE if mode < 4 else (
                    STDERR_HANDLE if mode >= 8 else STDOUT_HANDLE
                )
            if name == b":semihosting-features":
                self._features_pos = 0
                return FEATURES_HANDLE
            log.warning(
                "semihosting: firmware tried to open %r; only the :tt console "
                "is available, host files are deliberately not exposed",
                name.decode("utf-8", "replace"),
            )
            return -1
        if op == SYS_CLOSE:
            return 0
        if op == SYS_ISTTY:
            # The features file is a file, not a terminal. Claiming otherwise
            # makes newlib treat it as an unbuffered stream and skip the read.
            return 0 if self._args(arg, 1)[0] == FEATURES_HANDLE else 1
        if op == SYS_ISERROR:
            # The status is a signed return value, and only a NEGATIVE one is
            # an error: a byte count or a handle is not.
            status = self._args(arg, 1)[0]
            return 1 if status & 0x8000_0000 else 0
        if op == SYS_SEEK:
            handle, position = self._args(arg, 2)
            if handle == FEATURES_HANDLE:
                self._features_pos = position
                return 0
            return -1           # the console is not seekable
        if op == SYS_FLEN:
            if self._args(arg, 1)[0] == FEATURES_HANDLE:
                return len(FEATURES_DATA)
            return -1           # the console has no length
        if op in (SYS_REMOVE, SYS_RENAME):
            return -1
        if op == SYS_ERRNO:
            return 0
        if op == SYS_CLOCK:
            # Centiseconds since firmware started, from the virtual clock.
            return self._centiseconds()
        if op == SYS_ELAPSED:
            # 64-bit tick count into the two words at `arg`.
            ticks = self.emulator.cycles
            self.emulator.uc.mem_write(
                arg, (ticks & 0xFFFF_FFFF).to_bytes(4, "little")
                + ((ticks >> 32) & 0xFFFF_FFFF).to_bytes(4, "little")
            )
            return 0
        if op == SYS_TICKFREQ:
            return self.emulator.machine.hclk
        if op == SYS_TIME:
            # Seconds since the epoch. Deliberately *not* the host clock: a
            # run that reports a different time every execution is a run whose
            # firmware can behave differently every execution, which is the
            # opposite of what this emulator is for.
            return self._centiseconds() // 100
        if op == SYS_HEAPINFO:
            # Firmware asks where its heap and stack are. Answering with zeros
            # tells newlib "you decide", which is what a linker script has
            # already done via _end and the initial SP.
            block = self._args(arg, 1)[0]
            self.emulator.uc.mem_write(block, b"\x00" * 16)
            return 0
        if op == SYS_GET_CMDLINE:
            block, size = self._args(arg, 2)
            if size >= 1:
                self.emulator.uc.mem_write(block, b"\x00")
            self.emulator.uc.mem_write(arg + 4, (0).to_bytes(4, "little"))
            return 0
        if op in (SYS_EXIT, SYS_EXIT_EXTENDED):
            return self._exit(op, arg)

        log.warning("unimplemented semihosting call 0x%02x (%s)",
                    op, OP_NAMES.get(op, "unknown"))
        return -1

    def _centiseconds(self) -> int:
        hclk = self.emulator.machine.hclk or 72_000_000
        return int(self.emulator.cycles * 100 / hclk)

    def _exit(self, op: int, arg: int) -> None:
        """``exit()``. Ends the run and records the status.

        The argument shape differs between the two calls: SYS_EXIT passes the
        reason directly in r1 on 32-bit targets, while SYS_EXIT_EXTENDED
        always points at a two-word block of (reason, subcode).
        """
        from .emulator import StopReason

        self.exit_extended = op == SYS_EXIT_EXTENDED
        if op == SYS_EXIT_EXTENDED:
            reason, code = self._args(arg, 2)
        else:
            reason, code = arg, 0
            if reason == ADP_STOPPED_APPLICATION_EXIT:
                # Some toolchains still pass the code in a block; a plain
                # `exit(n)` on 32-bit Thumb puts the reason in r1 and nothing
                # else, so 0 is the right answer when there is no block.
                code = 0

        if reason != ADP_STOPPED_APPLICATION_EXIT and code == 0:
            # Any other reason is a failure -- ADP_Stopped_RunTimeError is what
            # abort(), a failed assert and an older newlib's `_exit(n != 0)`
            # send, and it carries no status. Reporting 0 for it let a self-test
            # that aborted exit the CLI with success.
            code = 1
        self.exit_code = code
        if reason == ADP_STOPPED_APPLICATION_EXIT:
            log.info("firmware exited via semihosting with code %d", code)
        else:
            log.warning(
                "firmware stopped via semihosting: reason 0x%x, code %d",
                reason, code,
            )
        self.flush()
        self.emulator.request_stop(StopReason.SEMIHOSTING_EXIT)
        return None
