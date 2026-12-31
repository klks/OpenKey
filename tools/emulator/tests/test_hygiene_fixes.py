# SPDX-License-Identifier: GPL-3.0-or-later
"""Small correctness fixes: snapshot round trips, log handles, SVD lookup."""

from __future__ import annotations

import logging
from types import SimpleNamespace

from stm32emu.snapshot import _plain, _unplain, apply_object, capture_object


def test_tuples_survive_a_snapshot_round_trip():
    obj = SimpleNamespace(pair=(1, 2), keys={(0, 4), (1, 5)})
    data = capture_object(obj)
    restored = SimpleNamespace(pair=None, keys=None)
    apply_object(restored, data)
    assert restored.pair == (1, 2) and isinstance(restored.pair, tuple)
    assert restored.keys == {(0, 4), (1, 5)}, "a set of tuples could not be rebuilt"


def test_plain_tags_tuples_but_not_lists():
    assert _unplain(_plain([1, 2])[1]) == [1, 2]
    assert _unplain(_plain((1, 2))[1]) == (1, 2)


def test_rng_continues_its_sequence_after_a_restore(make_target):
    target = make_target(mcu="stm32f407vg")
    rng = target.peripheral("RNG")
    rng.cr = rng.CR_RNGEN
    for _ in range(3):
        rng.read(target.system, rng.OFF_DR)
    state = capture_object(rng)
    expected = [rng.read(target.system, rng.OFF_DR) for _ in range(3)]
    rng.seed(1)                                   # wander off
    apply_object(rng, state)
    assert [rng.read(target.system, rng.OFF_DR) for _ in range(3)] == expected


def test_setup_logging_closes_the_log_files_it_drops(tmp_path):
    from stm32emu.logging_setup import add_file_logging, setup_logging

    setup_logging(0)
    add_file_logging(tmp_path, 0)
    files = [h for h in logging.getLogger().handlers if isinstance(h, logging.FileHandler)]
    assert files
    setup_logging(0)
    assert all(h.stream is None for h in files), "a dropped FileHandler was left open"


def test_find_svd_searches_inherited_directories(tmp_path):
    from stm32emu.config import Config

    shared = tmp_path / "shared"
    shared.mkdir()
    (shared / "CUSTOM.svd").write_text("<device/>")
    board = tmp_path / "board"
    board.mkdir()
    config = Config.model_validate({"mcu": "stm32f103c8", "regions": []})
    config.base_dir = board
    config.search_dirs = [shared]
    assert config.find_svd("CUSTOM") == shared / "CUSTOM.svd"
