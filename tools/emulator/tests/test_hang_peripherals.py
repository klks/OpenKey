# SPDX-License-Identifier: GPL-3.0-or-later
"""Peripherals that exist to stop firmware spinning.

Every test here is the same shape, because every bug it guards against is the
same bug: a status bit that plain register storage never sets, and firmware
that waits for it forever. The snippets are the actual polling loops drivers
write, so a regression shows up as a test that times out rather than as one
that returns a wrong number.
"""

from __future__ import annotations

import hashlib
import struct

import pytest
from conftest import CODE_BASE, run_until_halt

F4 = "stm32f407vg"


def poll_until(target, source_reg="r0"):
    """Did the snippet get past its wait loop and park in `b .`?"""
    return target.reg("pc") != CODE_BASE


class TestDwt:
    """DWT_Delay_us(), the most common hand-rolled delay on Cortex-M."""

    SNIPPET = """
            ldr  r0, =0xE000EDFC     // DEMCR
            ldr  r1, [r0]
            orr  r1, r1, #0x01000000 // TRCENA
            str  r1, [r0]
            ldr  r2, =0xE0001000     // DWT_CTRL
            movs r1, #0
            str  r1, [r2, #4]        // CYCCNT = 0
            ldr  r1, [r2]
            orr  r1, r1, #1          // CYCCNTENA
            str  r1, [r2]
            ldr  r3, =5000           // a `cmp` immediate only reaches 255
        wait:
            ldr  r1, [r2, #4]        // while (CYCCNT < 5000)
            cmp  r1, r3
            blo  wait
            movs r0, #0xAB           // reached only if the counter advanced
            b .
    """

    def test_cyccnt_advances_so_a_delay_loop_ends(self, make_target):
        target = make_target(source=self.SNIPPET)
        run_until_halt(target, max_instructions=200_000)
        assert target.reg("r0") == 0xAB, "DWT_Delay_us never returned"

    def test_cyccnt_is_zero_until_enabled(self, make_target):
        target = make_target(source="b .")
        dwt = target.peripheral("DWT")
        assert dwt.cyccnt(target.system) == 0

    def test_cyccnt_tracks_the_virtual_clock(self, make_target):
        target = make_target(source="b .")
        dwt = target.peripheral("DWT")
        dwt.write(target.system, dwt.OFF_CTRL, dwt.CTRL_CYCCNTENA)
        before = dwt.cyccnt(target.system)
        run_until_halt(target, max_instructions=50_000)
        assert dwt.cyccnt(target.system) > before

    def test_writing_cyccnt_rebases_it(self, make_target):
        """Firmware zeroes the counter before timing something."""
        target = make_target(source="b .")
        sys = target.system
        dwt = target.peripheral("DWT")
        dwt.write(sys, dwt.OFF_CTRL, dwt.CTRL_CYCCNTENA)
        run_until_halt(target, max_instructions=50_000)
        dwt.write(sys, dwt.OFF_CYCCNT, 0)
        assert dwt.cyccnt(sys) == 0

    def test_disabling_freezes_the_count(self, make_target):
        target = make_target(source="b .")
        sys = target.system
        dwt = target.peripheral("DWT")
        dwt.write(sys, dwt.OFF_CTRL, dwt.CTRL_CYCCNTENA)
        run_until_halt(target, max_instructions=20_000)
        dwt.write(sys, dwt.OFF_CTRL, 0)
        frozen = dwt.cyccnt(sys)
        run_until_halt(target, max_instructions=60_000)
        assert dwt.cyccnt(sys) == frozen


class TestItm:
    """SWO printf. ITM_SendChar waits for the port to read back non-zero."""

    SNIPPET = """
            ldr  r2, =0xE0000E80     // ITM_TCR
            movs r1, #1
            str  r1, [r2]            // ITMENA
            ldr  r2, =0xE0000E00     // ITM_TER
            str  r1, [r2]
            ldr  r2, =0xE0000000     // stimulus port 0
        wait:
            ldr  r1, [r2]
            cmp  r1, #0
            beq  wait                // spin until the FIFO has room
            movs r1, #0x48           // 'H'
            strb r1, [r2]
            movs r1, #0x0A           // '\\n'
            strb r1, [r2]
            b .
    """

    def test_a_stimulus_port_reads_ready(self, make_target):
        target = make_target(source=self.SNIPPET)
        run_until_halt(target, max_instructions=50_000)
        assert target.itm_output(0) == b"H\n"

    def test_output_is_captured_per_port(self, make_target):
        target = make_target(source="b .")
        itm = target.peripheral("ITM")
        itm.write(target.system, 0x00, ord("a"), 1)
        itm.write(target.system, 0x04, ord("b"), 1)
        assert itm.output(0) == b"a"
        assert itm.output(1) == b"b"


