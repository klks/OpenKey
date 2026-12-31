# SPDX-License-Identifier: GPL-3.0-or-later
"""GDB remote serial protocol server.

Lets you attach ``arm-none-eabi-gdb`` (or anything speaking RSP -- Ghidra's
debugger, IDA, VS Code) to a running emulation::

    stm32emu run board.yaml --gdb 3333
    arm-none-eabi-gdb firmware.elf -ex 'target remote :3333'

Everything runs on the emulator's own thread. While the target is running the
socket is polled from the emulation pump so a Ctrl-C in GDB is noticed; while
halted, the server blocks in a command loop until a continue or step arrives.
That avoids sharing Unicorn state across threads, which it does not like.
"""

from __future__ import annotations

import logging
import select
import socket
from typing import TYPE_CHECKING

from unicorn import UcError
from unicorn import arm_const as ac

if TYPE_CHECKING:
    from .emulator import Emulator

log = logging.getLogger(__name__)

#: Register order in the 'g' packet, matching the target description below.
REGISTERS = [
    ("r0", ac.UC_ARM_REG_R0), ("r1", ac.UC_ARM_REG_R1),
    ("r2", ac.UC_ARM_REG_R2), ("r3", ac.UC_ARM_REG_R3),
    ("r4", ac.UC_ARM_REG_R4), ("r5", ac.UC_ARM_REG_R5),
    ("r6", ac.UC_ARM_REG_R6), ("r7", ac.UC_ARM_REG_R7),
    ("r8", ac.UC_ARM_REG_R8), ("r9", ac.UC_ARM_REG_R9),
    ("r10", ac.UC_ARM_REG_R10), ("r11", ac.UC_ARM_REG_R11),
    ("r12", ac.UC_ARM_REG_R12), ("sp", ac.UC_ARM_REG_SP),
    ("lr", ac.UC_ARM_REG_LR), ("pc", ac.UC_ARM_REG_PC),
    ("xpsr", ac.UC_ARM_REG_XPSR),
]

TARGET_XML = """<?xml version="1.0"?>
<!DOCTYPE target SYSTEM "gdb-target.dtd">
<target>
  <architecture>arm</architecture>
  <feature name="org.gnu.gdb.arm.m-profile">
    <reg name="r0" bitsize="32" regnum="0"/>
    <reg name="r1" bitsize="32"/>
    <reg name="r2" bitsize="32"/>
    <reg name="r3" bitsize="32"/>
    <reg name="r4" bitsize="32"/>
    <reg name="r5" bitsize="32"/>
    <reg name="r6" bitsize="32"/>
    <reg name="r7" bitsize="32"/>
    <reg name="r8" bitsize="32"/>
    <reg name="r9" bitsize="32"/>
    <reg name="r10" bitsize="32"/>
    <reg name="r11" bitsize="32"/>
    <reg name="r12" bitsize="32"/>
    <reg name="sp" bitsize="32" type="data_ptr"/>
    <reg name="lr" bitsize="32"/>
    <reg name="pc" bitsize="32" type="code_ptr"/>
    <reg name="xpsr" bitsize="32" regnum="16"/>
  </feature>
</target>
"""

#: The floating-point registers, for a core with an FPU. GDB's
#: org.gnu.gdb.arm.vfp feature wants the doubles and FPSCR, and derives s0-s31
#: from them -- Unicorn's D registers alias the S pairs the same way.
FP_REGISTERS = [(f"d{i}", getattr(ac, f"UC_ARM_REG_D{i}")) for i in range(16)]
FP_REGISTERS.append(("fpscr", ac.UC_ARM_REG_FPSCR))

_VFP_FEATURE = (
    '  <feature name="org.gnu.gdb.arm.vfp">\n'
    + "".join(
        f'    <reg name="d{i}" bitsize="64" type="ieee_double"'
        + (f' regnum="{len(REGISTERS)}"' if i == 0 else "") + "/>\n"
        for i in range(16)
    )
    + '    <reg name="fpscr" bitsize="32" type="int" group="float"/>\n'
    "  </feature>\n"
)

