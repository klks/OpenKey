# SPDX-License-Identifier: GPL-3.0-or-later
"""Run a loop that only waits without emulating it.

At a chunk boundary the loop at PC is interpreted: one warm-up pass, then one
pass in which every register and memory word is followed symbolically.  It is
accepted only if each of them ends the pass either unchanged or moved by a
constant step, every branch stays on the same path for a computable number of
passes, and every MMIO access is declared harmless by its peripheral.  After
that each chunk costs one `pump()`: PC, registers, flags and stack words at any
instruction are worked out, not executed.  Anything that changes an input of
the loop (a status flag, a RAM word, an interrupt) ends it, and real execution
carries on from the materialised state.

Only a small Thumb subset is understood.  Anything else is refused, which costs
speed and nothing more.
"""

from __future__ import annotations

from capstone import CS_ARCH_ARM, CS_MODE_MCLASS, CS_MODE_THUMB, Cs
from capstone import arm_const as cs
from unicorn import (
    UC_HOOK_BLOCK,
    UC_HOOK_CODE,
    UC_HOOK_MEM_FETCH,
    UC_HOOK_MEM_READ,
    UC_HOOK_MEM_READ_AFTER,
    UC_HOOK_MEM_WRITE,
    UcError,
)
from unicorn import arm_const as ac

MASK = 0xFFFF_FFFF
SIGN = 0x8000_0000

#: Instructions in one pass of a loop worth skipping, and in the warm-up.
MAX_BODY = 64
MAX_WARMUP = 128
#: Passes left to real execution before a branch changes its mind.
MARGIN = 2
#: Chunks to wait, at most, before looking again after a refusal.
MAX_BACKOFF = 8
#: RAM a loop may write: CCM and SRAM.
RAM_START, RAM_END = 0x1000_0000, 0x3FFF_FFFF

SP, LR = 13, 14
UC_REGS = [ac.UC_ARM_REG_R0 + i for i in range(13)] + [ac.UC_ARM_REG_SP, ac.UC_ARM_REG_LR]

CS_REGS = {getattr(cs, f"ARM_REG_R{i}"): i for i in range(13)}
CS_REGS.update({cs.ARM_REG_SP: SP, cs.ARM_REG_LR: LR, cs.ARM_REG_PC: 15})

#: Condition -> which of N, Z, C, V it reads.
NZ, C_, V_ = 1, 2, 4


class Refused(Exception):
    pass


class HookTracker:
    """Remembers where the code, block and memory hooks are.

    A loop is only skipped if none of them could have seen it run.
    """

    def __init__(self, uc):
        self.hooks: dict[int, tuple[int, int, int]] = {}
        add, delete = uc.hook_add, uc.hook_del

        def hook_add(htype, callback, user_data=None, begin=1, end=0, *rest, **kw):
            handle = add(htype, callback, user_data, begin, end, *rest, **kw)
            if htype & CODE_HOOKS or htype & MEM_HOOKS:
                self.hooks[handle] = (htype, begin, end)
            return handle

        def hook_del(handle):
            delete(handle)
            self.hooks.pop(handle, None)

        uc.hook_add, uc.hook_del = hook_add, hook_del

    def sees(self, kinds: int, start: int, stop: int) -> bool:
        for htype, begin, end in self.hooks.values():
            if htype & kinds and (begin > end or (start <= end and stop > begin)):
                return True
        return False


CODE_HOOKS = UC_HOOK_CODE | UC_HOOK_BLOCK
MEM_HOOKS = UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE | UC_HOOK_MEM_FETCH | UC_HOOK_MEM_READ_AFTER


# -- values and flags ---------------------------------------------------------
#
# A value is (var, off, conc): register or memory cell `var` as it was at the
# start of the pass, plus `off`; var None for a constant.  `conc` is what it is
# now.


def const(v: int) -> tuple:
    v &= MASK
    return (None, v, v)


def add_const(value: tuple, k: int) -> tuple:
    var, off, conc = value
    return (var, (off + k) & MASK, (conc + k) & MASK)


