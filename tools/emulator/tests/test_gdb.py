# SPDX-License-Identifier: GPL-3.0-or-later
"""GDB remote serial protocol server.

Drives the stub with a raw socket speaking RSP, which is what GDB itself does.
The emulator runs on the test's own thread, so each exchange is: put the target
in a halted state, serve one command, inspect the reply.
"""

from __future__ import annotations

import socket
import threading

import pytest

from stm32emu.emulator import StopReason
from stm32emu.gdbserver import REGISTERS, GdbServer


def checksum(payload: bytes) -> int:
    return sum(payload) & 0xFF


def pack(payload: str) -> bytes:
    body = payload.encode()
    return b"$" + body + b"#" + f"{checksum(body):02x}".encode()


class Client:
    """Minimal RSP client."""

    def __init__(self, port: int):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.buffer = bytearray()

    def send(self, payload: str) -> None:
        self.sock.sendall(pack(payload))

    def recv_packet(self) -> str:
        while True:
            packet = self._take()
            if packet is not None:
                return packet
            chunk = self.sock.recv(4096)
            if not chunk:
                raise AssertionError("gdb server closed the connection")
            self.buffer.extend(chunk)

    def _take(self) -> str | None:
        while self.buffer and self.buffer[0] in (ord("+"), ord("-")):
            self.buffer.pop(0)
        if not self.buffer or self.buffer[0] != ord("$"):
            return None
        end = self.buffer.find(b"#")
        if end < 0 or len(self.buffer) < end + 3:
            return None
        body = bytes(self.buffer[1:end])
        self.buffer = self.buffer[end + 3 :]
        return body.decode()

    def request(self, payload: str) -> str:
        self.send(payload)
        return self.recv_packet()

    def close(self) -> None:
        self.sock.close()


@pytest.fixture
def gdb_session(make_target, unused_port):
    """A halted target with a connected RSP client."""
    target = make_target(
        source="""
            movs r0, #1
            movs r1, #2
            movs r2, #3
            movs r3, #4
            b .
        """
    )
    target.reset()
    server = GdbServer(target.emulator, unused_port)
    target.emulator.gdb = server

    client_box: dict[str, Client] = {}

    def connect():
        client_box["client"] = Client(unused_port)

    thread = threading.Thread(target=connect)
    thread.start()
    server.wait_for_connection()
    thread.join()

    client = client_box["client"]
    yield target, server, client
    client.close()
    server.close()


@pytest.fixture
def unused_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def serve_one(server: GdbServer) -> None:
    """Read and dispatch exactly one packet."""
    server._recv_into_buffer(2.0)
    packet = server._next_packet()
    assert packet is not None, "expected a packet from the client"
    server.handle(packet)


class TestProtocol:
    def test_supported_advertises_features(self, gdb_session):
        _, server, client = gdb_session
        client.send("qSupported:multiprocess+")
        serve_one(server)
        reply = client.recv_packet()
        assert "PacketSize=" in reply
        assert "qXfer:features:read+" in reply

    def test_halt_reason(self, gdb_session):
        _, server, client = gdb_session
        client.send("?")
        serve_one(server)
        assert client.recv_packet().startswith("S")

    def test_target_description_is_valid_xml(self, gdb_session):
        _, server, client = gdb_session
        client.send("qXfer:features:read:target.xml:0,1000")
        serve_one(server)
        reply = client.recv_packet()
        assert reply[0] in "lm"
        xml = reply[1:]
        assert "org.gnu.gdb.arm.m-profile" in xml
        import xml.etree.ElementTree as ET

        root = ET.fromstring(xml)
        regs = [r.get("name") for r in root.iter("reg")]
        assert regs == [name for name, _ in REGISTERS]

    def test_read_all_registers(self, gdb_session):
        target, server, client = gdb_session
        target.set_reg("r0", 0x1234_5678)
        client.send("g")
        serve_one(server)
        reply = client.recv_packet()
        assert len(reply) == len(REGISTERS) * 8
        # Little-endian hex, first register is r0.
        assert reply[:8] == "78563412"

    def test_write_single_register(self, gdb_session):
        target, server, client = gdb_session
        client.send("P0=efbeadde")            # r0 = 0xDEADBEEF
        serve_one(server)
        assert client.recv_packet() == "OK"
        assert target.reg("r0") == 0xDEAD_BEEF

    def test_read_single_register(self, gdb_session):
        target, server, client = gdb_session
        target.set_reg("r2", 0xAABB_CCDD)
        client.send("p2")
        serve_one(server)
        assert client.recv_packet() == "ddccbbaa"

    def test_read_memory(self, gdb_session):
        target, server, client = gdb_session
        target.write(0x2000_0000, b"\x01\x02\x03\x04")
        client.send("m20000000,4")
        serve_one(server)
        assert client.recv_packet() == "01020304"

    def test_write_memory(self, gdb_session):
        target, server, client = gdb_session
        client.send("M20000010,4:aabbccdd")
        serve_one(server)
        assert client.recv_packet() == "OK"
        assert target.read(0x2000_0010, 4) == b"\xaa\xbb\xcc\xdd"

    def test_unreadable_memory_returns_an_error(self, gdb_session):
        _, server, client = gdb_session
        # Must be outside every mapped region *and* every MMIO window, or the
        # peripheral bus would answer it with zeroes.
        client.send("mff000000,4")
        serve_one(server)
        assert client.recv_packet().startswith("E")

    def test_unknown_packet_gets_an_empty_reply(self, gdb_session):
        _, server, client = gdb_session
        client.send("vFlashErase:0,1000")
        serve_one(server)
        assert client.recv_packet() == ""

    def test_vcont_is_advertised(self, gdb_session):
        _, server, client = gdb_session
        client.send("vCont?")
        serve_one(server)
        assert "c" in client.recv_packet()