class TestRng:
    SNIPPET = """
            ldr  r2, =0x50060800     // RNG_CR
            movs r1, #4              // RNGEN
            str  r1, [r2]
        wait:
            ldr  r1, [r2, #4]        // while (!(SR & DRDY))
            tst  r1, #1
            beq  wait
            ldr  r0, [r2, #8]        // DR
            b .
    """

    def test_drdy_sets_once_enabled(self, make_target):
        target = make_target(mcu=F4, source=self.SNIPPET)
        run_until_halt(target, max_instructions=50_000)
        assert target.reg("r0") != 0, "RNG returned nothing"

    def test_drdy_is_clear_while_disabled(self, make_target):
        """Faithful, and it keeps a real firmware bug visible."""
        target = make_target(mcu=F4, source="b .")
        rng = target.peripheral("RNG")
        assert rng.read(target.system, rng.OFF_SR) == 0

    def test_the_stream_is_reproducible(self, make_target):
        """Two identical runs must produce identical numbers.

        A nonce that changes every run makes a firmware that changes every
        run, which would undo the point of emulating it.
        """
        def draw():
            target = make_target(mcu=F4, source="b .")
            rng = target.peripheral("RNG")
            rng.write(target.system, rng.OFF_CR, rng.CR_RNGEN)
            return [rng.read(target.system, rng.OFF_DR) for _ in range(4)]

        assert draw() == draw()

    def test_reseeding_changes_the_stream(self, make_target):
        target = make_target(mcu=F4, source="b .")
        rng = target.peripheral("RNG")
        rng.write(target.system, rng.OFF_CR, rng.CR_RNGEN)
        first = [rng.read(target.system, rng.OFF_DR) for _ in range(4)]
        rng.seed(1234)
        assert [rng.read(target.system, rng.OFF_DR) for _ in range(4)] != first


class TestCan:
    """The bxCAN init handshake -- an outright hang before this was modelled."""

    SNIPPET = """
            ldr  r2, =0x40006400     // CAN1_MCR
            ldr  r1, [r2]
            bic  r1, r1, #2          // leave Sleep
            orr  r1, r1, #1          // request Init
            str  r1, [r2]
        enter:
            ldr  r1, [r2, #4]        // while (!(MSR & INAK))
            tst  r1, #1
            beq  enter
            ldr  r1, [r2]
            bic  r1, r1, #1          // leave Init
            str  r1, [r2]
        leave:
            ldr  r1, [r2, #4]        // while (MSR & INAK)
            tst  r1, #1
            bne  leave
            movs r0, #0xCA
            b .
    """

    def test_init_handshake_completes(self, make_target):
        target = make_target(mcu=F4, source=self.SNIPPET)
        run_until_halt(target, max_instructions=100_000)
        assert target.reg("r0") == 0xCA, "CAN never left initialisation mode"

    def test_slak_follows_the_sleep_request(self, make_target):
        target = make_target(mcu=F4, source="b .")
        can = target.peripheral("CAN1")
        sys = target.system
        # Reset state is Sleep, so SLAK reads set.
        assert can.read(sys, can.OFF_MSR) & can.MSR_SLAK
        can.write(sys, can.OFF_MCR, 0)
        assert not can.read(sys, can.OFF_MSR) & can.MSR_SLAK

    def test_transmit_mailboxes_are_always_free(self, make_target):
        target = make_target(mcu=F4, source="b .")
        can = target.peripheral("CAN1")
        assert can.read(target.system, can.OFF_TSR) & can.TSR_MAILBOXES_EMPTY

    def test_a_transmit_request_completes(self, make_target):
        target = make_target(mcu=F4, source="b .")
        can = target.peripheral("CAN1")
        sys = target.system
        can.write(sys, can.OFF_TX_BASE, can.TIR_TXRQ)
        assert can.transmitted == 1
        # RQCP0 and TXOK0 both set: the driver's "did it go?" check passes.
        assert can.read(sys, can.OFF_TSR) & 0b11


