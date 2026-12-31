# SPDX-License-Identifier: GPL-3.0-or-later
"""CMSIS-SVD features ST's own files do not use, but other vendors' do.

Every vendored ST SVD parses identically before and after these (checked
register by register), so each feature here gets its own small document,
written from the CMSIS-SVD schema rather than from the parser.
"""

from __future__ import annotations

import xml.etree.ElementTree as ET

from stm32emu.svd import _parse_device, parse_svd


def device(peripherals: str, header: str = "") -> object:
    return _parse_device(ET.fromstring(
        f"<device><name>TEST</name>{header}<peripherals>{peripherals}</peripherals></device>"
    ))


def test_register_properties_are_inherited():
    d = device(
        """
        <peripheral><name>P</name><baseAddress>0x40000000</baseAddress>
          <size>16</size><resetValue>0x1234</resetValue>
          <registers>
            <register><name>A</name><addressOffset>0</addressOffset></register>
            <cluster><name>C</name><addressOffset>0x10</addressOffset>
              <access>read-only</access>
              <register><name>B</name><addressOffset>0</addressOffset></register>
            </cluster>
            <register><name>D</name><addressOffset>4</addressOffset><size>32</size></register>
          </registers>
        </peripheral>""",
        header="<access>write-only</access>",
    )
    regs = d.peripherals["P"].registers
    assert (regs[0].size, regs[0].reset_value, regs[0].access) == (16, 0x1234, "write-only")
    assert regs[0x10].access == "read-only", "a cluster overrides for what it holds"
    assert regs[4].size == 32, "and a register overrides everything"


def test_letter_dim_index():
    d = device("""
        <peripheral><name>P</name><baseAddress>0</baseAddress><registers>
          <register><dim>3</dim><dimIncrement>4</dimIncrement><dimIndex>A-C</dimIndex>
            <name>CH%s</name><addressOffset>0</addressOffset></register>
        </registers></peripheral>""")
    assert [r.name for r in d.peripherals["P"].registers.values()] == ["CHA", "CHB", "CHC"]


def test_a_derived_peripheral_keeps_the_bases_registers():
    d = device("""
        <peripheral><name>BASE</name><baseAddress>0x100</baseAddress><registers>
          <register><name>CR</name><addressOffset>0</addressOffset></register>
          <register><name>SR</name><addressOffset>4</addressOffset></register>
        </registers></peripheral>
        <peripheral derivedFrom="BASE"><name>MORE</name><baseAddress>0x200</baseAddress>
          <registers>
            <register><name>EXTRA</name><addressOffset>8</addressOffset></register>
            <register><name>SR2</name><addressOffset>4</addressOffset></register>
          </registers></peripheral>""")
    regs = {off: r.name for off, r in d.peripherals["MORE"].registers.items()}
    assert regs == {0: "CR", 4: "SR2", 8: "EXTRA"}
    assert d.peripherals["MORE"].base == 0x200


def test_register_derived_from_a_sibling_and_another_peripheral():
    d = device("""
        <peripheral><name>A</name><baseAddress>0</baseAddress><registers>
          <register><name>R1</name><addressOffset>0</addressOffset>
            <resetValue>0x55</resetValue>
            <fields><field><name>EN</name><bitOffset>0</bitOffset><bitWidth>1</bitWidth></field></fields>
          </register>
          <register derivedFrom="R1"><name>R2</name><addressOffset>4</addressOffset></register>
        </registers></peripheral>
        <peripheral><name>B</name><baseAddress>0x100</baseAddress><registers>
          <register derivedFrom="A.R1"><name>R3</name><addressOffset>0</addressOffset></register>
        </registers></peripheral>""")
    r2 = d.peripherals["A"].registers[4]
    assert (r2.name, r2.reset_value, [f.name for f in r2.fields]) == ("R2", 0x55, ["EN"])
    r3 = d.peripherals["B"].registers[0]
    assert (r3.reset_value, [f.name for f in r3.fields]) == (0x55, ["EN"])


def test_peripheral_dim_arrays():
    d = device("""
        <peripheral><dim>3</dim><dimIncrement>0x400</dimIncrement><dimIndex>2-4</dimIndex>
          <name>TIM%s</name><baseAddress>0x40000000</baseAddress><registers>
            <register><name>CR1</name><addressOffset>0</addressOffset></register>
          </registers></peripheral>""")
    assert {n: p.base for n, p in d.peripherals.items()} == {
        "TIM2": 0x4000_0000, "TIM3": 0x4000_0400, "TIM4": 0x4000_0800}
    assert d.peripherals["TIM4"].registers[0].name == "CR1"


def test_the_cache_is_keyed_on_the_parser(tmp_path, monkeypatch):
    """A parser change must not be answered from a pickle the old parser
    wrote: the key includes a hash of svd.py itself."""
    import stm32emu.svd as svd_mod

    monkeypatch.setattr(svd_mod, "cache_dir", lambda: tmp_path)
    path = tmp_path / "t.svd"
    path.write_text("<device><name>T</name><peripherals/></device>")
    parse_svd(path)
    names = [p.name for p in tmp_path.glob("svd-*.pickle")]
    parser = svd_mod.sha256_file(svd_mod.Path(svd_mod.__file__))[:12]
    assert len(names) == 1 and parser in names[0]