#: The description for a core with an FPU: the m-profile registers, then VFP.
TARGET_XML_FPU = TARGET_XML.replace("</target>", _VFP_FEATURE + "</target>")

SIGTRAP = 5
SIGINT = 2

#: How often to poll the socket while running, in virtual cycles.
POLL_INTERVAL = 100_000


class GdbServer:
    """An RSP server bound to one emulator."""

    def __init__(self, emulator: "Emulator", port: int, host: str = "127.0.0.1"):
        self.emulator = emulator
        self.uc = emulator.uc
        self.port = port
        self.host = host
        self.sock: socket.socket | None = None
        self.conn: socket.socket | None = None
        self.buffer = bytearray()
        self.attached = False
        self.no_ack_mode = False
        self.detached = False
        self.last_signal = SIGTRAP
        self._last_poll = 0
        # The register file GDB sees: s0-s31/fpscr only exist on an M4F, and
        # GDB could not show them at all before -- the description had no
        # VFP feature, even though snapshots already captured the registers.
        config = getattr(emulator, "config", None)
        self.fpu = bool(config is not None and config.cpu.fpu)
        self.registers = [(name, reg, 4) for name, reg in REGISTERS]
        if self.fpu:
            self.registers += [(name, reg, 4 if name == "fpscr" else 8)
                               for name, reg in FP_REGISTERS]
        self.target_xml = TARGET_XML_FPU if self.fpu else TARGET_XML
        #: Original bytes replaced by breakpoints is unnecessary -- we use the
        #: emulator's address set rather than patching memory.
        self._listen()

    # -- connection ---------------------------------------------------------

    def _listen(self) -> None:
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind((self.host, self.port))
        self.sock.listen(1)
        log.info("GDB server listening on %s:%d", self.host, self.port)

    def wait_for_connection(self) -> None:
        assert self.sock is not None
        log.info("waiting for GDB to connect (target remote %s:%d)", self.host, self.port)
        self.conn, addr = self.sock.accept()
        self.conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.attached = True
        # A new session starts clean. Without this, a debugger that attaches
        # after an earlier one dropped is orphaned immediately: `detached` is
        # still set from the old session, and the run loop reacts to it by
        # clearing `emulator.gdb` -- so the freshly connected GDB is talking to
        # a stub the emulator no longer polls. Stale buffered bytes and no-ack
        # mode belong to the old session too.
        self.detached = False
        self.no_ack_mode = False
        self.buffer.clear()
        self.last_signal = SIGTRAP
        log.info("GDB connected from %s:%d", *addr)
        # Nothing to install: breakpoints get ranged hooks through
        # set_breakpoint, and stepping arms the global hook itself. Enabling
        # the 43x per-instruction hook here made every attached session run
        # at single-step speed -- and nothing ever took it out again.

    def _end_session(self) -> None:
        """The debugger has gone, by `D`, `k` or a dropped connection.

        The server stays (it is what accepts the next debugger); what the
        session cost is handed back, so a board a debugger has visited once
        does not run 43x slower for the rest of its life.
        """
        self.attached = False
        self.detached = True
        if self.conn is not None:
            try:
                self.conn.close()
            except OSError:
                pass
            self.conn = None
        self.emulator.single_step = False
        self.emulator.disable_code_hook()

    def accept_if_pending(self) -> None:
        """Non-blocking accept, so --gdb can be used without --gdb-wait."""
        if self.attached or self.sock is None:
            return
        ready, _, _ = select.select([self.sock], [], [], 0)
        if ready:
            self.wait_for_connection()

    def close(self) -> None:
        for s in (self.conn, self.sock):
            if s is not None:
                try:
                    s.close()
                except OSError:
                    pass
        self.conn = self.sock = None
        self.attached = False

    # -- packet framing -----------------------------------------------------

    @staticmethod
    def _checksum(data: bytes) -> int:
        return sum(data) & 0xFF

    def _send_raw(self, data: bytes) -> None:
        if self.conn is None:
            return
        try:
            self.conn.sendall(data)
        except OSError as exc:
            log.debug("GDB send failed: %s", exc)
            self._end_session()

    def send_packet(self, payload: str) -> None:
        body = payload.encode("ascii", errors="replace")
        packet = b"$" + body + b"#" + f"{self._checksum(body):02x}".encode()
        log.log(5, "gdb -> %s", payload[:120])
        self._send_raw(packet)

    def _recv_into_buffer(self, timeout: float | None) -> bool:
        if self.conn is None:
            return False
        ready, _, _ = select.select([self.conn], [], [], timeout)
        if not ready:
            return False
        try:
            chunk = self.conn.recv(4096)
        except OSError:
            chunk = b""
        if not chunk:
            log.info("GDB disconnected")
            self._end_session()
            return False
        self.buffer.extend(chunk)
        return True

    def _next_packet(self) -> str | None:
        """Pull one complete packet out of the buffer, or None."""
        while self.buffer:
            if self.buffer[0] == 0x03:  # Ctrl-C
                self.buffer.pop(0)
                return "\x03"
            if self.buffer[0] in (ord("+"), ord("-")):
                self.buffer.pop(0)
                continue
            if self.buffer[0] != ord("$"):
                self.buffer.pop(0)
                continue
            end = self.buffer.find(b"#")
            if end < 0 or len(self.buffer) < end + 3:
                return None
            body = bytes(self.buffer[1:end])
            self.buffer = self.buffer[end + 3 :]
            if not self.no_ack_mode:
                self._send_raw(b"+")
            return body.decode("ascii", errors="replace")
        return None

    # -- polling / halting --------------------------------------------------

    def poll(self) -> None:
        """Called from the emulation pump: notice Ctrl-C and new connections."""
        cycles = self.emulator.cycles
        if cycles - self._last_poll < POLL_INTERVAL:
            return
        self._last_poll = cycles

        if not self.attached:
            self.accept_if_pending()
            return
        if self._recv_into_buffer(0):
            packet = self._next_packet()
            if packet == "\x03":
                log.info("GDB requested an interrupt")
                self.last_signal = SIGINT
                from .emulator import StopReason

                self.emulator.request_stop(StopReason.GDB)
            elif packet is not None:
                self.handle(packet)

    def report_stop(self) -> None:
        """Tell GDB why we stopped.

        A plain ``S`` reply says only "stopped"; a watchpoint has to come back
        as a ``T`` reply naming the address, or GDB reports the halt without
        knowing which watchpoint caused it and refuses to print the old and
        new values -- which is the entire reason to set one.
        """
        watch = self.emulator.last_watchpoint
        if watch is not None:
            address, tag, _value = watch
            self.emulator.last_watchpoint = None
            self.send_packet(f"T{SIGTRAP:02x}{tag}:{address:x};")
            return
        self.send_packet(f"S{self.last_signal:02x}")

    def serve_while_halted(self) -> bool:
        """Block serving commands until GDB resumes us.

        Returns True to continue emulation, False to end the run.

        **Only an explicit ``k`` ends the run.** Losing the connection does
        not: the caller stops the emulator on False, which ends the process,
        and with it any chance of reattaching -- `accept_if_pending` is driven
        from the pump, so a stopped board can never accept a new debugger.
        Dropping the connection therefore behaves exactly like ``D``, which
        the run loop already handles by clearing `emulator.gdb` and carrying
        on free-running.

        This used to depend on *how* the connection died: a failed send left
        `attached` false without setting `detached` and so continued, while a
        failed receive set both and stopped. That asymmetry was accidental.
        """
        if not self.attached:
            return True
        self.report_stop()
        while self.attached:
            packet = self._next_packet()
            if packet is None:
                if not self._recv_into_buffer(None):
                    break
                continue
            action = self.handle(packet)
            if action in ("resume", "detach"):
                return True
            if action == "kill":
                return False
        return True

    # -- command dispatch ---------------------------------------------------

    def handle(self, packet: str) -> str | None:
        log.log(5, "gdb <- %s", packet[:120])
        if not packet:
            self.send_packet("")
            return None

        cmd, args = packet[0], packet[1:]

        if packet == "\x03":
            self.last_signal = SIGINT
            return None
        if cmd == "?":
            self.send_packet(f"S{self.last_signal:02x}")
        elif cmd == "g":
            self.send_packet(self._read_registers())
        elif cmd == "G":
            self._write_registers(args)
            self.send_packet("OK")
        elif cmd == "p":
            try:
                self.send_packet(self._read_register(int(args, 16)))
            except ValueError:
                self.send_packet("E22")
        elif cmd == "P":
            # A malformed request is answered, not raised: an exception here
            # escapes serve_while_halted and ends the run.
            reg, _, value = args.partition("=")
            try:
                self._write_register(int(reg, 16), value)
            except ValueError:
                self.send_packet("E22")
            else:
                self.send_packet("OK")
        elif cmd == "m":
            self.send_packet(self._read_memory(args))
        elif cmd == "M":
            self.send_packet(self._write_memory(args))
        elif cmd == "X":
            # Binary memory write; we advertise no support to keep GDB on M.
            self.send_packet("")
        elif cmd in ("c", "C"):
            return self._resume(step=False)
        elif cmd in ("s", "S"):
            return self._resume(step=True)
        elif cmd == "Z":
            self.send_packet(self._set_breakpoint(args, True))
        elif cmd == "z":
            self.send_packet(self._set_breakpoint(args, False))
        elif cmd == "q":
            self._handle_query(args)
        elif cmd == "Q":
            self._handle_set(args)
        elif cmd == "v":
            return self._handle_v(args)
        elif cmd == "H":
            self.send_packet("OK")  # thread selection: single-threaded
        elif cmd == "D":
            self.send_packet("OK")
            self._end_session()
            return "detach"
        elif cmd == "k":
            self._end_session()
            return "kill"
        else:
            self.send_packet("")
        return None

    def _resume(self, step: bool) -> str:
        self.last_signal = SIGTRAP
        # Setting single_step arms the per-instruction hook itself; a
        # continue hands it back, since breakpoints do not need it.
        self.emulator.single_step = step
        if not step:
            self.emulator.disable_code_hook()
        return "resume"

    # -- registers ----------------------------------------------------------

    @staticmethod
    def _hex_le(value: int, size: int = 4) -> str:
        return (value & ((1 << (8 * size)) - 1)).to_bytes(size, "little").hex()

    def _read_registers(self) -> str:
        return "".join(self._hex_le(self.uc.reg_read(reg), size)
                       for _, reg, size in self.registers)

    def _write_registers(self, data: str) -> None:
        pos = 0
        for _, reg, size in self.registers:
            chunk = data[pos : pos + 2 * size]
            if len(chunk) < 2 * size:
                break
            self.uc.reg_write(reg, int.from_bytes(bytes.fromhex(chunk), "little"))
            pos += 2 * size

    def _read_register(self, index: int) -> str:
        if 0 <= index < len(self.registers):
            _, reg, size = self.registers[index]
            return self._hex_le(self.uc.reg_read(reg), size)
        return "x" * 8

    def _write_register(self, index: int, value: str) -> None:
        if 0 <= index < len(self.registers):
            _, reg, size = self.registers[index]
            if len(value) >= 2 * size:
                self.uc.reg_write(
                    reg, int.from_bytes(bytes.fromhex(value[:2 * size]), "little")
                )

    # -- memory -------------------------------------------------------------

    def _read_memory(self, args: str) -> str:
        try:
            addr_s, _, len_s = args.partition(",")
            addr, length = int(addr_s, 16), int(len_s, 16)
        except ValueError:
            return "E22"
        if length > 4096:
            length = 4096
        try:
            # Side-effect free over MMIO: an IDE's peripheral view re-reads
            # registers on every halt, and a real read pops FIFOs, clears
            # I2C's ADDR and latches the RTC.
            return self.emulator.system.peek_memory(addr, length).hex()
        except UcError:
            return "E14"

    def _write_memory(self, args: str) -> str:
        try:
            location, _, data = args.partition(":")
            addr_s, _, len_s = location.partition(",")
            addr, length = int(addr_s, 16), int(len_s, 16)
            payload = bytes.fromhex(data)[:length]
        except ValueError:
            return "E22"
        try:
            self.uc.mem_write(addr, payload)
        except UcError:
            return "E14"
        return "OK"

    # -- breakpoints --------------------------------------------------------

    #: Z-packet type -> the watchpoint kind the emulator understands. Types 0
    #: and 1 are execution breakpoints and handled separately.
    WATCH_KINDS = {"2": "write", "3": "read", "4": "access"}

    def _set_breakpoint(self, args: str, insert: bool) -> str:
        parts = args.split(",")
        if len(parts) < 2:
            return "E22"
        kind, addr_s = parts[0], parts[1]
        try:
            addr = int(addr_s, 16)
            length = int(parts[2], 16) if len(parts) > 2 else 4
        except ValueError:
            return "E22"

        watch_kind = self.WATCH_KINDS.get(kind)
        if watch_kind is not None:
            # `watch`, `rwatch` and `awatch`. GDB's "kind" field here is the
            # length in bytes, not an instruction width.
            if insert:
                self.emulator.set_watchpoint(addr, length, watch_kind)
            else:
                self.emulator.clear_watchpoint(addr, length, watch_kind)
            return "OK"

        if kind not in ("0", "1"):  # software / hardware execution breakpoint
            return ""
        # Through the emulator's own entry points, like every other front
        # end: they give the breakpoint a ranged hook (1.84x) rather than the
        # global one (43x), and flush the translation cache so a breakpoint on
        # code that has already run still fires.
        if insert:
            self.emulator.set_breakpoint(addr, quiet=True)
        else:
            self.emulator.clear_breakpoint(addr, quiet=True)
        return "OK"

    # -- queries ------------------------------------------------------------

    def _handle_query(self, args: str) -> None:
        if args.startswith("Supported"):
            self.send_packet("PacketSize=4000;qXfer:features:read+;QStartNoAckMode+")
        elif args.startswith("Xfer:features:read:"):
            self._handle_xfer(args[len("Xfer:features:read:") :])
        elif args == "Attached":
            self.send_packet("1")
        elif args in ("C", "fThreadInfo"):
            self.send_packet("m1" if args == "fThreadInfo" else "QC1")
        elif args == "sThreadInfo":
            self.send_packet("l")
        elif args.startswith("Rcmd,"):
            try:
                command = bytes.fromhex(args[5:]).decode("utf-8", "replace")
            except ValueError:
                self.send_packet("E22")
                return
            self._handle_monitor(command)
        elif args.startswith("Symbol"):
            self.send_packet("OK")
        else:
            self.send_packet("")

    def _handle_set(self, args: str) -> None:
        """Capital-Q packets: settings GDB pushes at the stub.

        These are a separate namespace from the lowercase-q queries, and
        forgetting that is not harmless. ``qSupported`` advertises
        ``QStartNoAckMode+``; without this branch the request fell through to
        the catch-all "unsupported" reply, and real GDB refuses the session
        outright with

            Protocol error: QStartNoAckMode (noack) conflicting enabled
            responses.

        Advertising a feature and then declining it is worse than never
        advertising it, and nothing in the test suite noticed because the
        tests only ever sent packets the stub already knew about.
        """
        if args.startswith("StartNoAckMode"):
            # Reply first, then stop acking: the OK itself is still part of
            # the acked exchange.
            self.send_packet("OK")
            self.no_ack_mode = True
            log.debug("GDB no-ack mode enabled")
            return
        self.send_packet("")

    def _handle_xfer(self, args: str) -> None:
        annex, _, rest = args.partition(":")
        try:
            offset_s, _, length_s = rest.partition(",")
            offset, length = int(offset_s, 16), int(length_s, 16)
        except ValueError:
            self.send_packet("E22")
            return
        if annex not in ("target.xml", ""):
            self.send_packet("E00")
            return
        data = self.target_xml.encode()
        chunk = data[offset : offset + length]
        prefix = "l" if offset + length >= len(data) else "m"
        self.send_packet(prefix + chunk.decode())

    def _handle_monitor(self, command: str) -> None:
        """`monitor <cmd>` from GDB. Handy for emulator-specific introspection."""
        emu = self.emulator
        command = command.strip()
        out = []
        if command in ("help", ""):
            out.append("available: regs, stats, reset, peripherals,")
            out.append("           profile [on|off|reset], coverage [reset],")
            out.append("           snapshot <file>, restore <file>")
        elif command.startswith("profile"):
            out.extend(self._monitor_profile(command[len("profile"):].strip()))
        elif command.startswith("coverage"):
            out.extend(self._monitor_coverage(command[len("coverage"):].strip()))
        elif command.startswith(("snapshot", "restore")):
            out.extend(self._monitor_snapshot(command))
        elif command == "regs":
            for name, reg in REGISTERS:
                out.append(f"{name:>5} = 0x{emu.uc.reg_read(reg):08x}")
        elif command == "stats":
            s = emu.stats
            out.append(f"instructions : {s.instructions:,}")
            out.append(f"blocks       : {s.blocks:,}")
            out.append(f"exceptions   : {s.exceptions_taken:,}")
            out.append(f"cycles       : {emu.cycles:,}")
        elif command == "reset":
            emu.reset()
            out.append("core reset")
        elif command == "peripherals":
            for p in emu.machine.bus:
                out.append(f"{p.name:<12} 0x{p.base:08x}+0x{p.size:<6x} {type(p).__name__}")
        else:
            out.append(f"unknown monitor command: {command}")
        text = "\n".join(out) + "\n"
        self.send_packet(text.encode().hex())

    def _monitor_profile(self, arg: str) -> list[str]:
        """``monitor profile [on|off|reset]``, else report.

        Toggleable from the debugger because profiling costs throughput: the
        usual move is to run to wherever the board went quiet, turn it on,
        continue for a moment, and look.
        """
        bus = self.emulator.machine.bus
        if arg == "on":
            bus.profiling = True
            return ["MMIO profiling on"]
        if arg == "off":
            bus.profiling = False
            return ["MMIO profiling off"]
        if arg == "reset":
            bus.profile_reset()
            return ["MMIO profile counters cleared"]
        limit = 20
        if arg.isdigit():
            limit = int(arg)
        return self.emulator.mmio_profile_report(limit)

    def _monitor_coverage(self, arg: str) -> list[str]:
        cov = self.emulator.coverage
        if cov is None:
            return ["coverage is not enabled (--coverage FILE)"]
        if arg == "reset":
            cov.reset()
            return ["coverage cleared"]
        return cov.report()

    def _monitor_snapshot(self, command: str) -> list[str]:
        verb, _, path = command.partition(" ")
        path = path.strip()
        if not path:
            return [f"usage: monitor {verb} <file>"]
        from .snapshot import restore_snapshot, save_snapshot

        try:
            if verb == "snapshot":
                save_snapshot(self.emulator, path)
                return [f"snapshot written to {path}"]
            restore_snapshot(self.emulator, path)
            return [f"restored from {path}"]
        except Exception as exc:
            return [f"{verb} failed: {exc}"]

    def _handle_v(self, args: str) -> str | None:
        if args.startswith("Cont?"):
            self.send_packet("vCont;c;C;s;S")
            return None
        if args.startswith("Cont"):
            action = args[len("Cont") :].lstrip(";")
            return self._resume(step=action.startswith(("s", "S")))
        self.send_packet("")
        return None