class TestSdio:
    def test_a_command_expecting_a_response_times_out(self, make_target):
        """An empty slot, reported the way hardware reports one."""
        target = make_target(mcu=F4, source="b .")
        sdio = target.peripheral("SDIO")
        sys = target.system
        sdio.write(sys, sdio.OFF_CMD, sdio.CMD_CPSMEN | sdio.CMD_WAITRESP)
        assert sdio.read(sys, sdio.OFF_STA) & sdio.STA_CTIMEOUT

    def test_a_command_with_no_response_reports_sent(self, make_target):
        target = make_target(mcu=F4, source="b .")
        sdio = target.peripheral("SDIO")
        sys = target.system
        sdio.write(sys, sdio.OFF_CMD, sdio.CMD_CPSMEN)
        assert sdio.read(sys, sdio.OFF_STA) & sdio.STA_CMDSENT

    def test_icr_clears_status(self, make_target):
        target = make_target(mcu=F4, source="b .")
        sdio = target.peripheral("SDIO")
        sys = target.system
        sdio.write(sys, sdio.OFF_CMD, sdio.CMD_CPSMEN)
        sdio.write(sys, sdio.OFF_ICR, 0xFFFF_FFFF)
        assert sdio.read(sys, sdio.OFF_STA) == 0


class TestHash:
    """A real digest, checked against published vectors.

    HASH gets a genuine implementation where CRYP does not, because firmware
    *branches* on a digest -- a signature check, an image integrity test -- so
    a plausible-looking wrong answer produces a board that boots and then
    quietly refuses to work. That is a worse symptom than a hang.
    """

    def _digest(self, target, message: bytes, algo_bits: int, datatype: int = 0b10):
        """Feed a message in exactly as a driver does."""
        h = target.peripheral("HASH")
        sys = target.system

        cr = (datatype << h.CR_DATATYPE_SHIFT) | h.CR_INIT
        cr |= h.CR_ALGO_LOW if algo_bits & 1 else 0
        cr |= h.CR_ALGO_HIGH if algo_bits & 2 else 0
        h.write(sys, h.OFF_CR, cr)

        padded = message + b"\x00" * ((-len(message)) % 4)
        for i in range(0, len(padded), 4):
            h.write(sys, h.OFF_DIN, struct.unpack("<I", padded[i:i + 4])[0])

        valid = (len(message) % 4) * 8
        h.write(sys, h.OFF_STR, valid)
        h.write(sys, h.OFF_STR, valid | h.STR_DCAL)

        out = b"".join(
            h.read(sys, h.OFF_HR + 4 * i).to_bytes(4, "big")
            for i in range(min(len(h.digest), 5))
        )
        out += b"".join(
            h.read(sys, h.OFF_HR_EXT + 4 * i).to_bytes(4, "big")
            for i in range(5, len(h.digest))
        )
        return out

    @pytest.mark.parametrize("bits,algo", [
        (0b00, "sha1"), (0b01, "md5"), (0b10, "sha224"), (0b11, "sha256"),
    ])
    @pytest.mark.parametrize("message", [
        b"", b"abc", b"1234",
        b"The quick brown fox jumps over the lazy dog",
        b"a" * 200,
    ])
    def test_it_matches_hashlib(self, make_target, bits, algo, message):
        target = make_target(mcu=F4, source="b .")
        assert self._digest(target, message, bits) == hashlib.new(algo, message).digest()

    def test_the_algorithm_comes_from_two_separate_cr_bits(self, make_target):
        """ALGO is {CR[18], CR[7]}, not one contiguous field."""
        target = make_target(mcu=F4, source="b .")
        h = target.peripheral("HASH")
        for bits, name in ((0b00, "sha1"), (0b01, "md5"),
                           (0b10, "sha224"), (0b11, "sha256")):
            h.cr = (h.CR_ALGO_HIGH if bits & 2 else 0) | (h.CR_ALGO_LOW if bits & 1 else 0)
            assert h.algorithm == name

    @pytest.mark.parametrize("datatype,expected", [
        (0b00, "11223344"),      # 32-bit, no swap
        (0b01, "33441122"),      # 16-bit half-words swapped
        (0b10, "44332211"),      # 8-bit, byte swapped -- the common case
        (0b11, "22cc4488"),      # bit string
    ])
    def test_datatype_orders_the_bytes(self, make_target, datatype, expected):
        """Getting this wrong yields a digest that is wrong but looks fine."""
        target = make_target(mcu=F4, source="b .")
        h = target.peripheral("HASH")
        h.write(target.system, h.OFF_CR, (datatype << h.CR_DATATYPE_SHIFT) | h.CR_INIT)
        h.write(target.system, h.OFF_DIN, 0x1122_3344)
        h.write(target.system, h.OFF_STR, h.STR_DCAL)
        assert h.message().hex() == expected

    def test_nblw_trims_the_final_word(self, make_target):
        target = make_target(mcu=F4, source="b .")
        h = target.peripheral("HASH")
        sys = target.system
        h.write(sys, h.OFF_CR, (0b10 << h.CR_DATATYPE_SHIFT) | h.CR_INIT)
        h.write(sys, h.OFF_DIN, 0x4433_2211)     # bytes 11 22 33 44
        h.write(sys, h.OFF_STR, 16)              # only two of them are valid
        h.write(sys, h.OFF_STR, 16 | h.STR_DCAL)
        assert h.message() == b"\x11\x22"

    def test_a_partial_byte_warns_rather_than_lying(self, make_target, caplog):
        """hashlib cannot hash 12 bits. Rounding silently would produce a
        digest that is wrong without looking wrong."""
        import logging

        target = make_target(mcu=F4, source="b .")
        h = target.peripheral("HASH")
        sys = target.system
        h.write(sys, h.OFF_CR, h.CR_INIT)
        h.write(sys, h.OFF_DIN, 0x1122_3344)
        h.write(sys, h.OFF_STR, 12)
        with caplog.at_level(logging.WARNING):
            h.write(sys, h.OFF_STR, 12 | h.STR_DCAL)
        assert any("whole number of bytes" in r.message for r in caplog.records)

    def test_init_discards_the_previous_message(self, make_target):
        target = make_target(mcu=F4, source="b .")
        h = target.peripheral("HASH")
        sys = target.system
        h.write(sys, h.OFF_CR, h.CR_INIT)
        h.write(sys, h.OFF_DIN, 0xDEAD_BEEF)
        h.write(sys, h.OFF_CR, h.CR_INIT)
        assert h.words == []

    def test_status_signals_completion_and_never_busy(self, make_target):
        target = make_target(mcu=F4, source="b .")
        h = target.peripheral("HASH")
        sys = target.system
        assert h.read(sys, h.OFF_SR) & h.SR_DINIS, "input always ready"
        assert not h.read(sys, h.OFF_SR) & h.SR_BUSY, "never busy: DCAL is instant"
        assert not h.read(sys, h.OFF_SR) & h.SR_DCIS

        h.write(sys, h.OFF_CR, h.CR_INIT)
        h.write(sys, h.OFF_DIN, 0)
        h.write(sys, h.OFF_STR, h.STR_DCAL)
        assert h.read(sys, h.OFF_SR) & h.SR_DCIS, "digest complete"

    def test_firmware_can_poll_for_the_digest(self, make_target):
        """The loop a driver actually writes: start, wait on DCIS, read HR0."""
        target = make_target(mcu=F4, source="""
                ldr  r2, =0x50060400     // HASH_CR
                movs r1, #0x24           // INIT | DATATYPE=10 (byte swap)
                str  r1, [r2]
                ldr  r1, =0x00636261     // byte-swapped, this is "abc" + pad
                str  r1, [r2, #4]        // DIN
                movs r1, #24             // NBLW: three valid bytes
                str  r1, [r2, #8]        // STR
                movs r1, #0x18
                orr  r1, r1, #0x100      // DCAL
                str  r1, [r2, #8]
            wait:
                ldr  r1, [r2, #0x24]     // while (!(SR & DCIS))
                tst  r1, #2
                beq  wait
                ldr  r0, [r2, #0x0c]     // HR0
                b .
        """)
        run_until_halt(target, max_instructions=100_000)
        # SHA-1("abc") = a9993e36 4706816a ...
        assert target.reg("r0") == 0xA999_3E36

    def test_hmac_mode_says_it_is_not_implemented(self, make_target, caplog):
        import logging

        target = make_target(mcu=F4, source="b .")
        h = target.peripheral("HASH")
        sys = target.system
        h.write(sys, h.OFF_CR, h.CR_INIT | h.CR_MODE_HMAC)
        h.write(sys, h.OFF_DIN, 0)
        with caplog.at_level(logging.WARNING):
            h.write(sys, h.OFF_STR, h.STR_DCAL)
        assert any("HMAC" in r.message for r in caplog.records)