def nzcv(src: tuple, a: int, b: int) -> int:
    """Flags from one source as a 4-bit NZCV."""
    kind = src[0]
    if kind == "sub":
        r = (a - b) & MASK
        c = a >= b
        v = ((a ^ b) & (a ^ r) & SIGN) != 0
    elif kind == "add":
        r = (a + b) & MASK
        c = a + b > MASK
        v = (~(a ^ b) & (a ^ r) & SIGN) != 0
    else:                                   # "res": N and Z only
        r, c, v = a, 0, 0
    return ((r >> 31) << 3) | ((r == 0) << 2) | (int(c) << 1) | int(v)


def condition(cc: int, f: int) -> bool:
    n, z, c, v = f >> 3 & 1, f >> 2 & 1, f >> 1 & 1, f & 1
    return {
        cs.ARM_CC_EQ: z == 1, cs.ARM_CC_NE: z == 0,
        cs.ARM_CC_HS: c == 1, cs.ARM_CC_LO: c == 0,
        cs.ARM_CC_MI: n == 1, cs.ARM_CC_PL: n == 0,
        cs.ARM_CC_VS: v == 1, cs.ARM_CC_VC: v == 0,
        cs.ARM_CC_HI: c == 1 and z == 0, cs.ARM_CC_LS: c == 0 or z == 1,
        cs.ARM_CC_GE: n == v, cs.ARM_CC_LT: n != v,
        cs.ARM_CC_GT: z == 0 and n == v, cs.ARM_CC_LE: z == 1 or n != v,
    }[cc]


USES = {
    cs.ARM_CC_EQ: NZ, cs.ARM_CC_NE: NZ, cs.ARM_CC_MI: NZ, cs.ARM_CC_PL: NZ,
    cs.ARM_CC_HS: C_, cs.ARM_CC_LO: C_, cs.ARM_CC_VS: V_, cs.ARM_CC_VC: V_,
    cs.ARM_CC_HI: NZ | C_, cs.ARM_CC_LS: NZ | C_,
    cs.ARM_CC_GE: NZ | V_, cs.ARM_CC_LT: NZ | V_,
    cs.ARM_CC_GT: NZ | V_, cs.ARM_CC_LE: NZ | V_,
}


