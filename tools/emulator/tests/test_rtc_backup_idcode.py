# SPDX-License-Identifier: GPL-3.0-or-later
"""RTC backup registers on F4, and the STM32F401 device ID."""

from __future__ import annotations

import pytest

from stm32emu.harness import Target

RTC = 0x4000_2800
BKP0R, BKP19R = RTC + 0x50, RTC + 0x9C
DBGMCU_IDCODE = 0xE004_2000


@pytest.fixture
def target():
    t = Target.from_mcu("stm32f401re")
    t.write_vector_table(0x0800_0100)
    t.reset()
    yield t
    t.finish()


def _write(t, addr, value):
    t.machine.bus.write(t.system, addr, 4, value)


def _read(t, addr):
    return t.machine.bus.read(t.system, addr, 4)


def test_rtc_is_mapped(target):
    rtc = target.peripheral("RTC")
    assert rtc.base == RTC
    _write(target, RTC + 0x04, 0x0026_1223)  # DR: moves the calendar, not the peripheral
    assert rtc.base == RTC


@pytest.mark.parametrize("cause", ["pin", "software"])
def test_backup_registers_survive_reset(target, cause):
    _write(target, BKP0R, 0x5243_4F4B)
    _write(target, BKP19R, 0x1234_5678)
    target.emulator.reset(cause=cause)
    assert _read(target, BKP0R) == 0x5243_4F4B
    assert _read(target, BKP19R) == 0x1234_5678


def test_backup_registers_cleared_by_cold_start(target):
    _write(target, BKP0R, 1)
    target.emulator.reset(cause="power")
    assert _read(target, BKP0R) == 0


def test_snapshot_carries_rtc(target, tmp_path):
    _write(target, RTC + 0x04, 0x0026_1223)
    _write(target, BKP0R, 0xCAFE_F00D)
    date = _read(target, RTC + 0x04)
    path = target.snapshot(tmp_path / "rtc.snap")
    target.emulator.reset(cause="power")
    target.restore(path)
    assert _read(target, BKP0R) == 0xCAFE_F00D
    assert _read(target, RTC + 0x04) == date
    assert target.peripheral("RTC").base == RTC


@pytest.mark.parametrize(
    "mcu, idcode",
    [
        ("stm32f401cc", 0x1000_0423),
        ("stm32f401rc", 0x1000_0423),
        ("stm32f401rd", 0x1000_0433),
        ("stm32f401re", 0x1001_6433),
    ],
)
def test_f401_idcode(mcu, idcode):
    with Target.from_mcu(mcu) as t:
        assert _read(t, DBGMCU_IDCODE) == idcode
