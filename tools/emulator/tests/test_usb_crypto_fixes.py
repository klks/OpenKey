# SPDX-License-Identifier: GPL-3.0-or-later
"""USB OTG FS handshakes and CRYP modes the review found missing.

USB expectations follow RM0090's OTG_FS chapter; CRYP's are NIST SP 800-38A
test vectors, not anything read out of the model.
"""

from __future__ import annotations

import logging
from types import SimpleNamespace

import pytest

from stm32emu.peripherals.usb import (
    EP_EPDISD,
    EP_XFRC,
    EPCTL_EPDIS,
    EPCTL_EPENA,
    GRSTCTL_TXFFLSH,
    INT_GONAKEFF,
    INT_IEPINT,
    build_usb,
)

F4 = "stm32f407vg"


@pytest.fixture
def otg(make_target):
    target = make_target(mcu=F4)
    return target, target.peripheral("OTG_FS_GLOBAL")


def w(target, otg, off, value):
    otg.write(target.system, off, value)


def r(target, otg, off):
    return otg.read(target.system, off)


DIEPCTL1 = 0x900 + 0x20
DIEPINT1 = DIEPCTL1 + 0x08
DOEPCTL1 = 0xB00 + 0x20
DOEPTSIZ1 = DOEPCTL1 + 0x10


class TestUsbHandshakes:
    def test_epdis_disables_and_reports_epdisd(self, otg):
        target, o = otg
        w(target, o, DIEPCTL1, EPCTL_EPENA | 64)
        w(target, o, DIEPCTL1, EPCTL_EPENA | EPCTL_EPDIS | 64)     # read-modify-write
        assert not r(target, o, DIEPCTL1) & (EPCTL_EPENA | EPCTL_EPDIS)
        assert r(target, o, DIEPINT1) & EP_EPDISD

    def test_global_out_nak_becomes_effective(self, otg):
        target, o = otg
        w(target, o, o.OFF_DCTL, 1 << 9)                            # SGONAK
        assert r(target, o, o.OFF_GINTSTS) & INT_GONAKEFF
        assert r(target, o, o.OFF_DCTL) & (1 << 3)                  # GONSTS
        w(target, o, o.OFF_DCTL, 1 << 10)                           # CGONAK
        assert not r(target, o, o.OFF_GINTSTS) & INT_GONAKEFF

    def test_doeptsiz_counts_down(self, otg):
        target, o = otg
        w(target, o, DOEPTSIZ1, (1 << 19) | 64)
        w(target, o, DOEPCTL1, EPCTL_EPENA | 64)
        assert o.push_out(1, bytes(10))
        r(target, o, o.OFF_GRXSTSP)                                 # the data entry
        tsiz = r(target, o, DOEPTSIZ1)
        assert tsiz & 0x7FFFF == 54, "the driver computes length from what is left"
        assert (tsiz >> 19) & 0x3FF == 0

    def test_an_unarmed_endpoint_naks_and_completion_disarms(self, otg):
        target, o = otg
        assert o.push_out(1, b"x") is False
        assert not o.rx
        w(target, o, DOEPCTL1, EPCTL_EPENA | 64)
        assert o.push_out(1, b"x")
        r(target, o, o.OFF_GRXSTSP)
        r(target, o, o.OFF_GRXSTSP)                                 # completion
        assert not r(target, o, DOEPCTL1) & EPCTL_EPENA

    def test_diepmsk_and_daintmsk_gate_the_interrupt(self, otg):
        target, o = otg
        o.endpoints[1].diepint |= EP_XFRC
        w(target, o, o.OFF_DAINTMSK, 0xFFFF_FFFF)
        w(target, o, o.OFF_DIEPMSK, 0)
        assert not r(target, o, o.OFF_GINTSTS) & INT_IEPINT, "masked by DIEPMSK"
        w(target, o, o.OFF_DIEPMSK, EP_XFRC)
        assert r(target, o, o.OFF_GINTSTS) & INT_IEPINT
        w(target, o, o.OFF_DAINTMSK, 0)
        assert not r(target, o, o.OFF_GINTSTS) & INT_IEPINT, "masked by DAINTMSK"

    def test_txfflsh_empties_the_fifo(self, otg):
        target, o = otg
        o.endpoints[1].tx += b"stale"
        w(target, o, o.OFF_GRSTCTL, GRSTCTL_TXFFLSH | (1 << 6))     # TXFNUM = 1
        assert not o.endpoints[1].tx

    def test_the_fs_core_never_takes_the_hs_vector(self):
        machine = SimpleNamespace(nvic=None, svd=SimpleNamespace(irq_names=lambda: {77: "OTG_HS"}))
        ctx = SimpleNamespace(name="OTG_FS_GLOBAL", machine=machine,
                              svd=SimpleNamespace(interrupts=[]))
        assert build_usb(ctx).irq is None


