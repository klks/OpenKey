# SPDX-License-Identifier: GPL-3.0-or-later
"""CMSIS-SVD parsing.

The SVD file gives us every peripheral register address and bitfield for the
target MCU, which is what makes register-level tracing readable
(``addr=0x40020014 peri=GPIOA reg=BSRR BS4=1``) without hand-maintaining
address tables for each part.

Parsing a full ST SVD (the F407 one is 1.8 MB / ~1500 registers) costs a
second or two, so results are cached as a pickle keyed on the file hash.
"""

from __future__ import annotations

import logging
import pickle
import re
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field
from pathlib import Path

from .util import cache_dir, sha256_file

log = logging.getLogger(__name__)

# Bump when the dataclasses below change shape, to invalidate stale caches.
_CACHE_VERSION = 3


@dataclass(slots=True)
class Field:
    name: str
    bit_offset: int
    bit_width: int
    description: str = ""

    @property
    def mask(self) -> int:
        return ((1 << self.bit_width) - 1) << self.bit_offset

    def extract(self, value: int) -> int:
        return (value >> self.bit_offset) & ((1 << self.bit_width) - 1)


@dataclass(slots=True)
class Register:
    name: str
    offset: int
    size: int = 32
    access: str = "read-write"
    description: str = ""
    reset_value: int = 0
    fields: list[Field] = field(default_factory=list)

    def describe_value(self, value: int, only_nonzero: bool = True) -> str:
        """Render a register value as ``FIELD=v FIELD2=v`` for trace output."""
        parts = []
        for f in self.fields:
            v = f.extract(value)
            if only_nonzero and v == 0:
                continue
            parts.append(f"{f.name}={v:#x}" if f.bit_width > 4 else f"{f.name}={v}")
        return " ".join(parts)


@dataclass(slots=True)
class Interrupt:
    name: str
    value: int
    description: str = ""