class TestBreakpoints:
    def test_setting_a_breakpoint_registers_it(self, gdb_session):
        target, server, client = gdb_session
        client.send("Z0,8000400,2")
        serve_one(server)
        assert client.recv_packet() == "OK"
        assert 0x0800_0400 in target.emulator.breakpoints
        # Through set_breakpoint: a RANGED hook, never the 43x global one.
        assert set(target.emulator._bp_hooks) == {0x0800_0400}
        assert target.emulator._code_hook is None

    def test_clearing_a_breakpoint(self, gdb_session):
        target, server, client = gdb_session
        client.send("Z0,8000402,2")
        serve_one(server)
        client.recv_packet()
        client.send("z0,8000402,2")
        serve_one(server)
        assert client.recv_packet() == "OK"
        assert 0x0800_0402 not in target.emulator.breakpoints

    def test_write_watchpoint_is_registered(self, gdb_session):
        target, server, client = gdb_session
        client.send("Z2,20000000,4")           # GDB's `watch`
        serve_one(server)
        assert client.recv_packet() == "OK"
        assert (0x2000_0000, 4, "write") in target.emulator.watchpoints

    def test_read_and_access_watchpoints_are_distinguished(self, gdb_session):
        """rwatch and awatch must not collapse into the same watchpoint.

        They are separate entries because the stop reply has to name the kind
        GDB asked for -- an `awatch` reported as `watch:` is not matched
        against the watchpoint that caused it.
        """
        target, server, client = gdb_session
        for packet in ("Z3,20000100,4", "Z4,20000200,2"):
            client.send(packet)
            serve_one(server)
            assert client.recv_packet() == "OK"
        assert (0x2000_0100, 4, "read") in target.emulator.watchpoints
        assert (0x2000_0200, 2, "access") in target.emulator.watchpoints

    def test_clearing_a_watchpoint(self, gdb_session):
        target, server, client = gdb_session
        client.send("Z2,20000300,4")
        serve_one(server)
        client.recv_packet()
        client.send("z2,20000300,4")
        serve_one(server)
        assert client.recv_packet() == "OK"
        assert (0x2000_0300, 4, "write") not in target.emulator.watchpoints

    def test_unknown_breakpoint_type_is_still_declined(self, gdb_session):
        _, server, client = gdb_session
        client.send("Z9,20000000,4")
        serve_one(server)
        assert client.recv_packet() == ""


    def test_execution_halts_at_a_breakpoint(self, make_target, unused_port):
        """Full loop: set a breakpoint, continue, confirm the PC stops there."""
        target = make_target(
            source="""
                movs r0, #1
                movs r0, #2
                movs r0, #3
                movs r0, #4
                b .
            """
        )
        target.reset()
        emulator = target.emulator
        emulator.breakpoints.add(0x0800_0404)   # the third instruction
        emulator.enable_code_hook()
        emulator.options.max_instructions = 10_000
        stats = emulator.run()
        assert stats.stop_reason == StopReason.GDB
        assert target.reg("pc") == 0x0800_0404
        assert target.reg("r0") == 2, "stopped before executing the breakpointed insn"


