# SPDX-License-Identifier: GPL-3.0-or-later
"""SVD parsing and board configuration."""

from __future__ import annotations

import pytest
from conftest import BOARDS, PROJECT_ROOT

from stm32emu.config import (
    Config,
    apply_mcu_defaults,
    default_regions,
    load_config,
    lookup_mcu,
)
from stm32emu.svd import parse_svd
from stm32emu.util import parse_int, parse_pin

F103 = PROJECT_ROOT / "svd" / "STM32F103xx.svd"
F407 = PROJECT_ROOT / "svd" / "STM32F407.svd"


class TestSvd:
    def test_f1_gpio_layout(self):
        dev = parse_svd(F103)
        gpioa = dev.peripherals["GPIOA"]
        assert gpioa.base == 0x4001_0800
        names = {r.offset: r.name for r in gpioa.registers.values()}
        # F1 uses CRL/CRH and has a dedicated bit-reset register.
        assert names[0x00] == "CRL"
        assert names[0x04] == "CRH"
        assert names[0x08] == "IDR"
        assert names[0x14] == "BRR"

    def test_f4_gpio_layout(self):
        dev = parse_svd(F407)
        gpioa = dev.peripherals["GPIOA"]
        assert gpioa.base == 0x4002_0000
        names = {r.offset: r.name for r in gpioa.registers.values()}
        assert names[0x00] == "MODER"
        assert names[0x20] == "AFRL"
        assert names[0x24] == "AFRH"
        assert 0x14 not in names or names[0x14] == "ODR"

    def test_derived_peripherals_inherit_registers(self):
        """GPIOB derives from GPIOA and must still have a full register map."""
        dev = parse_svd(F407)
        assert dev.peripherals["GPIOB"].registers
        assert len(dev.peripherals["GPIOB"].registers) == len(
            dev.peripherals["GPIOA"].registers
        )
        assert dev.peripherals["GPIOB"].base != dev.peripherals["GPIOA"].base

    def test_clusters_are_flattened(self, tmp_path):
        """A <cluster> array must expand to real offsets."""
        path = tmp_path / "cluster.svd"
        path.write_text(
            "<device><name>X</name><size>0x20</size><peripherals><peripheral>"
            "<name>DMA1</name><baseAddress>0x40026000</baseAddress><registers><cluster>"
            "<dim>8</dim><dimIncrement>0x18</dimIncrement><name>ST%s</name>"
            "<addressOffset>0x10</addressOffset>"
            "<register><name>CR</name><addressOffset>0x0</addressOffset></register>"
            "<register><name>NDTR</name><addressOffset>0x4</addressOffset></register>"
            "</cluster></registers></peripheral></peripherals></device>"
        )
        dma = parse_svd(path).peripherals["DMA1"]
        names = {r.offset: r.name for r in dma.registers.values()}
        assert names[0x10] == "ST0_CR"
        assert names[0x14] == "ST0_NDTR"
        assert names[0x10 + 0x18] == "ST1_CR"

    def test_dim_arrays_expand(self):
        dev = parse_svd(F407)
        fsmc = dev.peripherals["FSMC"]
        names = {r.name for r in fsmc.registers.values()}
        assert "BTR1" in names and "BTR2" in names

    def test_fields_parsed(self):
        dev = parse_svd(F103)
        cr = dev.peripherals["RCC"].registers[0x00]
        names = {f.name for f in cr.fields}
        assert {"HSION", "HSIRDY", "PLLON", "PLLRDY"} <= names
        pllon = next(f for f in cr.fields if f.name == "PLLON")
        assert pllon.bit_offset == 24 and pllon.bit_width == 1
        assert pllon.extract(1 << 24) == 1

    def test_irq_numbers(self):
        dev = parse_svd(F103)
        irqs = dev.irq_names()
        # These are stable across the whole STM32 line.
        assert irqs[6] == "EXTI0"
        assert any("USART1" in name for name in irqs.values())

    def test_cache_roundtrip_is_equivalent(self):
        a = parse_svd(F103, use_cache=False)
        b = parse_svd(F103, use_cache=True)
        assert a.name == b.name
        assert set(a.peripherals) == set(b.peripherals)
        assert len(a.peripherals["RCC"].registers) == len(b.peripherals["RCC"].registers)

    def test_no_overlapping_peripheral_spans(self):
        for path in (F103, F407):
            dev = parse_svd(path)
            spans = sorted((p.base, p.base + p.size, p.name) for p in dev.peripherals.values())
            for (_, end_a, name_a), (start_b, _, name_b) in zip(spans, spans[1:]):
                assert end_a <= start_b, f"{name_a} overlaps {name_b} in {path.name}"


