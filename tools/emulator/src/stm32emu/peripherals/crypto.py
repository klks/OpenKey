# SPDX-License-Identifier: GPL-3.0-or-later
"""The F4 cryptographic accelerators: HASH and CRYP, both computing for real.

Both compute genuine results rather than plausible-looking noise, for the same
reason: firmware *branches* on them. A signature check, an image integrity
test, a challenge response -- give any of them a wrong answer and the board
boots and then quietly refuses to work, which is a far more confusing symptom
than a hang.

* HASH does MD5, SHA-1, SHA-224 and SHA-256 through :mod:`hashlib`.
* CRYP does AES-128/192/256 in ECB, CBC and CTR, from an implementation in
  this file. DES, 3DES, GCM and CCM are not implemented and say so.

The AES is written here rather than pulled in as a dependency: the choices
were a compiled wheel (awkward in a slow or remote folder) or another
package, and neither is worth it for one peripheral. It is about a
hundred lines, FIPS-197 specifies it exactly, and the tests check it against
the standard's own vectors -- plus `tools/make_selftest_firmware.py` drives it
through the real registers from C, which is what catches a misread *register*
as opposed to a wrong cipher.

**Not a security primitive.** No constant-time anything, no side-channel care.
It exists so emulated firmware that encrypts gets the bytes the silicon would
have given it.
"""

from __future__ import annotations

import hashlib
import logging
from typing import TYPE_CHECKING

from .base import Peripheral, first_irq
from .core import EXC_IRQ0

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)