class TestFoundByRealGdb:
    """Three bugs a real `arm-none-eabi-gdb` found that this suite did not.

    Worth keeping together, because they share a cause: every test here used
    to drive the stub with packets it already knew about, from a target with
    no interrupts, over a connection that behaved perfectly. Real GDB does
    none of those things.
    """

    def test_start_no_ack_mode_is_honoured(self, gdb_session):
        """`qSupported` advertises it, so declining it is a protocol error.

        Real GDB refuses the session outright: "Protocol error:
        QStartNoAckMode (noack) conflicting enabled responses." The dispatch
        only handled lowercase `q`, and this is a capital-Q packet.
        """
        _, server, client = gdb_session
        client.send("qSupported:multiprocess+")
        serve_one(server)
        assert "QStartNoAckMode+" in client.recv_packet(), "advertised"

        client.send("QStartNoAckMode")
        serve_one(server)
        assert client.recv_packet() == "OK", "and honoured"
        assert server.no_ack_mode is True

    def test_no_acks_are_sent_once_negotiated(self, gdb_session):
        _, server, client = gdb_session
        server.no_ack_mode = True
        server.buffer.extend(pack("?"))
        server._next_packet()
        client.sock.settimeout(0.3)
        with pytest.raises(socket.timeout):
            client.sock.recv(16)          # an ack would arrive here

    def test_an_unknown_capital_q_is_still_declined(self, gdb_session):
        _, server, client = gdb_session
        client.send("QNonStop:1")
        serve_one(server)
        assert client.recv_packet() == ""

    def test_reattaching_resets_the_session(self, make_target, unused_port):
        """A debugger attaching after an earlier one dropped was orphaned:
        `detached` stayed set, and the run loop reacts to that by clearing
        `emulator.gdb` -- so the new GDB talked to a stub nobody polled."""
        target = make_target()
        target.reset()
        server = GdbServer(target.emulator, unused_port)
        try:
            first = Client(unused_port)
            server.wait_for_connection()
            first.close()
            server._recv_into_buffer(1.0)         # notice the drop
            assert server.detached is True

            second = Client(unused_port)
            server.accept_if_pending()
            assert server.attached is True
            assert server.detached is False, "the new session starts clean"
            assert server.no_ack_mode is False
            assert not server.buffer, "stale bytes from the old session"
            second.close()
        finally:
            server.close()


class TestDetachWhileHalted:
    """Through the RUN LOOP, not by calling accept_if_pending by hand -- the
    earlier reattach test did the latter, which is exactly why it missed that
    the loop cleared `emulator.gdb` on a detach from a halt, after which
    nothing polled the listening socket and a second debugger hung."""

    def test_a_second_debugger_can_attach(self, make_target, unused_port):
        target = make_target(source="b .")
        target.reset()
        server = GdbServer(target.emulator, unused_port)
        target.emulator.gdb = server
        seen: dict[str, str] = {}

        def debuggers():
            first = Client(unused_port)
            first.sock.sendall(b"\x03")
            seen["first_stop"] = first.recv_packet()
            seen["detach"] = first.request("D")
            first.close()
            second = Client(unused_port)
            second.sock.sendall(b"\x03")
            seen["second_stop"] = second.recv_packet()
            second.send("k")
            second.close()

        thread = threading.Thread(target=debuggers, daemon=True)
        thread.start()
        server.wait_for_connection()
        try:
            stats = target.run(max_instructions=0, timeout=20)
        finally:
            thread.join(5)
            server.close()
        assert seen.get("first_stop", "").startswith("S")
        assert seen.get("detach") == "OK"
        assert seen.get("second_stop", "").startswith("S"), (
            "the second debugger was never served")
        assert stats.stop_reason == StopReason.GDB
        assert target.emulator._code_hook is None, "the session's hook was not handed back"

    def test_a_continue_hands_back_the_step_hook(self, gdb_session):
        target, server, client = gdb_session
        client.send("s")
        serve_one(server)
        assert target.emulator._code_hook is not None, "stepping needs it"
        target.emulator.single_step = False     # as _on_instruction does
        client.send("c")
        serve_one(server)
        assert target.emulator._code_hook is None