class TestConfig:
    def test_lookup_mcu_merges_family_defaults(self):
        info = lookup_mcu("stm32f103c8")
        assert info["family"] == "f1"
        assert info["core"] == "cortex-m3"
        assert info["fpu"] is False
        assert info["flash"] == 64 * 1024
        assert info["gpio"] == "f1"

        info = lookup_mcu("stm32f407vg")
        assert info["core"] == "cortex-m4"
        assert info["fpu"] is True
        assert info["ccm"] == 64 * 1024

    def test_partial_part_number_matches(self):
        """A full order code like stm32f103c8t6 should resolve."""
        assert lookup_mcu("stm32f103c8t6")["part"] == "stm32f103c8"

    def test_unknown_mcu_raises_helpfully(self):
        with pytest.raises(KeyError, match="unknown MCU"):
            lookup_mcu("stm32h743zi")

    def test_default_memory_map(self):
        regions = {r.name: r for r in default_regions(lookup_mcu("stm32f407vg"))}
        assert regions["FLASH"].start == 0x0800_0000
        assert regions["SRAM"].start == 0x2000_0000
        assert regions["CCM"].start == 0x1000_0000
        # F1 has no core-coupled memory.
        assert "CCM" not in {r.name for r in default_regions(lookup_mcu("stm32f103c8"))}

    def test_board_config_merges_onto_defaults(self):
        config = load_config(BOARDS / "bluepill" / "board.yaml")
        flash = config.flash_region
        assert flash.load == "demo.bin"
        assert flash.size == 64 * 1024      # supplied by the device database
        assert config.cpu.core == "cortex-m3"
        assert config.vector_table == 0x0800_0000

    def test_explicit_fields_win_over_database(self):
        config = Config.model_validate(
            {"mcu": "stm32f103c8", "regions": [{"name": "FLASH", "size": "16K"}]}
        )
        apply_mcu_defaults(config)
        assert config.flash_region.size == 16 * 1024

    def test_patch_shorthands(self):
        config = Config.model_validate(
            {
                "mcu": "stm32f103c8",
                "patches": [
                    {"start": 0x0800_1000, "ret": True},
                    {"start": 0x0800_2000, "nop": 2},
                    {"start": 0x0800_3000, "data": [0x01, 0x02]},
                    {"start": 0x0800_4000, "data": "0304"},
                ],
            }
        )
        assert config.patches[0].data == b"\x70\x47"          # bx lr
        assert config.patches[1].data == b"\x00\xbf\x00\xbf"  # nop; nop
        assert config.patches[2].data == b"\x01\x02"
        assert config.patches[3].data == b"\x03\x04"


class TestUtil:
    @pytest.mark.parametrize(
        "text,expected",
        [("0x4000_0000", 0x4000_0000), ("64K", 65536), ("2M", 2097152), ("42", 42), ("0b101", 5)],
    )
    def test_parse_int(self, text, expected):
        assert parse_int(text) == expected

    @pytest.mark.parametrize("text,expected", [("PA5", (0, 5)), ("pc13", (2, 13)), ("D12", (3, 12))])
    def test_parse_pin(self, text, expected):
        assert parse_pin(text) == expected

    @pytest.mark.parametrize("bad", ["PA16", "PZ0", "P", "hello"])
    def test_parse_pin_rejects_nonsense(self, bad):
        with pytest.raises(ValueError):
            parse_pin(bad)