class TestAesCore:
    """The AES implementation itself, against FIPS-197 Appendix C.

    Written here rather than pulled in as a dependency, so it needs checking
    against the standard rather than against itself. `tests/test_firmware.py`
    then drives it through the CRYP registers from real C, which is the part
    that catches a wrong *register* interpretation rather than a wrong cipher.
    """

    PLAINTEXT = bytes.fromhex("00112233445566778899aabbccddeeff")

    @pytest.mark.parametrize("key_len,expected", [
        (16, "69c4e0d86a7b0430d8cdb78070b4c55a"),
        (24, "dda97ca4864cdfe06eaf70a0ec0d7191"),
        (32, "8ea2b7ca516745bfeafc49904b496089"),
    ])
    def test_fips197_appendix_c(self, key_len, expected):
        from stm32emu.peripherals.crypto import _expand_key, aes_encrypt_block

        keys = _expand_key(bytes(range(key_len)))
        assert aes_encrypt_block(self.PLAINTEXT, keys).hex() == expected

    @pytest.mark.parametrize("key_len", [16, 24, 32])
    def test_decrypt_inverts_encrypt(self, key_len):
        from stm32emu.peripherals.crypto import (
            _expand_key,
            aes_decrypt_block,
            aes_encrypt_block,
        )

        keys = _expand_key(bytes(range(key_len)))
        cipher = aes_encrypt_block(self.PLAINTEXT, keys)
        assert aes_decrypt_block(cipher, keys) == self.PLAINTEXT