class TestPacketFraming:
    """The layer under the commands.

    Everything else in this file assumes a well-formed exchange, so the code
    that turns a byte stream into packets is only ever exercised on its happy
    path. GDB does not restrict itself to that: it acks, it interrupts with a
    bare 0x03, and TCP splits packets wherever it likes.
    """

    def test_acks_are_skipped(self, gdb_session):
        _, server, _ = gdb_session
        server.buffer.extend(b"++-" + pack("?"))
        assert server._next_packet() == "?"

    def test_a_split_packet_waits_for_the_rest(self, gdb_session):
        """TCP can deliver half a packet; returning it early would corrupt it."""
        _, server, _ = gdb_session
        whole = pack("m20000000,4")
        server.buffer.extend(whole[:6])
        assert server._next_packet() is None
        server.buffer.extend(whole[6:])
        assert server._next_packet() == "m20000000,4"

    def test_a_bare_ctrl_c_is_a_packet(self, gdb_session):
        _, server, _ = gdb_session
        server.buffer.extend(b"\x03")
        assert server._next_packet() == "\x03"

    def test_leading_junk_is_discarded(self, gdb_session):
        _, server, _ = gdb_session
        server.buffer.extend(b"xyz" + pack("?"))
        assert server._next_packet() == "?"

    def test_two_packets_in_one_read(self, gdb_session):
        _, server, _ = gdb_session
        server.buffer.extend(pack("?") + pack("g"))
        assert server._next_packet() == "?"
        assert server._next_packet() == "g"

    def test_checksums_are_correct(self, gdb_session):
        """A wrong checksum makes GDB retry forever, which looks like a hang."""
        _, server, client = gdb_session
        server.send_packet("OK")
        raw = client.sock.recv(64)
        body = raw[1:raw.index(b"#")]
        assert int(raw[raw.index(b"#") + 1:raw.index(b"#") + 3], 16) == checksum(body)


class TestStopReplies:
    """What the stub tells GDB about *why* it stopped."""

    def test_a_plain_stop_is_an_s_reply(self, gdb_session):
        _, server, client = gdb_session
        server.report_stop()
        assert client.recv_packet() == "S05"

    def test_a_watchpoint_stop_names_the_address(self, gdb_session):
        """Without the T reply GDB knows it halted but not which watchpoint
        fired, so it cannot print the old and new values."""
        target, server, client = gdb_session
        target.emulator.last_watchpoint = (0x2000_0100, "watch", 0x11)
        server.report_stop()
        assert client.recv_packet() == "T05watch:20000100;"

    @pytest.mark.parametrize("tag", ["watch", "rwatch", "awatch"])
    def test_each_watchpoint_kind_reports_its_own_tag(self, gdb_session, tag):
        target, server, client = gdb_session
        target.emulator.last_watchpoint = (0x2000_0200, tag, 0)
        server.report_stop()
        assert client.recv_packet() == f"T05{tag}:20000200;"

    def test_the_watchpoint_is_reported_once(self, gdb_session):
        """It is consumed, or every later stop would blame the same one."""
        target, server, client = gdb_session
        target.emulator.last_watchpoint = (0x2000_0300, "watch", 0)
        server.report_stop()
        client.recv_packet()
        assert target.emulator.last_watchpoint is None
        server.report_stop()
        assert client.recv_packet() == "S05"