@dataclass(slots=True)
class Peripheral:
    name: str
    base: int
    description: str = ""
    group: str = ""
    registers: dict[int, Register] = field(default_factory=dict)
    interrupts: list[Interrupt] = field(default_factory=list)

    @property
    def size(self) -> int:
        if not self.registers:
            return 0x400
        return max(off + max(1, r.size // 8) for off, r in self.registers.items())

    def register_at(self, offset: int) -> Register | None:
        return self.registers.get(offset)

    def reg_name(self, offset: int) -> str:
        reg = self.registers.get(offset)
        if reg is not None:
            return reg.name
        # Try the containing word, for sub-word accesses.
        reg = self.registers.get(offset & ~3)
        if reg is not None:
            return f"{reg.name}+{offset & 3}"
        return "????"


@dataclass(slots=True)
class Device:
    name: str
    description: str = ""
    cpu_name: str = ""
    fpu_present: bool = False
    mpu_present: bool = False
    nvic_prio_bits: int = 4
    peripherals: dict[str, Peripheral] = field(default_factory=dict)

    def irq_names(self) -> dict[int, str]:
        out: dict[int, str] = {}
        for p in self.peripherals.values():
            for irq in p.interrupts:
                out.setdefault(irq.value, irq.name)
        return out


# --------------------------------------------------------------------------
# Parsing
# --------------------------------------------------------------------------

_BITRANGE_RE = re.compile(r"\[(\d+):(\d+)\]")


def _text(node: ET.Element | None, tag: str, default: str = "") -> str:
    if node is None:
        return default
    child = node.find(tag)
    if child is None or child.text is None:
        return default
    return " ".join(child.text.split())


def _int(node: ET.Element | None, tag: str, default: int | None = None) -> int | None:
    raw = _text(node, tag)
    if not raw:
        return default
    return _parse_svd_int(raw, default)


def _parse_svd_int(raw: str, default: int | None = None) -> int | None:
    raw = raw.strip()
    try:
        if raw.startswith("#"):  # binary literal with don't-cares, e.g. #01xx
            return int(raw[1:].replace("x", "0").replace("X", "0"), 2)
        return int(raw, 0)
    except ValueError:
        return default


def _bool(node: ET.Element | None, tag: str, default: bool = False) -> bool:
    raw = _text(node, tag).lower()
    if not raw:
        return default
    return raw in ("true", "1", "yes")


def _dim_indices(node: ET.Element, count: int) -> list[str]:
    """Resolve <dimIndex> into the list of substitutions for '%s' in the name.

    The schema allows a numeric range (``0-3``), a LETTER range (``A-D``), or
    an explicit list. A letter range used to fall back to numbers, so
    ``GPIO%s`` with ``A-D`` produced GPIO0..GPIO3.
    """
    raw = _text(node, "dimIndex")
    if not raw:
        return [str(i) for i in range(count)]
    if "-" in raw and "," not in raw:
        lo, _, hi = (s.strip() for s in raw.partition("-"))
        if lo.isdigit() and hi.isdigit():
            return [str(i) for i in range(int(lo), int(hi) + 1)]
        if len(lo) == 1 and len(hi) == 1 and lo.isalpha() and hi.isalpha():
            return [chr(c) for c in range(ord(lo), ord(hi) + 1)]
    parts = [p.strip() for p in raw.split(",") if p.strip()]
    if len(parts) == count:
        return parts
    return [str(i) for i in range(count)]


#: The registerPropertiesGroup: set at device, peripheral, cluster or
#: register level, each level inheriting what the one above set.
_PROPERTY_TAGS = {"size": "size", "access": "access", "resetValue": "reset_value"}
_DEFAULT_PROPERTIES = {"size": 32, "access": "read-write", "reset_value": 0}


def _properties(node: ET.Element | None, inherited: dict) -> dict:
    """`inherited`, overridden by whatever `node` itself declares.

    Only register level was read before, so a peripheral that declared
    `<size>16</size>` once (as SVDs for 16-bit-register parts do) had every
    register come out 32 bits wide, and a device-wide `<resetValue>` was lost.
    """
    props = dict(inherited)
    if node is None:
        return props
    for tag, key in _PROPERTY_TAGS.items():
        if node.find(tag) is None:
            continue
        if key == "access":
            props[key] = _text(node, tag) or props[key]
        else:
            value = _int(node, tag)
            if value is not None:
                props[key] = value
    return props


def _parse_fields(reg_node: ET.Element) -> list[Field]:
    out: list[Field] = []
    fields_node = reg_node.find("fields")
    if fields_node is None:
        return out
    for fn in fields_node.findall("field"):
        name = _text(fn, "name")
        if not name:
            continue
        offset = _int(fn, "bitOffset")
        width = _int(fn, "bitWidth")
        if offset is None:
            bitrange = _text(fn, "bitRange")
            m = _BITRANGE_RE.match(bitrange) if bitrange else None
            if m:
                msb, lsb = int(m.group(1)), int(m.group(2))
                offset, width = lsb, msb - lsb + 1
            else:
                lsb, msb = _int(fn, "lsb"), _int(fn, "msb")
                if lsb is None or msb is None:
                    continue
                offset, width = lsb, msb - lsb + 1
        if width is None:
            width = 1
        if not (0 <= offset < 32):
            continue
        out.append(Field(name, offset, width, _text(fn, "description")))
    out.sort(key=lambda f: f.bit_offset)
    return out


def _parse_register(reg_node: ET.Element, base_offset: int, name_prefix: str,
                    props: dict | None = None,
                    siblings: dict[str, ET.Element] | None = None) -> list[Register]:
    """Parse one <register>, expanding a <dim> array into one Register per element.

    `props` are the inherited register properties. A register with
    `derivedFrom` takes everything it does not state itself from the named
    register -- a sibling, or `PERIPH.REG` via `siblings` -- which is how SVDs
    describe the second of two identical registers. That attribute used to be
    ignored, so such a register came out with no fields and a zero reset.
    """
    props = props if props is not None else dict(_DEFAULT_PROPERTIES)
    raw_name = _text(reg_node, "name")
    if not raw_name:
        return []
    source = None
    dfrom = reg_node.get("derivedFrom")
    if dfrom and siblings is not None:
        source = siblings.get(dfrom) or siblings.get(dfrom.rpartition(".")[2])
        if source is None:
            log.debug("register %s derives from unknown %s", raw_name, dfrom)
    if source is not None:
        props = _properties(source, props)
    props = _properties(reg_node, props)

    offset = _int(reg_node, "addressOffset", None)
    if offset is None:
        offset = _int(source, "addressOffset", 0) or 0
    size = props["size"] or 32
    access = props["access"]
    desc = _text(reg_node, "description") or _text(source, "description")
    reset = props["reset_value"] or 0
    fields = _parse_fields(reg_node)
    if not fields and source is not None:
        fields = _parse_fields(source)

    dim = _int(reg_node, "dim")
    if dim is None:
        name = name_prefix + raw_name.replace("[%s]", "").replace("%s", "")
        return [Register(name, base_offset + offset, size, access, desc, reset, fields)]

    increment = _int(reg_node, "dimIncrement", 4) or 4
    out = []
    for i, idx in enumerate(_dim_indices(reg_node, dim)):
        name = raw_name.replace("[%s]", idx).replace("%s", idx)
        out.append(
            Register(
                name_prefix + name,
                base_offset + offset + i * increment,
                size,
                access,
                desc,
                reset,
                # Fields are shared across array elements; copy so mutation is safe.
                list(fields),
            )
        )
    return out


def _parse_registers_container(node: ET.Element, base_offset: int, prefix: str,
                               props: dict | None = None,
                               outer: dict[str, ET.Element] | None = None) -> list[Register]:
    """Walk <registers>/<cluster>, flattening clusters into prefixed register names.

    `props` carries the inherited register properties down; each cluster
    may override them for what it contains.
    """
    props = props if props is not None else dict(_DEFAULT_PROPERTIES)
    # Registers a `derivedFrom` may name: this level's, then the enclosing
    # levels' (and qualified `PERIPH.REG` names, which the caller supplies).
    siblings = dict(outer or {})
    for child in node:
        if child.tag == "register" and _text(child, "name"):
            siblings[_text(child, "name")] = child
    out: list[Register] = []
    for child in node:
        if child.tag == "register":
            out.extend(_parse_register(child, base_offset, prefix, props, siblings))
        elif child.tag == "cluster":
            cl_props = _properties(child, props)
            cl_name = _text(child, "name")
            cl_offset = _int(child, "addressOffset", 0) or 0
            dim = _int(child, "dim")
            if dim is None:
                sub = cl_name.replace("[%s]", "").replace("%s", "")
                out.extend(
                    _parse_registers_container(
                        child, base_offset + cl_offset,
                        f"{prefix}{sub}_" if sub else prefix, cl_props, siblings,
                    )
                )
            else:
                increment = _int(child, "dimIncrement", 4) or 4
                for i, idx in enumerate(_dim_indices(child, dim)):
                    sub = cl_name.replace("[%s]", idx).replace("%s", idx)
                    out.extend(
                        _parse_registers_container(
                            child,
                            base_offset + cl_offset + i * increment,
                            f"{prefix}{sub}_", cl_props, siblings,
                        )
                    )
    return out


def _parse_interrupts(node: ET.Element) -> list[Interrupt]:
    out = []
    for irq in node.findall("interrupt"):
        name = _text(irq, "name")
        value = _int(irq, "value")
        if name and value is not None:
            out.append(Interrupt(name, value, _text(irq, "description")))
    return out


def _parse_device(root: ET.Element) -> Device:
    cpu = root.find("cpu")
    device = Device(
        name=_text(root, "name", "unknown"),
        description=_text(root, "description"),
        cpu_name=_text(cpu, "name") if cpu is not None else "",
        fpu_present=_bool(cpu, "fpuPresent"),
        mpu_present=_bool(cpu, "mpuPresent"),
        nvic_prio_bits=_int(cpu, "nvicPrioBits", 4) or 4,
    )

    peripherals_node = root.find("peripherals")
    if peripherals_node is None:
        return device
    device_props = _properties(root, _DEFAULT_PROPERTIES)

    # First pass: every peripheral by name, expanding peripheral-level <dim>
    # arrays (TIM%s with dimIndex 2-5 is four peripherals 0x400 apart) --
    # which used to become one peripheral literally named "TIM%s".
    raw_nodes: dict[str, ET.Element] = {}
    bases: dict[str, int] = {}
    derived: dict[str, str] = {}
    order: list[str] = []

    for pn in peripherals_node.findall("peripheral"):
        raw_name = _text(pn, "name")
        if not raw_name:
            continue
        base = _int(pn, "baseAddress", 0) or 0
        dim = _int(pn, "dim")
        if dim is None:
            instances = [(raw_name.replace("[%s]", "").replace("%s", ""), base)]
        else:
            increment = _int(pn, "dimIncrement", 0x400) or 0x400
            instances = [(raw_name.replace("[%s]", idx).replace("%s", idx), base + i * increment)
                         for i, idx in enumerate(_dim_indices(pn, dim))]
        for name, inst_base in instances:
            order.append(name)
            raw_nodes[name] = pn
            bases[name] = inst_base
            dfrom = pn.get("derivedFrom")
            if dfrom:
                derived[name] = dfrom

    # Every register node by `PERIPH.REG`, for register-level derivedFrom
    # that names another peripheral's register.
    qualified: dict[str, ET.Element] = {}
    for name, pn in raw_nodes.items():
        regs_node = pn.find("registers")
        if regs_node is not None:
            for rn in regs_node.iter("register"):
                if _text(rn, "name"):
                    qualified[f"{name}.{_text(rn, 'name')}"] = rn

    def peripheral_props(name: str, seen: frozenset = frozenset()) -> dict:
        """A derived peripheral inherits its base's register properties."""
        source = derived.get(name)
        inherited = device_props
        if source in raw_nodes and source not in seen:
            inherited = peripheral_props(source, seen | {name})
        return _properties(raw_nodes[name], inherited)

    resolved: dict[str, dict[int, Register]] = {}

    def registers_of(name: str, seen: frozenset = frozenset()) -> dict[int, Register]:
        """The base's registers (derivedFrom, followed as a chain), then this
        peripheral's own on top. A derived peripheral that also declared
        registers used to get ONLY its own and lose everything inherited."""
        if name in resolved:
            return resolved[name]
        by_offset: dict[int, Register] = {}
        source = derived.get(name)
        if source is not None:
            if source in seen or source not in raw_nodes:
                log.warning("peripheral %s derives from %s %s", name,
                            "circularly" if source in seen else "unknown", source)
            else:
                by_offset.update(registers_of(source, seen | {name}))
        regs_node = raw_nodes[name].find("registers")
        if regs_node is not None:
            own: dict[int, Register] = {}
            for r in _parse_registers_container(regs_node, 0, "",
                                                peripheral_props(name), qualified):
                # On collisions keep the first definition; SVDs sometimes
                # describe one address twice for different modes (CAN FIFOs).
                own.setdefault(r.offset, r)
            by_offset.update(own)
        resolved[name] = by_offset
        return by_offset

    for name in order:
        pn = raw_nodes[name]
        source_node = raw_nodes.get(derived.get(name, name), pn)
        device.peripherals[name] = Peripheral(
            name=name,
            base=bases[name],
            description=_text(pn, "description") or _text(source_node, "description"),
            group=_text(pn, "groupName") or _text(source_node, "groupName"),
            registers=dict(registers_of(name)),
            interrupts=_parse_interrupts(pn),
        )

    return device


def parse_svd(path: str | Path, use_cache: bool = True) -> Device:
    """Parse an SVD file into a :class:`Device`, memoised on disk by content hash."""
    path = Path(path)
    if not path.is_file():
        raise FileNotFoundError(f"SVD file not found: {path}")

    cache_file: Path | None = None
    if use_cache:
        # Keyed on the parser as well as the file: a change to how SVDs are
        # read must not be answered from a pickle the old parser wrote, and
        # relying on someone to bump _CACHE_VERSION by hand is how it would be.
        digest = sha256_file(path)
        parser = sha256_file(Path(__file__))[:12]
        cache_file = cache_dir() / f"svd-{_CACHE_VERSION}-{parser}-{digest[:32]}.pickle"
        if cache_file.is_file():
            try:
                with open(cache_file, "rb") as f:
                    device = pickle.load(f)
                log.debug("loaded SVD %s from cache", path.name)
                return device
            except Exception as exc:  # corrupt/incompatible cache: reparse
                log.debug("ignoring unusable SVD cache %s: %s", cache_file.name, exc)

    log.debug("parsing SVD %s", path)
    root = ET.parse(path).getroot()
    device = _parse_device(root)
    log.debug(
        "parsed SVD %s: %d peripherals, %d registers",
        device.name,
        len(device.peripherals),
        sum(len(p.registers) for p in device.peripherals.values()),
    )

    if cache_file is not None:
        try:
            tmp = cache_file.with_suffix(".tmp")
            with open(tmp, "wb") as f:
                pickle.dump(device, f, protocol=pickle.HIGHEST_PROTOCOL)
            tmp.replace(cache_file)
        except Exception as exc:
            log.debug("could not write SVD cache: %s", exc)

    return device