class TestCryp:
    """The register interface around that cipher."""

    KEY = [0x2B7E1516, 0x28AED2A6, 0xABF71588, 0x09CF4F3C]
    BLOCK = [0x6BC1BEE2, 0x2E409F96, 0xE93D7E11, 0x7393172A]
    ECB = [0x3AD77BB4, 0x0D7A3660, 0xA89ECAF3, 0x2466EF97]

    def test_a_128_bit_key_is_taken_from_the_top_of_k(self, make_target):
        """K fills from the top: a 128-bit key lives in K2/K3, not K0/K1.
        Reading them in the obvious order gives a wrong key and therefore a
        plausible-looking wrong ciphertext."""
        target = make_target(mcu=F4, source="b .")
        cryp = target.peripheral("CRYP")
        sys = target.system
        for i, word in enumerate(self.KEY):
            cryp.write(sys, cryp.OFF_K0LR + 4 * (4 + i), word)
        cryp.write(sys, cryp.OFF_CR, cryp.MODE_AES_ECB << cryp.CR_ALGOMODE_SHIFT)
        assert cryp.key == b"".join(w.to_bytes(4, "big") for w in self.KEY)

    def test_ecb_through_the_fifos(self, make_target):
        target = make_target(mcu=F4, source="b .")
        cryp = target.peripheral("CRYP")
        sys = target.system
        for i, word in enumerate(self.KEY):
            cryp.write(sys, cryp.OFF_K0LR + 4 * (4 + i), word)
        cryp.write(
            sys, cryp.OFF_CR,
            (cryp.MODE_AES_ECB << cryp.CR_ALGOMODE_SHIFT) | cryp.CR_CRYPEN,
        )
        for word in self.BLOCK:
            cryp.write(sys, cryp.OFF_DIN, word)
        out = [cryp.read(sys, cryp.OFF_DOUT) for _ in range(4)]
        assert out == self.ECB

    def test_the_output_fifo_signals_emptiness(self, make_target):
        """A driver's inner loop is "while OFNE, pop"; a status bit that lies
        either stalls it or makes it read garbage."""
        target = make_target(mcu=F4, source="b .")
        cryp = target.peripheral("CRYP")
        sys = target.system
        assert not cryp.read(sys, cryp.OFF_SR) & cryp.SR_OFNE
        assert cryp.read(sys, cryp.OFF_SR) & cryp.SR_IFEM
        assert not cryp.read(sys, cryp.OFF_SR) & cryp.SR_BUSY

        for i, word in enumerate(self.KEY):
            cryp.write(sys, cryp.OFF_K0LR + 4 * (4 + i), word)
        cryp.write(
            sys, cryp.OFF_CR,
            (cryp.MODE_AES_ECB << cryp.CR_ALGOMODE_SHIFT) | cryp.CR_CRYPEN,
        )
        for word in self.BLOCK:
            cryp.write(sys, cryp.OFF_DIN, word)
        assert cryp.read(sys, cryp.OFF_SR) & cryp.SR_OFNE, "a block is waiting"
        for _ in range(4):
            cryp.read(sys, cryp.OFF_DOUT)
        assert not cryp.read(sys, cryp.OFF_SR) & cryp.SR_OFNE, "drained"

    def test_des_is_declined_out_loud(self, make_target, caplog):
        import logging

        target = make_target(mcu=F4, source="b .")
        cryp = target.peripheral("CRYP")
        sys = target.system
        cryp.write(sys, cryp.OFF_CR, cryp.CR_CRYPEN)      # ALGOMODE 0 = DES
        with caplog.at_level(logging.WARNING):
            for word in self.BLOCK:
                cryp.write(sys, cryp.OFF_DIN, word)
        assert any("DES" in r.message for r in caplog.records)
