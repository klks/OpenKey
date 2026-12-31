# SPDX-License-Identifier: GPL-3.0-or-later
"""The boot snapshot cache and the parallel runner."""

from __future__ import annotations

import sys
from pathlib import Path

from conftest import CODE_BASE, PROJECT_ROOT

from stm32emu.bootcache import boot
from stm32emu.devices.spi_flash import private_copy

sys.path.insert(0, str(PROJECT_ROOT / "tools"))

PROGRAM = """
        ldr r0, =0x20000100
        movw r1, #3000
loop:   str r1, [r0]
        subs r1, #1
        bne loop
ready:  movs r2, #5
        str r2, [r0, #4]
        b .
"""
READY = CODE_BASE + 12


def test_restores_the_state_a_boot_reached(make_target, tmp_path, capsys):
    cold = make_target(source=PROGRAM)
    assert boot(cold, READY, max_instructions=100_000, cache_dir=tmp_path) is False
    warm = make_target(source=PROGRAM)
    assert boot(warm, READY, max_instructions=100_000, cache_dir=tmp_path) is True
    assert "boot skipped: started from snapshot" in capsys.readouterr().err
    for target in (cold, warm):
        target.run(max_instructions=target.stats.instructions + 100)
    assert warm.stats.instructions == cold.stats.instructions
    assert warm.reg("pc") == cold.reg("pc")
    assert warm.read(0x2000_0000, 0x200) == cold.read(0x2000_0000, 0x200)


def test_a_changed_input_is_a_different_key(make_target, tmp_path):
    boot(make_target(source=PROGRAM), READY, max_instructions=100_000, cache_dir=tmp_path)
    for change in (lambda t: t.write_u32(0x2000_0200, 1),
                   lambda t: t.load(b"\x01", 0x0800_1000)):
        other = make_target(source=PROGRAM)
        change(other)
        assert boot(other, READY, max_instructions=100_000, cache_dir=tmp_path) is False
    assert len(list(tmp_path.glob("*.snap"))) == 3


def test_a_hooked_target_boots_for_real(make_target, tmp_path):
    from unicorn import UC_HOOK_MEM_WRITE

    boot(make_target(source=PROGRAM), READY, max_instructions=100_000, cache_dir=tmp_path)
    target = make_target(source=PROGRAM)
    writes = []
    target.uc.hook_add(UC_HOOK_MEM_WRITE, lambda *a: writes.append(1),
                       begin=0x2000_0100, end=0x2000_0103)
    assert boot(target, READY, max_instructions=100_000, cache_dir=tmp_path) is False
    assert len(writes) == 3000


def test_each_job_gets_its_own_flash(tmp_path, monkeypatch):
    image = tmp_path / "board_scratch.bin"
    image.write_bytes(b"board")
    seed = tmp_path / "seed.bin"
    seed.write_bytes(b"seed")
    assert private_copy(image, False) == image          # not asked for
    monkeypatch.setenv("STM32EMU_FLASH_DIR", str(tmp_path / "job"))
    monkeypatch.setenv("STM32EMU_FLASH_SEED", str(seed))
    mine = private_copy(image, False)
    assert mine != image and mine.read_bytes() == b"seed"
    other = tmp_path / "vendor.bin"
    assert private_copy(other, False) == other          # read-only images are shared


def test_runner_runs_jobs_apart(tmp_path, capsys):
    import runjobs

    script = tmp_path / "job.py"
    script.write_text("import os, sys\nprint(os.environ['STM32EMU_FLASH_DIR'])\n"
                      "sys.exit(int(sys.argv[1]))\n")
    out = tmp_path / "out"
    cmd = str(script).replace("\\", "/")
    assert runjobs.main(["--out", str(out), f"{cmd} 0", f"{cmd} 1", f"{cmd} 0"]) == 1
    seen = {Path((out / f"job{i:02d}" / "log.txt").read_text().strip()) for i in range(3)}
    assert len(seen) == 3