class TestHaltLoop:
    """`serve_while_halted` blocks until GDB resumes, which is what keeps
    Unicorn single-threaded. Its return value decides whether the run loop
    continues or the session is over."""

    def test_continue_resumes(self, gdb_session):
        _, server, client = gdb_session
        client.send("c")
        assert server.serve_while_halted() is True
        assert client.recv_packet() == "S05"      # the stop report it sent first

    def test_step_resumes_and_arms_single_step(self, gdb_session):
        target, server, client = gdb_session
        client.send("s")
        assert server.serve_while_halted() is True
        assert target.emulator.single_step is True

    def test_kill_ends_the_session(self, gdb_session):
        _, server, client = gdb_session
        client.send("k")
        assert server.serve_while_halted() is False

    def test_detach_lets_the_run_continue(self, gdb_session):
        _, server, client = gdb_session
        client.send("D")
        assert server.serve_while_halted() is True
        assert server.detached is True

    def test_a_dropped_connection_lets_the_run_continue(self, gdb_session):
        """A debugger going away must not take the board with it.

        Returning False ends the run, which ends the process, which makes
        reattaching impossible -- the accept path is driven from the pump, so
        a stopped board can never take a new connection. So a dropped socket
        behaves like an explicit detach.
        """
        _, server, client = gdb_session
        client.close()
        assert server.serve_while_halted() is True
        assert server.detached is True
        assert server.attached is False

    def test_only_kill_ends_the_run(self, gdb_session):
        """The one case that legitimately stops emulation."""
        _, server, client = gdb_session
        client.send("k")
        assert server.serve_while_halted() is False

    def test_it_returns_immediately_when_nothing_is_attached(self, gdb_session):
        _, server, _ = gdb_session
        server.attached = False
        assert server.serve_while_halted() is True


class TestPolling:
    """`poll()` runs from the emulation pump while the target is free-running."""

    def test_polling_is_rate_limited(self, gdb_session):
        """It runs from the pump, so checking the socket every time would put
        a syscall in the hot path."""
        from stm32emu.gdbserver import POLL_INTERVAL

        _, server, client = gdb_session
        server._last_poll = 0
        server.emulator.cycles = POLL_INTERVAL // 2
        client.send("?")
        server.poll()
        assert server._last_poll == 0             # too soon; nothing read

        server.emulator.cycles = POLL_INTERVAL + 1
        server.poll()
        assert server._last_poll == POLL_INTERVAL + 1

    def test_ctrl_c_stops_the_target(self, gdb_session):
        """The whole point of polling: a running target must notice Ctrl-C."""
        from stm32emu.emulator import StopReason
        from stm32emu.gdbserver import POLL_INTERVAL, SIGINT

        target, server, client = gdb_session
        client.sock.sendall(b"\x03")
        server._last_poll = 0
        server.emulator.cycles = POLL_INTERVAL + 1
        server.poll()
        assert server.last_signal == SIGINT
        assert target.emulator._stop_requested == StopReason.GDB


class TestDeferredAttach:
    """`--gdb-no-wait`: start running, attach whenever.

    The accept is non-blocking and driven from the pump, which is what lets a
    board boot at full speed and still take a debugger later.
    """

    def test_nothing_pending_is_a_no_op(self, make_target, unused_port):
        target = make_target()
        server = GdbServer(target.emulator, unused_port)
        try:
            server.accept_if_pending()
            assert server.attached is False
        finally:
            server.close()

    def test_a_waiting_client_is_accepted(self, make_target, unused_port):
        target = make_target()
        target.reset()
        server = GdbServer(target.emulator, unused_port)
        client = None
        try:
            client = Client(unused_port)
            # Give the connection a moment to land in the accept queue.
            for _ in range(50):
                server.accept_if_pending()
                if server.attached:
                    break
            assert server.attached is True
            # Attaching costs nothing: the per-instruction hook (43x) is for
            # stepping only, and used to be installed here for good.
            assert target.emulator._code_hook is None
        finally:
            if client is not None:
                client.close()
            server.close()

    def test_close_is_idempotent(self, make_target, unused_port):
        target = make_target()
        server = GdbServer(target.emulator, unused_port)
        server.close()
        server.close()
        assert server.attached is False


class TestVPackets:
    def test_vcont_query_lists_the_supported_actions(self, gdb_session):
        _, server, client = gdb_session
        client.send("vCont?")
        serve_one(server)
        assert client.recv_packet() == "vCont;c;C;s;S"

    def test_vcont_continue_resumes(self, gdb_session):
        target, server, client = gdb_session
        client.send("vCont;c")
        assert server.handle("vCont;c") == "resume"
        assert target.emulator.single_step is False

    def test_vcont_step_arms_single_step(self, gdb_session):
        target, server, client = gdb_session
        assert server.handle("vCont;s") == "resume"
        assert target.emulator.single_step is True

    def test_an_unknown_v_packet_is_declined(self, gdb_session):
        _, server, client = gdb_session
        client.send("vFlashWrite:0")
        serve_one(server)
        assert client.recv_packet() == ""