KEY = [0x2B7E1516, 0x28AED2A6, 0xABF71588, 0x09CF4F3C]
P1 = [0x6BC1BEE2, 0x2E409F96, 0xE93D7E11, 0x7393172A]
P2 = [0xAE2D8A57, 0x1E03AC9C, 0x9EB76FAC, 0x45AF8E51]


def cryp_setup(target, mode, iv):
    cryp = target.peripheral("CRYP")
    sys = target.system
    for i, word in enumerate(KEY):
        cryp.write(sys, cryp.OFF_K0LR + 4 * (4 + i), word)
    for i, word in enumerate(iv):
        cryp.write(sys, cryp.OFF_IV0LR + 4 * i, word)
    cryp.write(sys, cryp.OFF_CR, (mode << cryp.CR_ALGOMODE_SHIFT) | cryp.CR_CRYPEN)
    return cryp


def run_block(target, cryp, block):
    for word in block:
        cryp.write(target.system, cryp.OFF_DIN, word)
    return [cryp.read(target.system, cryp.OFF_DOUT) for _ in range(4)]


class TestCryp:
    def test_ctr_matches_sp800_38a_f51(self, make_target):
        target = make_target(mcu=F4)
        counter = [0xF0F1F2F3, 0xF4F5F6F7, 0xF8F9FAFB, 0xFCFDFEFF]
        cryp = cryp_setup(target, 0b110, counter)
        assert run_block(target, cryp, P1) == [0x874D6191, 0xB620E326, 0x1BEF6864, 0x990DB6CE]
        assert run_block(target, cryp, P2) == [0x9806F66B, 0x7970FDFF, 0x8617187B, 0xB9FFFDFF]

    def test_cbc_iv_registers_carry_the_chain(self, make_target):
        target = make_target(mcu=F4)
        cryp = cryp_setup(target, 0b101, [0x00010203, 0x04050607, 0x08090A0B, 0x0C0D0E0F])
        c1 = run_block(target, cryp, P1)
        assert c1 == [0x7649ABAC, 0x8119B246, 0xCEE98E9B, 0x12E9197D]
        ivs = [cryp.read(target.system, cryp.OFF_IV0LR + 4 * i) for i in range(4)]
        assert ivs == c1, "IV should read back the chaining value"
        # Disable and re-enable without rewriting IV: the chain continues.
        cr = cryp.read(target.system, cryp.OFF_CR)
        cryp.write(target.system, cryp.OFF_CR, cr & ~cryp.CR_CRYPEN)
        cryp.write(target.system, cryp.OFF_CR, cr)
        assert run_block(target, cryp, P2) == [0x5086CB9B, 0x507219EE, 0x95DB113A, 0x917678B2]

    def test_gcm_is_declined_out_loud(self, make_target, caplog):
        target = make_target(mcu=F4)
        cryp = cryp_setup(target, 0, [0, 0, 0, 0])
        cryp.write(target.system, cryp.OFF_CR, cryp.CR_ALGOMODE3 | cryp.CR_CRYPEN)
        with caplog.at_level(logging.WARNING):
            run_block(target, cryp, P1)
        assert any("GCM" in m for m in caplog.messages)