def steps_within(start: int, step: int, edges) -> int:
    """Largest k with no `edge` hit or crossed by start + i*step, i <= k."""
    up = step < SIGN
    size = step if up else (-step) & MASK
    best = MASK
    for edge in edges:
        distance = ((edge - start) if up else (start - edge)) & MASK
        best = min(best, (distance - 1) // size if distance else 0)
    return best


# -- decoding -----------------------------------------------------------------


class Decoder:
    def __init__(self):
        self.md = Cs(CS_ARCH_ARM, CS_MODE_THUMB | CS_MODE_MCLASS)
        self.md.detail = True
        self.cache: dict[int, tuple] = {}

    def at(self, uc, pc: int) -> tuple:
        """(bytes, instruction) at pc; decoded again if the bytes changed."""
        hit = self.cache.get(pc)
        if hit is not None and bytes(uc.mem_read(pc, len(hit[0]))) == hit[0]:
            return hit
        try:
            raw = bytes(uc.mem_read(pc, 4))
        except UcError:
            raw = bytes(uc.mem_read(pc, 2))
        insn = next(self.md.disasm(raw, pc, 1), None)
        if insn is None:
            raise Refused("undecodable")
        hit = self.cache[pc] = (raw[:insn.size], insn)
        return hit


ALU = {
    cs.ARM_INS_AND: lambda a, b: a & b,
    cs.ARM_INS_ORR: lambda a, b: a | b,
    cs.ARM_INS_EOR: lambda a, b: a ^ b,
    cs.ARM_INS_BIC: lambda a, b: a & ~b,
}
EXTEND = {
    cs.ARM_INS_UXTB: (8, False), cs.ARM_INS_UXTH: (16, False),
    cs.ARM_INS_SXTB: (8, True), cs.ARM_INS_SXTH: (16, True),
}
LOADS = {cs.ARM_INS_LDR: 4, cs.ARM_INS_LDRH: 2, cs.ARM_INS_LDRB: 1}
STORES = {cs.ARM_INS_STR: 4, cs.ARM_INS_STRH: 2, cs.ARM_INS_STRB: 1}
BARRIERS = (cs.ARM_INS_NOP, cs.ARM_INS_DMB, cs.ARM_INS_DSB, cs.ARM_INS_ISB, cs.ARM_INS_HINT)


class Machine:
    """One pass of the interpreter.  Nothing it does reaches the emulator."""

    def __init__(self, skipper, regs, flags, mem, bits):
        self.skipper = skipper
        self.uc = skipper.uc
        self.regs = regs                        # 15 values
        self.flags = flags                      # [nz, c, v] as (source, a, b)
        self.bits = bits                        # current NZCV
        self.base_mem = mem                     # earlier writes, not yet real
        self.mem: dict = {}                     # this pass's writes
        self.cells: dict = {}                   # every cell touched: (addr, size) -> first value
        self.fixed: set = set()                 # vars that must not move
        self.path: list = []
        self.effects: list = []                 # per instruction: (regs, cells, flags, kick)
        self.branches: list = []                # (flags or value, condition)
        self.inputs: list = []                  # (peripheral, offset, size, value)
        self.kicks: list = []                   # (peripheral, offset, value)
        self.touched: list = []                 # (addr, size, write)

    def fix(self, value: tuple) -> int:
        """Use a value some way other than add/subtract a constant."""
        if value[0] is not None:
            self.fixed.add(value[0])
        return value[2]

    # -- operands

    def operand(self, insn, op, carry=False):
        if op.type == cs.ARM_OP_IMM:
            return const(op.imm)
        if op.type != cs.ARM_OP_REG:
            raise Refused("operand")
        n = CS_REGS.get(op.reg)
        if n is None:
            raise Refused("register")
        value = const(insn.address + 4) if n == 15 else self.regs[n]
        if op.shift.type != cs.ARM_SFT_INVALID and op.shift.value:
            raise Refused("shifted operand")
        return value

    def reg(self, op) -> int:
        n = CS_REGS.get(op.reg)
        if n is None or n == 15:
            raise Refused("destination")
        return n

    def set_reg(self, n, value, out):
        self.regs[n] = value
        out.append((n, value))

    # -- memory

    def address(self, insn, op) -> int:
        mem = op.mem
        if op.shift.type != cs.ARM_SFT_INVALID and op.shift.type != cs.ARM_SFT_LSL:
            raise Refused("addressing")
        if mem.base == cs.ARM_REG_PC:
            addr = ((insn.address + 4) & ~3) + mem.disp
        else:
            addr = self.fix(self.regs[CS_REGS[mem.base]]) + mem.disp
        if mem.index:
            index = self.fix(self.regs[CS_REGS[mem.index]])
            shift = op.shift.value if op.shift.type == cs.ARM_SFT_LSL else mem.lshift
            addr += -(index << shift) if op.subtracted else index << shift
        addr &= MASK
        return addr

    def load(self, addr: int, size: int) -> tuple:
        if addr % size:
            raise Refused("unaligned")
        if self.skipper.is_mmio(addr):
            periph, offset = self.skipper.register(addr, size)
            value = periph.read(self.skipper.system, offset, 4) & (MASK >> (32 - 8 * size))
            self.inputs.append((periph, offset, size, value))
            return const(value)
        self.touched.append((addr, size, False))
        cell = (addr, size)
        if cell in self.mem:
            return self.mem[cell]
        if cell in self.base_mem:
            value = self.base_mem[cell]
        else:
            value = const(int.from_bytes(self.uc.mem_read(addr, size), "little"))
        value = (cell, 0, value[2])
        self.cells[cell] = value[2]
        return value

    def store(self, addr: int, size: int, value: tuple, out_cells: list):
        if addr % size:
            raise Refused("unaligned")
        if size != 4:
            value = const(self.fix(value) & (MASK >> (32 - 8 * size)))
        if self.skipper.is_mmio(addr):
            periph, offset = self.skipper.register(addr, size, write=True)
            data = self.fix(value)
            if periph.repeat_write(offset, data, 0) is False:
                raise Refused("MMIO write")
            self.kicks.append((periph, offset, data))
            return (periph, offset, data)
        if not RAM_START <= addr <= RAM_END:
            raise Refused("store outside RAM")
        self.touched.append((addr, size, True))
        cell = (addr, size)
        if cell not in self.cells:
            old = self.base_mem.get(cell)
            if old is None:
                old = const(int.from_bytes(self.uc.mem_read(addr, size), "little"))
            self.cells[cell] = old[2]
        self.mem[cell] = value
        out_cells.append((cell, value))
        return None

    # -- one instruction

    def step(self, pc: int) -> int:
        raw, insn = self.skipper.decoder.at(self.uc, pc)
        nxt = pc + insn.size
        ins, ops, cc = insn.id, insn.operands, insn.cc
        regs_out: list = []
        cells_out: list = []
        kick = None
        flags_out = None
        branch = ins in (cs.ARM_INS_B, cs.ARM_INS_CBZ, cs.ARM_INS_CBNZ)
        if ins == cs.ARM_INS_IT or (not branch and cc not in (cs.ARM_CC_AL, cs.ARM_CC_INVALID)):
            raise Refused("conditional instruction")
        if insn.writeback and ins not in (cs.ARM_INS_PUSH, cs.ARM_INS_POP):
            raise Refused("writeback")
        self.path.append((pc, insn.size))

        if ins in LOADS:
            if len(ops) != 2 or ops[1].type != cs.ARM_OP_MEM:
                raise Refused("load form")
            value = self.load(self.address(insn, ops[1]), LOADS[ins])
            self.set_reg(self.reg(ops[0]), value, regs_out)
        elif ins in STORES:
            if len(ops) != 2 or ops[1].type != cs.ARM_OP_MEM:
                raise Refused("store form")
            value = self.operand(insn, ops[0])
            kick = self.store(self.address(insn, ops[1]), STORES[ins], value, cells_out)
        elif ins in (cs.ARM_INS_ADD, cs.ARM_INS_SUB, cs.ARM_INS_CMP, cs.ARM_INS_CMN):
            sub = ins in (cs.ARM_INS_SUB, cs.ARM_INS_CMP)
            compare = ins in (cs.ARM_INS_CMP, cs.ARM_INS_CMN)
            if compare:
                a, b = self.operand(insn, ops[0]), self.operand(insn, ops[1])
            elif len(ops) == 2:
                a, b = self.operand(insn, ops[0]), self.operand(insn, ops[1])
            else:
                a, b = self.operand(insn, ops[1]), self.operand(insn, ops[2])
            if not compare:
                if b[0] is None:
                    result = add_const(a, -b[2] if sub else b[2])
                elif a[0] is None and not sub:
                    result = add_const(b, a[2])
                else:
                    result = const(self.fix(a) - self.fix(b) if sub else self.fix(a) + self.fix(b))
                self.set_reg(self.reg(ops[0]), result, regs_out)
            if compare or insn.update_flags:
                source = ("sub" if sub else "add",)
                flags_out = [(source, a, b)] * 3
        elif ins in (cs.ARM_INS_MOV, cs.ARM_INS_MOVW, cs.ARM_INS_MVN):
            value = self.operand(insn, ops[1])
            if ins == cs.ARM_INS_MVN:
                value = const(~self.fix(value))
            self.set_reg(self.reg(ops[0]), value, regs_out)
            if insn.update_flags:
                flags_out = [(("res",), value, const(0)), self.flags[1], self.flags[2]]
        elif ins == cs.ARM_INS_MOVT:
            n = self.reg(ops[0])
            low = self.fix(self.regs[n]) & 0xFFFF
            self.set_reg(n, const(low | (ops[1].imm << 16)), regs_out)
        elif ins in ALU or ins == cs.ARM_INS_TST:
            if ins == cs.ARM_INS_TST:
                a, b = self.operand(insn, ops[0]), self.operand(insn, ops[1])
                op = ALU[cs.ARM_INS_AND]
            else:
                a = self.operand(insn, ops[len(ops) - 2])
                b = self.operand(insn, ops[-1])
                op = ALU[ins]
            if ops[-1].type == cs.ARM_OP_IMM and insn.update_flags and ops[-1].imm > 0xFF:
                raise Refused("rotated immediate sets carry")
            result = const(op(self.fix(a), self.fix(b)))
            if ins != cs.ARM_INS_TST:
                self.set_reg(self.reg(ops[0]), result, regs_out)
            if ins == cs.ARM_INS_TST or insn.update_flags:
                flags_out = [(("res",), result, const(0)), self.flags[1], self.flags[2]]
        elif ins in (cs.ARM_INS_LSL, cs.ARM_INS_LSR, cs.ARM_INS_ASR):
            if len(ops) != 3 or ops[2].type != cs.ARM_OP_IMM:
                raise Refused("shift form")
            x = self.fix(self.operand(insn, ops[1]))
            n = ops[2].imm
            if not 0 < n < 32:
                raise Refused("shift amount")
            if ins == cs.ARM_INS_LSL:
                result, carry = x << n, x >> (32 - n) & 1
            else:
                carry = x >> (n - 1) & 1
                if ins == cs.ARM_INS_ASR and x & SIGN:
                    x -= 1 << 32
                result = x >> n
            result = const(result)
            self.set_reg(self.reg(ops[0]), result, regs_out)
            if insn.update_flags:
                carried = (("sub",), const(carry), const(1))    # C = carry
                flags_out = [(("res",), result, const(0)), carried, self.flags[2]]
        elif ins in EXTEND:
            width, signed = EXTEND[ins]
            x = self.fix(self.operand(insn, ops[1])) & ((1 << width) - 1)
            if signed and x >> (width - 1):
                x -= 1 << width
            self.set_reg(self.reg(ops[0]), const(x), regs_out)
        elif ins == cs.ARM_INS_UBFX:
            x = self.fix(self.operand(insn, ops[1]))
            lsb, width = ops[2].imm, ops[3].imm
            self.set_reg(self.reg(ops[0]), const((x >> lsb) & ((1 << width) - 1)), regs_out)
        elif ins == cs.ARM_INS_PUSH:
            sp = self.regs[SP]
            base = self.fix(sp) - 4 * len(ops)
            for i, op in enumerate(ops):
                self.store(base + 4 * i, 4, self.operand(insn, op), cells_out)
            self.set_reg(SP, add_const(sp, -4 * len(ops)), regs_out)
        elif ins == cs.ARM_INS_POP:
            sp = self.regs[SP]
            base = self.fix(sp)
            self.set_reg(SP, add_const(sp, 4 * len(ops)), regs_out)
            for i, op in enumerate(ops):
                value = self.load(base + 4 * i, 4)
                if op.reg == cs.ARM_REG_PC:
                    nxt = self.target(value)
                else:
                    self.set_reg(self.reg(op), value, regs_out)
        elif ins == cs.ARM_INS_B:
            taken = True
            if cc not in (cs.ARM_CC_AL, cs.ARM_CC_INVALID):
                need = USES[cc]
                taken = condition(cc, self.bits)
                self.branches.append(("flags", list(self.flags), need))
            if taken:
                nxt = ops[0].imm
        elif ins in (cs.ARM_INS_CBZ, cs.ARM_INS_CBNZ):
            value = self.operand(insn, ops[0])
            self.branches.append(("zero", value, 0))
            if (value[2] == 0) == (ins == cs.ARM_INS_CBZ):
                nxt = ops[1].imm
        elif ins == cs.ARM_INS_BL:
            self.set_reg(LR, const(nxt | 1), regs_out)
            nxt = ops[0].imm
        elif ins == cs.ARM_INS_BX:
            nxt = self.target(self.operand(insn, ops[0]))
        elif ins not in BARRIERS:
            raise Refused(insn.mnemonic)

        if flags_out is not None:
            self.flags = flags_out
            for i, bit in enumerate((0b1100, 0b0010, 0b0001)):
                source, a, b = flags_out[i]
                if source[0] != "head":
                    self.bits = (self.bits & ~bit) | (nzcv(source, a[2], b[2]) & bit)
        self.effects.append((regs_out, cells_out, flags_out, kick))
        return nxt

    def target(self, value: tuple) -> int:
        addr = self.fix(value)
        if not addr & 1 or addr >= 0xF000_0000:
            raise Refused("branch target")
        return addr & ~1


# -- the plan -----------------------------------------------------------------


class Plan:
    """A proven wait loop: the state any number of instructions ahead."""

    def __init__(self, skipper, warm: Machine, body: Machine, head: int):
        self.skipper = skipper
        self.head = head
        self.warm_len = len(warm.path)
        self.path = body.path
        self.length = len(body.path)
        self.effects = body.effects
        self.inputs = warm.inputs + body.inputs
        self.warm_kicks = warm.kicks
        self.body_kicks = [e[3] for e in body.effects]

        cells = dict(warm.cells)
        cells.update(body.cells)
        self.check_disjoint(warm, body)

        # Value of every var at the start of pass 0.
        start_regs = [v[2] for v in warm.regs]
        self.start = dict(enumerate(start_regs))
        for cell in cells:
            value = warm.mem.get(cell)
            self.start[cell] = value[2] if value is not None else cells[cell]
        for cell in body.cells:
            if cell not in self.start:
                self.start[cell] = body.cells[cell]

        end = dict(enumerate(body.regs))
        end.update(body.mem)
        self.step = self.solve(end, body.fixed)
        self.written = set(warm.mem) | set(body.mem)

        self.head_flags = self.close_flags(body)
        self.horizon = self.find_horizon(body)

        # What the emulator currently holds, so only differences are written.
        self.real = dict(enumerate(skipper.read_regs()))
        for cell in cells:
            addr, size = cell
            self.real[cell] = int.from_bytes(skipper.uc.mem_read(addr, size), "little")
        self.real_bits = warm.entry_bits
        self.apsr = warm.apsr

        self.pcs = dict(warm.path + body.path)
        #: The loop's code as contiguous runs (it may call far away).
        self.runs: list = []
        for pc, size in sorted(self.pcs.items()):
            if self.runs and pc <= self.runs[-1][1]:
                self.runs[-1][1] = pc + size
            else:
                self.runs.append([pc, pc + size])
        self.code = [(a, b - a, bytes(skipper.uc.mem_read(a, b - a))) for a, b in self.runs]
        self.touched = warm.touched + body.touched
        #: Cells to watch for a change made behind the loop's back.
        self.watch = sorted({(a, s) for a, s, _ in self.touched})
        self.applied_kicks = 0

    def check_disjoint(self, warm, body):
        written = [(a, a + s) for a, s, w in warm.touched + body.touched if w]
        for addr, size, _ in warm.touched + body.touched:
            for lo, hi in written:
                if addr < hi and addr + size > lo and (addr, addr + size) != (lo, hi):
                    raise Refused("overlapping accesses")

    def solve(self, end, fixed):
        """How far every var moves per pass."""
        start, step = self.start, {}

        def solve_one(var, seen):
            if var in step:
                return step[var]
            value = end.get(var)
            if value is None:
                step[var] = 0
                return 0
            source, off, _ = value
            if source is None:
                move = 0
                if off != start[var]:
                    raise Refused("not steady")
            elif source == var:
                move = off
            else:
                if source in seen:
                    raise Refused("cyclic")
                move = solve_one(source, seen | {var})
                if (start[source] + off - start[var]) & MASK != move:
                    raise Refused("not steady")
            step[var] = move
            return move

        for var in list(end):
            solve_one(var, {var})
        for var in fixed:
            if step.get(var):
                raise Refused("moving value used")
        for var, move in step.items():
            if move and isinstance(var, tuple) and var[1] != 4:
                raise Refused("moving narrow cell")
        return step

    def close_flags(self, body):
        """Flags at the start of a pass, as the end of the previous one."""
        head = []
        for i in range(3):
            source, a, b = body.flags[i]
            if source[0] == "head":
                head.append(("head",))
                continue
            back = []
            for var, off, conc in (a, b):
                move = self.step.get(var, 0) if var is not None else 0
                back.append((var, (off - move) & MASK, (conc - move) & MASK))
            bit = (0b1100, 0b0010, 0b0001)[i]
            if (nzcv(source, back[0][2], back[1][2]) ^ body.entry_bits) & bit:
                raise Refused("flags not steady")
            head.append((source, back[0], back[1]))
        return head

    def find_horizon(self, body) -> int:
        horizon = MASK
        for kind, data, need in body.branches:
            if kind == "zero":
                var, _, conc = data
                move = self.step.get(var, 0) if var is not None else 0
                if move:
                    horizon = min(horizon, steps_within(conc, move, (0,)))
                continue
            for i, bit in enumerate((NZ, C_, V_)):
                if not need & bit:
                    continue
                entry = data[i]
                if entry[0] == ("head",) or entry[0] == "head":
                    entry = self.head_flags[i]
                if entry[0] in ("head", ("head",)):
                    continue
                source, a, b = entry
                da = self.step.get(a[0], 0) if a[0] is not None else 0
                db = self.step.get(b[0], 0) if b[0] is not None else 0
                if not da and not db:
                    continue
                if db:
                    raise Refused("moving comparand")
                k = b[2]
                if source[0] == "sub":
                    edges = (k, 0, SIGN, (k + SIGN) & MASK)
                    horizon = min(horizon, steps_within(a[2], da, edges))
                elif source[0] == "add":
                    edges = (0, SIGN, k, (k + SIGN) & MASK)
                    horizon = min(horizon, steps_within((a[2] + k) & MASK, da, edges))
                else:
                    horizon = min(horizon, steps_within(a[2], da, (0, SIGN)))
        return horizon

    # -- where the loop is after `m` instructions

    def covers(self, m: int) -> bool:
        return m >= self.warm_len and (m - self.warm_len) // self.length < self.horizon - MARGIN

    def materialise(self, m: int) -> None:
        """Make registers, flags, stack words and kick counts those after `m`."""
        uc = self.skipper.uc
        i, j = divmod(m - self.warm_len, self.length)
        start, step = self.start, self.step

        def value(v):
            var, off, _ = v
            if var is None:
                return off
            return (start[var] + step.get(var, 0) * i + off) & MASK

        state = {var: (start[var] + step.get(var, 0) * i) & MASK
                 for var in self.real if var in start}
        flags = self.head_flags
        for regs, cells, new_flags, _ in self.effects[:j]:
            for n, v in regs:
                state[n] = value(v)
            for cell, v in cells:
                state[cell] = value(v)
            if new_flags is not None:
                flags = new_flags

        real = self.real
        regs = []
        for var, v in state.items():
            if real[var] == v:
                continue
            real[var] = v
            if isinstance(var, tuple):
                uc.mem_write(var[0], v.to_bytes(var[1], "little"))
            else:
                regs.append((UC_REGS[var], v))
        bits = self.real_bits
        for k, bit in enumerate((0b1100, 0b0010, 0b0001)):
            entry = flags[k]
            if entry[0] in ("head", ("head",)):
                entry = self.head_flags[k]
            if entry[0] in ("head", ("head",)):
                continue
            source, a, b = entry
            bits = (bits & ~bit) | (nzcv(source, value(a), value(b)) & bit)
        if bits != self.real_bits:
            self.real_bits = bits
            regs.append((ac.UC_ARM_REG_APSR, (self.apsr & 0x0FFF_FFFF) | (bits << 28)))
        regs.append((ac.UC_ARM_REG_PC, self.path[j][0] | 1))       # Thumb state
        for reg, v in regs:
            uc.reg_write(reg, v)

        if self.warm_kicks or any(self.body_kicks):
            per_pass = [k for k in self.body_kicks if k]
            total = len(self.warm_kicks) + i * len(per_pass)
            total += sum(1 for k in self.body_kicks[:j] if k)
            extra = total - self.applied_kicks
            if extra:
                periph, offset, data = (self.warm_kicks or per_pass)[0]
                periph.repeat_write(offset, data, extra)
                self.applied_kicks = total

    def unchanged(self) -> bool:
        """Is everything the loop reads still what it was?"""
        skipper = self.skipper
        for periph, offset, size, value in self.inputs:
            if not periph.poll_safe(offset):
                return False
            if periph.read(skipper.system, offset, 4) & (MASK >> (32 - 8 * size)) != value:
                return False
        uc = skipper.uc
        for cell in self.watch:
            addr, size = cell
            if int.from_bytes(uc.mem_read(addr, size), "little") != self.real.get(
                    cell, self.start.get(cell)):
                return False
        return all(uc.mem_read(a, n) == code for a, n, code in self.code)


# -- driving it ---------------------------------------------------------------


class WaitSkipper:
    def __init__(self, emulator):
        self.emulator = emulator
        self.system = emulator.system
        self.uc = emulator.uc
        self.bus = emulator.machine.bus
        self.tracker = emulator.tracker
        self.decoder = Decoder()
        self.plan: Plan | None = None
        self.done = 0                   # instructions into the plan
        self.fresh = False              # emulator state is behind `done`
        self.taken = 0
        #: Statistics.
        self.skipped = 0
        self.plans = 0
        self.refusals: dict = {}
        self._wait = 0
        self._backoff = 0

    # -- queries the interpreter makes

    def is_mmio(self, addr: int) -> bool:
        for start, end in self.emulator.machine.mmio_ranges:
            if start <= addr < end:
                return True
        return False

    def register(self, addr: int, size: int, write: bool = False):
        """The peripheral and offset behind a plain register access."""
        periph = self.bus.find(addr & ~3)
        if periph is None or periph.wants_raw_access or addr & 3:
            raise Refused("not a plain register")
        offset = addr - periph.base
        if not write and not periph.poll_safe(offset):
            raise Refused(f"{periph.name}+0x{offset:x} read has effects")
        return periph, offset

    def read_regs(self) -> list[int]:
        return list(self.uc.reg_read_batch(UC_REGS))

    # -- analysis

    def analyse(self, pc: int, until_pc) -> Plan:
        uc = self.uc
        regs = self.read_regs()
        apsr = uc.reg_read(ac.UC_ARM_REG_APSR)
        entry = apsr >> 28
        head_flags = [(("head",), const(0), const(0))] * 3
        warm = Machine(self, [const(v) for v in regs], list(head_flags), {}, entry)
        warm.entry_bits, warm.apsr = entry, apsr
        at = pc
        while True:
            at = warm.step(at)
            if at == pc:
                break
            if len(warm.path) >= MAX_WARMUP:
                raise Refused("no loop")
        start_mem = {cell: const(v[2]) for cell, v in warm.mem.items()}
        head = [(n, 0, v[2]) for n, v in enumerate(warm.regs)]
        body = Machine(self, head, list(head_flags), start_mem, warm.bits)
        body.entry_bits = warm.bits
        while True:
            at = body.step(at)
            if at == pc:
                break
            if len(body.path) >= MAX_BODY:
                raise Refused("loop too long")
        plan = Plan(self, warm, body, pc)
        self.check_unseen(plan, until_pc)
        return plan

    def check_unseen(self, plan: Plan, until_pc) -> None:
        """Nothing may be watching the instructions or words we jump over."""
        if until_pc in plan.pcs:
            raise Refused("stop address in loop")
        if any(a in plan.pcs for a in self.emulator.breakpoints):
            raise Refused("breakpoint in loop")
        if any(self.tracker.sees(CODE_HOOKS, a, b - 1) for a, b in plan.runs):
            raise Refused("code hook in loop")
        for addr, size, _ in plan.touched:
            if self.tracker.sees(MEM_HOOKS, addr, addr + size):
                raise Refused("memory hook in loop")
            if any(addr < b and addr + size > a for a, b in plan.runs):
                raise Refused("data in loop code")

    def allowed(self) -> bool:
        emu = self.emulator
        bus = self.bus
        return not (emu._code_hook is not None or emu._counting_blocks or emu.gdb is not None
                    or emu.gui is not None or emu.watchpoints or emu.options.watch
                    or emu._watch_resume or emu._skip_hook_at is not None
                    or emu.scb.scr & 0x4 or bus.trace_level or bus.profiling)

    # -- the run loop's side

    def chunk(self, pc: int, until: int, count: int) -> bool:
        """Cover the next `count` instructions without executing them."""
        plan = self.plan
        if plan is not None:
            if (self.taken == self.emulator.nvic.total_taken and self.allowed()
                    and plan.covers(self.done + count) and plan.unchanged()):
                return self.advance(count)
            self.flush()
            pc = self.uc.reg_read(ac.UC_ARM_REG_PC)
        if self._wait:
            self._wait -= 1
            return False
        if not self.allowed():
            return False
        try:
            plan = self.analyse(pc & ~1, until)
            if not plan.covers(count):
                raise Refused("ends too soon")
        except (Refused, UcError, KeyError, IndexError) as exc:
            reason = str(exc)
            self.refusals[reason] = self.refusals.get(reason, 0) + 1
            self._backoff = min(self._backoff * 2 or 1, MAX_BACKOFF)
            self._wait = self._backoff - 1
            return False
        self._backoff = 0
        self.plan, self.done = plan, 0
        self.taken = self.emulator.nvic.total_taken
        self.plans += 1
        return self.advance(count)

    def advance(self, count: int) -> bool:
        self.done += count
        self.skipped += count
        self.fresh = True
        emu = self.emulator
        # Anything that might look at the machine during the pump needs it real.
        if (emu.pump_callbacks or self.bus.dma_armed()
                or self.done < self.plan.warm_len):
            self.sync()
        return True

    def sync(self) -> None:
        """Called before anything reads registers; the plan stays."""
        if self.fresh and self.plan is not None:
            self.fresh = False
            if self.taken == self.emulator.nvic.total_taken:
                self.plan.materialise(self.done)

    def flush(self) -> None:
        """Materialise and drop the plan."""
        self.sync()
        self.plan = None