class TestTargetDescriptionChunking:
    """GDB reads target.xml in chunks and stops at the `l` prefix, so an
    off-by-one here truncates the register list rather than failing loudly."""

    def _xfer(self, server, client, offset, length):
        client.send(f"qXfer:features:read:target.xml:{offset:x},{length:x}")
        serve_one(server)
        return client.recv_packet()

    def test_a_short_read_is_marked_more(self, gdb_session):
        _, server, client = gdb_session
        reply = self._xfer(server, client, 0, 16)
        assert reply[0] == "m" and len(reply) == 17

    def test_the_final_chunk_is_marked_last(self, gdb_session):
        _, server, client = gdb_session
        assert self._xfer(server, client, 0, 0x1000)[0] == "l"

    def test_chunks_reassemble_into_the_whole_document(self, gdb_session):
        from stm32emu.gdbserver import TARGET_XML

        _, server, client = gdb_session
        out, offset = "", 0
        while True:
            reply = self._xfer(server, client, offset, 64)
            out += reply[1:]
            offset += 64
            if reply[0] == "l":
                break
        assert out == TARGET_XML

    def test_an_unknown_annex_is_refused(self, gdb_session):
        _, server, client = gdb_session
        client.send("qXfer:features:read:nonsense.xml:0,100")
        serve_one(server)
        assert client.recv_packet().startswith("E")


class TestMalformedRequests:
    """Bad input should produce an error reply, not an exception -- an
    exception here would take down the emulator with the debugger attached."""

    @pytest.mark.parametrize("packet", [
        "mZZZZ,4",              # unparseable address
        "M20000000,4:zz",       # unparseable payload
        "Z0",                   # truncated breakpoint request
        "Z0,ZZZZ,2",            # unparseable breakpoint address
        "pzz",                  # unparseable register number (used to raise)
        "Pzz=00000000",         # ... and on a write
        "P1=zzzzzzzz",          # unparseable register value
        "qRcmd,zz",             # monitor command that is not hex
    ])
    def test_it_answers_with_an_error(self, gdb_session, packet):
        _, server, client = gdb_session
        client.send(packet)
        serve_one(server)
        assert client.recv_packet().startswith("E")

    def test_an_oversized_read_is_clamped(self, gdb_session):
        """4096 bytes is the cap; asking for more must not allocate wildly."""
        _, server, client = gdb_session
        client.send("m20000000,10000")
        serve_one(server)
        assert len(client.recv_packet()) == 4096 * 2

    def test_an_out_of_range_register_reads_as_unavailable(self, gdb_session):
        _, server, client = gdb_session
        client.send("p99")
        serve_one(server)
        assert client.recv_packet() == "x" * 8

    def test_writing_an_out_of_range_register_is_ignored(self, gdb_session):
        _, server, client = gdb_session
        client.send("P99=deadbeef")
        serve_one(server)
        assert client.recv_packet() == "OK"

    def test_writing_all_registers_round_trips(self, gdb_session):
        target, server, client = gdb_session
        values = "".join(f"{i:02x}000000" for i in range(len(REGISTERS)))
        client.send("G" + values)
        serve_one(server)
        assert client.recv_packet() == "OK"
        assert target.reg("r1") == 0x01