class Hash(Peripheral):
    """The HASH accelerator: MD5, SHA-1, and SHA-224/256 where the part has them.

    Firmware feeds 32-bit words into ``DIN``, says how many bits of the last
    word are valid in ``STR.NBLW``, then writes ``STR.DCAL`` and reads the
    digest out of ``HR``. The fiddly part is ``CR.DATATYPE``: the block is
    word-oriented, and that field says how the bytes inside each word are
    ordered. Byte streams -- which is nearly everything -- use ``10``, and
    getting it wrong yields a digest that is wrong but *looks* fine.
    """

    OFF_CR = 0x00
    OFF_DIN = 0x04
    OFF_STR = 0x08
    OFF_HR = 0x0C          # HR0..HR4
    OFF_IMR = 0x20
    OFF_SR = 0x24
    #: SHA-224/256 need eight words, which live in a second window.
    OFF_HR_EXT = 0x310

    CR_INIT = 1 << 2
    CR_MODE_HMAC = 1 << 6
    CR_ALGO_LOW = 1 << 7
    CR_ALGO_HIGH = 1 << 18
    CR_DATATYPE_SHIFT = 4
    CR_NBW_SHIFT = 8

    STR_DCAL = 1 << 8
    STR_NBLW = 0x1F

    SR_DINIS = 1 << 0
    SR_DCIS = 1 << 1
    SR_BUSY = 1 << 3

    #: ALGO is split across two CR bits: {CR[18], CR[7]}.
    ALGORITHMS = {
        0b00: ("sha1", 5),
        0b01: ("md5", 4),
        0b10: ("sha224", 7),
        0b11: ("sha256", 8),
    }

    IMR_DINIE = 1 << 0
    IMR_DCIE = 1 << 1

    def __init__(self, name, base, size, svd=None, nvic=None, irq: int | None = None):
        super().__init__(name, base, size, svd)
        self.regs: dict[int, int] = {}
        self.cr = 0
        self.sr = self.SR_DINIS
        self.imr = 0
        #: Words written to DIN since the last INIT.
        self.words: list[int] = []
        #: The digest, as the 32-bit words HR presents.
        self.digest: list[int] = []
        self.digests_computed = 0
        self._warned_hmac = False
        self.nvic = nvic
        self.irq = irq
        if nvic is not None and irq is not None:
            nvic.add_level_source(EXC_IRQ0 + irq, lambda sys: self._irq_line())

    def _irq_line(self) -> bool:
        """DCIE with DCIS (digest ready), or DINIE with DINIS -- which is
        always set, input being accepted at once, so DINIE alone holds the
        line up, as it does on silicon while the block wants data. IMR used
        to be stored and ignored, so HAL_HASH_*_IT waited for ever."""
        return bool((self.sr | self.SR_DINIS) & self.imr & (self.IMR_DINIE | self.IMR_DCIE))

    def _update_irq(self) -> None:
        if self.irq is not None and self.nvic is not None and self._irq_line():
            self.nvic.pend(EXC_IRQ0 + self.irq)

    # -- configuration ------------------------------------------------------

    @property
    def algorithm(self) -> str:
        selector = (
            (1 if self.cr & self.CR_ALGO_HIGH else 0) << 1
            | (1 if self.cr & self.CR_ALGO_LOW else 0)
        )
        return self.ALGORITHMS[selector][0]

    @property
    def datatype(self) -> int:
        return (self.cr >> self.CR_DATATYPE_SHIFT) & 0b11

    def _bytes_of(self, word: int) -> bytes:
        """One DIN word as bytes, in the order CR.DATATYPE selects.

        The block is fed 32-bit words but hashes a byte stream, and this is
        where the two meet. Type 10 -- swap bytes -- is what a little-endian
        core uses to hash memory in address order, and is overwhelmingly the
        common case.
        """
        raw = (word & 0xFFFF_FFFF).to_bytes(4, "big")
        if self.datatype == 0b00:          # 32-bit, no swap
            return raw
        if self.datatype == 0b01:          # 16-bit half-words swapped
            return raw[2:4] + raw[0:2]
        if self.datatype == 0b10:          # 8-bit, bytes swapped
            return raw[::-1]
        # 0b11 is bit-string. Reversing every bit of every byte is what the
        # hardware does; it is vanishingly rare and worth doing rather than
        # silently treating as something else.
        return bytes(int(f"{b:08b}"[::-1], 2) for b in raw[::-1])

    def message(self) -> bytes:
        """Everything fed in since INIT, trimmed by STR.NBLW."""
        if not self.words:
            return b""
        data = bytearray()
        for word in self.words[:-1]:
            data += self._bytes_of(word)

        valid_bits = self.regs.get(self.OFF_STR, 0) & self.STR_NBLW
        last = self._bytes_of(self.words[-1])
        if valid_bits == 0:
            data += last                    # a full 32-bit word
        elif valid_bits % 8:
            # Real hardware hashes a partial byte. hashlib cannot, and
            # quietly rounding would produce a digest that is wrong without
            # looking wrong, which is the failure this peripheral exists to
            # avoid.
            log.warning(
                "%s: STR.NBLW=%d is not a whole number of bytes; hashing the "
                "%d complete bytes and ignoring the remainder, so this digest "
                "will not match hardware",
                self.name, valid_bits, valid_bits // 8,
            )
            data += last[: valid_bits // 8]
        else:
            data += last[: valid_bits // 8]
        return bytes(data)

    # -- the digest ---------------------------------------------------------

    def compute(self) -> None:
        if self.cr & self.CR_MODE_HMAC and not self._warned_hmac:
            self._warned_hmac = True
            log.warning(
                "%s: HMAC mode is not implemented -- the key phases are hashed "
                "as ordinary message data, so this digest is not an HMAC",
                self.name,
            )
        message = self.message()
        raw = hashlib.new(self.algorithm, message).digest()
        # HR presents the digest as big-endian words, most significant first,
        # which is what ST's own HAL byte-swaps back out.
        self.digest = [
            int.from_bytes(raw[i:i + 4], "big") for i in range(0, len(raw), 4)
        ]
        self.digests_computed += 1
        self.sr |= self.SR_DCIS
        self._update_irq()
        log.debug(
            "%s: %s of %d bytes -> %s",
            self.name, self.algorithm, len(message), raw.hex(),
        )

    def reset_message(self) -> None:
        self.words.clear()
        self.digest.clear()
        self.sr = self.SR_DINIS

    # -- registers ----------------------------------------------------------

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_CR:
            # NBW reports how many words are sitting in the block's input
            # buffer, which firmware polls before pushing more.
            return (self.cr & ~(0xF << self.CR_NBW_SHIFT)) | (
                (len(self.words) % 16) << self.CR_NBW_SHIFT
            )
        if offset == self.OFF_SR:
            # BUSY never sets: the digest is computed the moment DCAL is
            # written, so a wait-while-busy loop falls straight through.
            return (self.sr | self.SR_DINIS) & ~self.SR_BUSY
        if self.OFF_HR <= offset < self.OFF_HR + 20:
            index = (offset - self.OFF_HR) // 4
            return self.digest[index] if index < len(self.digest) else 0
        if self.OFF_HR_EXT <= offset < self.OFF_HR_EXT + 32:
            index = (offset - self.OFF_HR_EXT) // 4
            return self.digest[index] if index < len(self.digest) else 0
        if offset == self.OFF_IMR:
            return self.imr
        return self.regs.get(offset, 0)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_IMR:
            self.imr = value & (self.IMR_DINIE | self.IMR_DCIE)
            self._update_irq()
            return
        if offset == self.OFF_CR:
            self.cr = value
            if value & self.CR_INIT:
                self.reset_message()
                log.debug("%s: init, algorithm %s, datatype %d",
                          self.name, self.algorithm, self.datatype)
            return
        if offset == self.OFF_DIN:
            self.words.append(value & 0xFFFF_FFFF)
            return
        if offset == self.OFF_STR:
            self.regs[offset] = value
            if value & self.STR_DCAL:
                self.compute()
            return
        if offset == self.OFF_SR:
            # DCIS is write-0-to-clear; DINIS is read-only in practice.
            self.sr &= value | self.SR_DINIS
            return
        self.regs[offset] = value


# ---------------------------------------------------------------------------
# AES
#
# Implemented here rather than pulled in as a dependency. The alternatives are
# `cryptography` (a compiled wheel, awkward in a slow or remote folder) or
# `pycryptodome`, and neither is worth a new dependency for one
# peripheral. AES-128/192/256 in ECB and CBC is about a hundred lines, it is
# exactly specified by FIPS-197, and the tests check it against the standard's
# own vectors rather than against itself.
#
# This is emphatically not a security primitive: no constant-time anything, no
# side-channel care. It exists so emulated firmware that encrypts gets the
# bytes the silicon would have given it.
# ---------------------------------------------------------------------------

_SBOX = bytes.fromhex(
    "637c777bf26b6fc53001672bfed7ab76ca82c97dfa5947f0add4a2af9ca472c0"
    "b7fd9326363ff7cc34a5e5f171d8311504c723c31896059a071280e2eb27b275"
    "09832c1a1b6e5aa0523bd6b329e32f8453d100ed20fcb15b6acbbe394a4c58cf"
    "d0efaafb434d338545f9027f503c9fa851a3408f929d38f5bcb6da2110fff3d2"
    "cd0c13ec5f974417c4a77e3d645d197360814fdc222a908846eeb814de5e0bdb"
    "e0323a0a4906245cc2d3ac629195e479e7c8376d8dd54ea96c56f4ea657aae08"
    "ba78252e1ca6b4c6e8dd741f4bbd8b8a703eb5664803f60e613557b986c11d9e"
    "e1f8981169d98e949b1e87e9ce5528df8ca1890dbfe6426841992d0fb054bb16"
)
_RCON = (0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36,
         0x6C, 0xD8, 0xAB, 0x4D)


def _xtime(a: int) -> int:
    a <<= 1
    return (a ^ 0x1B) & 0xFF if a & 0x100 else a


def _mul(a: int, b: int) -> int:
    """Multiply in GF(2^8)."""
    result = 0
    for _ in range(8):
        if b & 1:
            result ^= a
        b >>= 1
        a = _xtime(a)
    return result


def _expand_key(key: bytes) -> list[list[int]]:
    """FIPS-197 key expansion. Returns one 16-byte round key per round."""
    nk = len(key) // 4
    rounds = {4: 10, 6: 12, 8: 14}[nk]
    words = [list(key[4 * i:4 * i + 4]) for i in range(nk)]
    for i in range(nk, 4 * (rounds + 1)):
        temp = list(words[i - 1])
        if i % nk == 0:
            temp = temp[1:] + temp[:1]                       # RotWord
            temp = [_SBOX[b] for b in temp]                   # SubWord
            temp[0] ^= _RCON[i // nk - 1]
        elif nk > 6 and i % nk == 4:
            temp = [_SBOX[b] for b in temp]
        words.append([words[i - nk][j] ^ temp[j] for j in range(4)])
    return [
        [b for word in words[4 * r:4 * r + 4] for b in word]
        for r in range(rounds + 1)
    ]


def aes_encrypt_block(block: bytes, round_keys: list[list[int]]) -> bytes:
    """One 16-byte block, column-major as FIPS-197 defines the state."""
    state = [b ^ k for b, k in zip(block, round_keys[0])]
    for rnd in range(1, len(round_keys)):
        state = [_SBOX[b] for b in state]
        # ShiftRows, on the column-major state.
        state = [state[(i + 4 * (i % 4)) % 16] for i in range(16)]
        if rnd != len(round_keys) - 1:
            mixed = []
            for c in range(4):
                col = state[4 * c:4 * c + 4]
                mixed += [
                    _mul(col[0], 2) ^ _mul(col[1], 3) ^ col[2] ^ col[3],
                    col[0] ^ _mul(col[1], 2) ^ _mul(col[2], 3) ^ col[3],
                    col[0] ^ col[1] ^ _mul(col[2], 2) ^ _mul(col[3], 3),
                    _mul(col[0], 3) ^ col[1] ^ col[2] ^ _mul(col[3], 2),
                ]
            state = mixed
        state = [b ^ k for b, k in zip(state, round_keys[rnd])]
    return bytes(state)


_INV_SBOX = bytes(_SBOX.index(i) for i in range(256))


def aes_decrypt_block(block: bytes, round_keys: list[list[int]]) -> bytes:
    state = [b ^ k for b, k in zip(block, round_keys[-1])]
    for rnd in range(len(round_keys) - 2, -1, -1):
        # InvShiftRows
        state = [state[(i - 4 * (i % 4)) % 16] for i in range(16)]
        state = [_INV_SBOX[b] for b in state]
        state = [b ^ k for b, k in zip(state, round_keys[rnd])]
        if rnd != 0:
            mixed = []
            for c in range(4):
                col = state[4 * c:4 * c + 4]
                mixed += [
                    _mul(col[0], 14) ^ _mul(col[1], 11) ^ _mul(col[2], 13) ^ _mul(col[3], 9),
                    _mul(col[0], 9) ^ _mul(col[1], 14) ^ _mul(col[2], 11) ^ _mul(col[3], 13),
                    _mul(col[0], 13) ^ _mul(col[1], 9) ^ _mul(col[2], 14) ^ _mul(col[3], 11),
                    _mul(col[0], 11) ^ _mul(col[1], 13) ^ _mul(col[2], 9) ^ _mul(col[3], 14),
                ]
            state = mixed
    return bytes(state)


class Cryp(Peripheral):
    """The CRYP accelerator: AES-128/192/256 in ECB, CBC and CTR.

    Firmware loads a key into ``K[0..3][L,R]``, an IV into ``IV[0..1][L,R]``
    for CBC or CTR, sets ``CR.ALGOMODE`` and ``CR.CRYPEN``, then pushes plaintext
    into ``DIN`` a word at a time and pulls ciphertext out of ``DOUT``. The
    FIFOs are modelled as exactly that -- a block goes in, a block comes out --
    because a driver's inner loop is "while not full, push; while not empty,
    pop", and a status bit that lies about either stalls it.

    DES and 3DES are not implemented; they select a different ALGOMODE and are
    warned about once. AES key derivation for decryption (ALGOMODE 7) is done
    the straightforward way, by running the inverse cipher.
    """

    OFF_CR = 0x00
    OFF_SR = 0x04
    OFF_DIN = 0x08
    OFF_DOUT = 0x0C
    OFF_DMACR = 0x10
    OFF_IMSCR = 0x14
    OFF_RISR = 0x18
    OFF_MISR = 0x1C
    OFF_K0LR = 0x20          # K0L, K0R, K1L, K1R, K2L, K2R, K3L, K3R
    OFF_IV0LR = 0x40         # IV0L, IV0R, IV1L, IV1R

    CR_ALGODIR = 1 << 2      # 0 = encrypt, 1 = decrypt
    CR_ALGOMODE_SHIFT = 3
    CR_ALGOMODE_MASK = 0b111
    CR_DATATYPE_SHIFT = 6
    CR_KEYSIZE_SHIFT = 8
    CR_FFLUSH = 1 << 14
    CR_CRYPEN = 1 << 15

    SR_IFEM = 1 << 0         # input FIFO empty
    SR_IFNF = 1 << 1         # input FIFO not full
    SR_OFNE = 1 << 2         # output FIFO not empty
    SR_OFFU = 1 << 3         # output FIFO full
    SR_BUSY = 1 << 4

    #: ALGOMODE values. 0-3 are DES/TDES, which are not implemented.
    MODE_AES_ECB = 0b100
    MODE_AES_CBC = 0b101
    MODE_AES_CTR = 0b110
    MODE_AES_KEY = 0b111     # key preparation for ECB/CBC decryption
    #: ALGOMODE[3] is CR bit 19 on the F43x-class parts: GCM and CCM.
    CR_ALGOMODE3 = 1 << 19
    MODE_AES_GCM = 0b1000
    MODE_AES_CCM = 0b1001

    IM_IN = 1 << 0          # INIM / INRIS / INMIS
    IM_OUT = 1 << 1         # OUTIM / OUTRIS / OUTMIS

    def __init__(self, name, base, size, svd=None, nvic=None, irq: int | None = None):
        super().__init__(name, base, size, svd)
        self.regs: dict[int, int] = {}
        self.cr = 0
        self.imscr = 0
        self.nvic = nvic
        self.irq = irq
        if nvic is not None and irq is not None:
            nvic.add_level_source(EXC_IRQ0 + irq, lambda sys: bool(self._misr()))
        self.key_words = [0] * 8
        self.iv_words = [0] * 4
        self.din: list[int] = []
        self.dout: list[int] = []
        self.blocks = 0
        self._warned_des = False
        self._warned_modes: set[int] = set()

    # -- configuration ------------------------------------------------------

    @property
    def mode(self) -> int:
        low = (self.cr >> self.CR_ALGOMODE_SHIFT) & self.CR_ALGOMODE_MASK
        return low | (0b1000 if self.cr & self.CR_ALGOMODE3 else 0)

    @property
    def decrypting(self) -> bool:
        return bool(self.cr & self.CR_ALGODIR)

    @property
    def key(self) -> bytes:
        """The key, taken from the top of K as the reference manual says.

        A 128-bit key lives in K2/K3, not K0/K1 -- the registers are filled
        from the bottom. Reading them in the obvious order gives a wrong key
        and therefore a plausible-looking wrong ciphertext.
        """
        size = (self.cr >> self.CR_KEYSIZE_SHIFT) & 0b11
        words = {0: self.key_words[4:8], 1: self.key_words[2:8]}.get(
            size, self.key_words
        )
        return b"".join(w.to_bytes(4, "big") for w in words)

    def _swap(self, word: int) -> int:
        """CR.DATATYPE, the same byte-ordering field HASH has."""
        datatype = (self.cr >> self.CR_DATATYPE_SHIFT) & 0b11
        raw = (word & 0xFFFF_FFFF).to_bytes(4, "big")
        if datatype == 0b00:
            return word & 0xFFFF_FFFF
        if datatype == 0b01:
            return int.from_bytes(raw[2:4] + raw[0:2], "big")
        if datatype == 0b10:
            return int.from_bytes(raw[::-1], "big")
        return int.from_bytes(
            bytes(int(f"{b:08b}"[::-1], 2) for b in raw[::-1]), "big"
        )

    # -- the cipher ---------------------------------------------------------

    def _process_block(self) -> None:
        """Four words are in: encrypt or decrypt them into the output FIFO."""
        block = b"".join(
            self._swap(w).to_bytes(4, "big") for w in self.din[:4]
        )
        del self.din[:4]

        mode = self.mode
        if mode in (0b000, 0b001, 0b010, 0b011):
            if not self._warned_des:
                self._warned_des = True
                log.warning(
                    "%s: DES/TDES is not implemented (ALGOMODE %d); the data "
                    "path is a passthrough", self.name, mode,
                )
            out = block
        elif mode in (self.MODE_AES_GCM, self.MODE_AES_CCM):
            if mode not in self._warned_modes:
                self._warned_modes.add(mode)
                log.warning(
                    "%s: AES-%s is not implemented; the data path is a "
                    "passthrough", self.name, "GCM" if mode == self.MODE_AES_GCM else "CCM",
                )
            out = block
        else:
            # The IV registers ARE the chaining state, as on hardware: CBC
            # leaves the last ciphertext block there and CTR the next counter,
            # so a context swap that reads IV back gets the right value, and
            # re-enabling CRYPEN carries on from it (firmware starting a new
            # message writes a fresh IV).
            round_keys = _expand_key(self.key)
            if mode == self.MODE_AES_CTR:
                # CTR: the keystream is E(counter), and decryption is the same
                # operation. It used to fall through to ECB silently -- exactly
                # the wrong-but-plausible output this module exists to avoid.
                keystream = aes_encrypt_block(self._iv(), round_keys)
                out = bytes(a ^ b for a, b in zip(block, keystream))
                self.iv_words[3] = (self.iv_words[3] + 1) & 0xFFFF_FFFF
            elif mode == self.MODE_AES_CBC and self.decrypting:
                plain = aes_decrypt_block(block, round_keys)
                out = bytes(a ^ b for a, b in zip(plain, self._iv()))
                self._set_iv(block)
            elif mode == self.MODE_AES_CBC:
                out = aes_encrypt_block(
                    bytes(a ^ b for a, b in zip(block, self._iv())), round_keys
                )
                self._set_iv(out)
            elif self.decrypting:
                out = aes_decrypt_block(block, round_keys)
            else:
                out = aes_encrypt_block(block, round_keys)

        self.blocks += 1
        for i in range(0, 16, 4):
            self.dout.append(self._swap(int.from_bytes(out[i:i + 4], "big")))

    def _risr(self) -> int:
        """Raw interrupt status: INRIS while the input FIFO wants words
        (fewer than four in it), OUTRIS while output is waiting -- both only
        with CRYPEN, as RM0090 describes the interrupt generation."""
        if not self.cr & self.CR_CRYPEN:
            return 0
        return (self.IM_IN if len(self.din) < 4 else 0) | (self.IM_OUT if self.dout else 0)

    def _misr(self) -> int:
        return self._risr() & self.imscr

    def _update_irq(self) -> None:
        # IMSCR used to be stored and ignored, so HAL_CRYP_*_IT waited for
        # ever for an interrupt that could not come.
        if self.irq is not None and self.nvic is not None and self._misr():
            self.nvic.pend(EXC_IRQ0 + self.irq)

    def _iv(self) -> bytes:
        return b"".join(w.to_bytes(4, "big") for w in self.iv_words)

    def _set_iv(self, block: bytes) -> None:
        self.iv_words = [int.from_bytes(block[i:i + 4], "big") for i in range(0, 16, 4)]

    # -- registers ----------------------------------------------------------

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_SR:
            status = 0
            if not self.din:
                status |= self.SR_IFEM
            if len(self.din) < 8:
                status |= self.SR_IFNF
            if self.dout:
                status |= self.SR_OFNE
            if len(self.dout) >= 8:
                status |= self.SR_OFFU
            # BUSY never sets: a block is transformed the moment its fourth
            # word arrives, so a wait-while-busy loop falls straight through.
            return status
        if offset == self.OFF_DOUT:
            word = self.dout.pop(0) if self.dout else 0
            self._update_irq()          # draining may re-open the input FIFO
            return word
        if offset == self.OFF_CR:
            return self.cr
        if offset == self.OFF_IMSCR:
            return self.imscr
        if offset == self.OFF_RISR:
            return self._risr()
        if offset == self.OFF_MISR:
            return self._misr()
        if self.OFF_K0LR <= offset < self.OFF_K0LR + 32:
            return self.key_words[(offset - self.OFF_K0LR) // 4]
        if self.OFF_IV0LR <= offset < self.OFF_IV0LR + 16:
            return self.iv_words[(offset - self.OFF_IV0LR) // 4]
        return self.regs.get(offset, 0)

    def peek(self, sys: "System", offset: int) -> int:
        if offset == self.OFF_DOUT:
            return self.dout[0] if self.dout else 0
        return self.read(sys, offset)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_CR:
            was_enabled = bool(self.cr & self.CR_CRYPEN)
            self.cr = value & ~self.CR_FFLUSH
            if value & self.CR_FFLUSH:
                self.din.clear()
                self.dout.clear()
            if value & self.CR_CRYPEN and not was_enabled:
                log.debug(
                    "%s: enabled, mode %d, %s, %d-bit key", self.name, self.mode,
                    "decrypt" if self.decrypting else "encrypt",
                    128 + 64 * ((self.cr >> self.CR_KEYSIZE_SHIFT) & 0b11),
                )
            self._update_irq()
            return
        if offset == self.OFF_IMSCR:
            self.imscr = value & (self.IM_IN | self.IM_OUT)
            self._update_irq()
            return
        if offset == self.OFF_DIN:
            self.din.append(value & 0xFFFF_FFFF)
            if len(self.din) >= 4 and self.cr & self.CR_CRYPEN:
                self._process_block()
            self._update_irq()
            return
        if self.OFF_K0LR <= offset < self.OFF_K0LR + 32:
            self.key_words[(offset - self.OFF_K0LR) // 4] = value & 0xFFFF_FFFF
            return
        if self.OFF_IV0LR <= offset < self.OFF_IV0LR + 16:
            self.iv_words[(offset - self.OFF_IV0LR) // 4] = value & 0xFFFF_FFFF
            return
        self.regs[offset] = value


def build_crypto(ctx) -> Peripheral | None:
    # The SVD names their vectors (CRYP 79, HASH_RNG 80 on the F4 parts).
    if ctx.name == "HASH":
        return Hash(ctx.name, ctx.base, max(ctx.size, 0x330), ctx.svd,
                    nvic=ctx.machine.nvic, irq=first_irq(ctx.svd))
    if ctx.name == "CRYP":
        return Cryp(ctx.name, ctx.base, max(ctx.size, 0x40), ctx.svd,
                    nvic=ctx.machine.nvic, irq=first_irq(ctx.svd))
    return None