class TestMonitorCommands:
    """`monitor` is where the emulator-specific tooling is reachable from a
    debugger, so every documented command has to actually answer."""

    def _monitor(self, server, client, command: str) -> str:
        client.send("qRcmd," + command.encode().hex())
        serve_one(server)
        return bytes.fromhex(client.recv_packet()).decode()

    def test_monitor_regs(self, gdb_session):
        _, server, client = gdb_session
        client.send("qRcmd," + b"regs".hex())
        serve_one(server)
        text = bytes.fromhex(client.recv_packet()).decode()
        assert "pc" in text and "sp" in text

    def test_monitor_stats(self, gdb_session):
        _, server, client = gdb_session
        client.send("qRcmd," + b"stats".hex())
        serve_one(server)
        text = bytes.fromhex(client.recv_packet()).decode()
        assert "instructions" in text

    def test_monitor_peripherals(self, gdb_session):
        _, server, client = gdb_session
        client.send("qRcmd," + b"peripherals".hex())
        serve_one(server)
        text = bytes.fromhex(client.recv_packet()).decode()
        assert "GPIOA" in text and "SCS" in text

    def test_monitor_help_lists_commands(self, gdb_session):
        _, server, client = gdb_session
        client.send("qRcmd," + b"help".hex())
        serve_one(server)
        text = bytes.fromhex(client.recv_packet()).decode()
        assert "regs" in text and "stats" in text

    def test_help_lists_the_newer_commands_too(self, gdb_session):
        _, server, client = gdb_session
        reply = self._monitor(server, client, "help")
        for name in ("profile", "coverage", "snapshot"):
            assert name in reply

    def test_profile_can_be_toggled_and_reported(self, gdb_session):
        target, server, client = gdb_session
        assert "on" in self._monitor(server, client, "profile on")
        assert target.emulator.machine.bus.profiling is True
        assert "MMIO profil" in self._monitor(server, client, "profile")
        self._monitor(server, client, "profile off")
        assert target.emulator.machine.bus.profiling is False

    def test_coverage_reports_that_it_is_off(self, gdb_session):
        _, server, client = gdb_session
        assert "not enabled" in self._monitor(server, client, "coverage")

    def test_snapshot_round_trips_through_monitor(self, gdb_session, tmp_path):
        target, server, client = gdb_session
        path = tmp_path / "m.snap"
        reply = self._monitor(server, client, f"snapshot {path}")
        assert "written" in reply and path.is_file()

        target.set_reg("r0", 0xDEAD)
        assert "restored" in self._monitor(server, client, f"restore {path}")
        assert target.reg("r0") != 0xDEAD

    def test_snapshot_without_a_path_explains_itself(self, gdb_session):
        _, server, client = gdb_session
        assert "usage" in self._monitor(server, client, "snapshot")


class TestAttachHaltsTheTarget:
    """`--gdb` (without `--gdb-no-wait`) must leave the board *stopped*.

    Accepting the connection is not the same as halting for it. `target
    remote` speaks to an all-stop target it believes is stopped, and
    everything GDB does next -- read the register file, plant breakpoints --
    takes real time over a socket. Free-running through that meant a short
    firmware could reach `exit()` before the handshake finished, and the
    session died on its first command with "Remote communication error.
    Target disconnected."; longer firmware merely handed GDB a register dump
    of a moving target and planted its breakpoints too late to matter.

    Found by pointing `arm-none-eabi-gdb` at the F4 self-test,
    which runs for 162,000 instructions -- about a tenth of a second.
    """

    def test_the_cli_holds_before_the_first_instruction(
        self, tmp_path, unused_port, assemble
    ):
        """Drive `cli.main` with a stub debugger that records what it saw."""
        from stm32emu import cli

        seen: dict = {}

        real_wait = GdbServer.wait_for_connection

        def fake_wait(self):
            # Stand in for a client connecting: mark attached without a socket.
            self.attached = True
            self.emulator.enable_code_hook()

        def fake_serve(self):
            seen["pc"] = self.emulator.system.reg("pc")
            seen["instructions"] = self.emulator.stats.instructions
            self.attached = False
            self.detached = True
            return True

        board = tmp_path / "board.yaml"
        board.write_text(
            "mcu: stm32f103c8\nregions:\n  - name: FLASH\n    load: fw.bin\n",
            encoding="utf-8",
        )
        # Two instructions and a halt loop is enough; the point is *when* the
        # halt happens, not what runs afterwards.
        import struct

        code = assemble("movs r0, #7\nb .", 0x0800_0008)
        (tmp_path / "fw.bin").write_bytes(
            struct.pack("<II", 0x2000_5000, 0x0800_0009) + code
        )

        original_serve = GdbServer.serve_while_halted
        GdbServer.wait_for_connection = fake_wait
        GdbServer.serve_while_halted = fake_serve
        try:
            cli.main([
                "run", str(board), "--gdb", str(unused_port),
                "--no-window", "--no-log-file", "--max-instructions", "5000",
            ])
        finally:
            GdbServer.wait_for_connection = real_wait
            GdbServer.serve_while_halted = original_serve

        assert seen, "the debugger was never given control before the run"
        assert seen["instructions"] == 0, (
            "the firmware was already running when GDB was served -- it can "
            "reach exit() before the handshake finishes"
        )
        assert seen["pc"] == 0x0800_0008, "should hold at the reset vector"
