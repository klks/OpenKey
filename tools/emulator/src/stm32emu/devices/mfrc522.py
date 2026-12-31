# SPDX-License-Identifier: GPL-3.0-or-later
"""MFRC522-class 13.56 MHz contactless reader (PCD), plus a card to read.

Wire protocol:

    read :  CS low, send (reg << 1) | 0x80, send it again to clock the
            answer out, CS high  -- the value arrives on the *second* transfer
    write:  CS low, send reg << 1, send the value, CS high

Repeating the data phase reads or writes the same register again, which is how
drivers burst in and out of the FIFO.

Enough of the command engine is modelled for a reader to run a real ISO14443-A
poll: flush FIFO, load a frame, set Transceive, raise BitFraming.StartSend, and
collect the answer with the interrupt flags the driver polls. :class:`Picc` is
the card on the other side of the antenna -- it answers REQA/WUPA, the
anticollision cascade and SELECT, so firmware genuinely detects a tag.
"""

from __future__ import annotations

import logging
from typing import TYPE_CHECKING

from ..config import Mfrc522Config
from ..util import parse_pin
from .base import SerialDevice

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)

# --- registers -------------------------------------------------------------
CommandReg = 0x01
ComIEnReg = 0x02
DivIEnReg = 0x03
ComIrqReg = 0x04
DivIrqReg = 0x05
ErrorReg = 0x06
Status1Reg = 0x07
Status2Reg = 0x08
#: Status2 bit 3: the Crypto1 unit is on, i.e. authentication succeeded.  A
#: reader firmware sees the outcome of MFAuthent only through this bit.
STATUS2_MFCRYPTO1ON = 0x08
FIFODataReg = 0x09
FIFOLevelReg = 0x0A
WaterLevelReg = 0x0B
ControlReg = 0x0C
BitFramingReg = 0x0D
CollReg = 0x0E
ModeReg = 0x11
TxModeReg = 0x12
RxModeReg = 0x13
TxControlReg = 0x14
TxASKReg = 0x15
CRCResultRegH = 0x21
CRCResultRegL = 0x22
RFCfgReg = 0x26
TModeReg = 0x2A
VersionReg = 0x37

REG_NAMES = {
    CommandReg: "Command", ComIEnReg: "ComIEn", DivIEnReg: "DivIEn",
    ComIrqReg: "ComIrq", DivIrqReg: "DivIrq", ErrorReg: "Error",
    Status1Reg: "Status1", Status2Reg: "Status2", FIFODataReg: "FIFOData",
    FIFOLevelReg: "FIFOLevel", ControlReg: "Control", BitFramingReg: "BitFraming",
    CollReg: "Coll", ModeReg: "Mode", TxModeReg: "TxMode", RxModeReg: "RxMode",
    TxControlReg: "TxControl", TxASKReg: "TxASK", RFCfgReg: "RFCfg",
    TModeReg: "TMode", VersionReg: "Version",
}

# --- commands --------------------------------------------------------------
CMD_IDLE = 0x00
CMD_MEM = 0x01
CMD_CALCCRC = 0x03
CMD_TRANSMIT = 0x04
CMD_RECEIVE = 0x08
CMD_TRANSCEIVE = 0x0C
CMD_MFAUTHENT = 0x0E
CMD_SOFTRESET = 0x0F

# --- ComIrqReg bits --------------------------------------------------------
IRQ_TIMER = 0x01
IRQ_ERR = 0x02
IRQ_IDLE = 0x10
IRQ_RX = 0x20
IRQ_TX = 0x40

# --- PICC commands ---------------------------------------------------------
PICC_REQA = 0x26
PICC_WUPA = 0x52
PICC_HLTA = 0x50
#: Mifare Classic data commands.  WRITE is TWO-PHASE on a real card:
#: `A0 addr CRC` -> ACK, then the 16 data bytes + CRC -> ACK.
PICC_READ = 0x30
PICC_WRITE = 0xA0
#: 4-bit answers.  0x0A is ACK; 0x00 is the generic NAK.
PICC_ACK = 0x0A
PICC_NAK = 0x00
PICC_SEL_CL1 = 0x93
PICC_SEL_CL2 = 0x95
PICC_SEL_CL3 = 0x97
CASCADE_TAG = 0x88

FIFO_SIZE = 64


def crc_a(data: bytes) -> bytes:
    """ISO/IEC 14443-A CRC_A, returned low byte first as it goes on the wire."""
    crc = 0x6363
    for byte in data:
        b = byte ^ (crc & 0xFF)
        b = (b ^ (b << 4)) & 0xFF
        crc = ((crc >> 8) ^ (b << 8) ^ (b << 3) ^ (b >> 4)) & 0xFFFF
    return bytes((crc & 0xFF, (crc >> 8) & 0xFF))


class Picc:
    """An ISO14443-A card sitting in the field."""

    def __init__(self, uid: bytes, atqa: int = 0x0004, sak: int = 0x08):
        if len(uid) not in (4, 7):
            raise ValueError(f"UID must be 4 or 7 bytes, got {len(uid)}")
        self.uid = bytes(uid)
        self.atqa = atqa
        self.sak = sak
        self.present = True
        self.halted = False
        self.selected = False
        #: Mifare Classic sector keys.  `key_default` covers every sector not
        #: named in `keys_a` / `keys_b`; the factory value is six 0xFF bytes.
        #:
        #: THIS MODELS THE ACCESS DECISION, NOT CRYPTO1.  On real hardware the
        #: MFRC522 runs the whole three-pass handshake itself: firmware writes
        #: [0x60|0x61, block, key0..5, uid0..3] to the FIFO, issues MFAuthent,
        #: and learns the outcome from Status2.MFCrypto1On.  The cipher is
        #: therefore invisible to the firmware under test, and what that
        #: firmware actually needs is a model that ACCEPTS the right key and
        #: REFUSES a wrong one.
        self.key_default = bytes([0xFF]) * 6
        self.keys_a: dict[int, bytes] = {}
        self.keys_b: dict[int, bytes] = {}
        #: Sector currently authenticated, or None.
        self.authenticated_sector: int | None = None
        #: Sparse block store - see block()/set_block() below.
        self.blocks: dict[int, bytes] = {}
        self.block_default = bytes(16)
        #: Address awaiting its data frame during a two-phase WRITE.
        self._write_addr: int | None = None
        #: Valid bits in the last byte of the reply just returned, 0 meaning the whole
        #: byte (ControlReg.RxLastBits).  A Mifare ACK/NAK is a 4-bit frame.
        self.reply_last_bits = 0

    @staticmethod
    def sector_of(block: int) -> int:
        """Mifare Classic 1K/4K block -> sector.

        Sectors 0..31 hold four blocks each; from block 128 they hold sixteen.
        """
        if block < 128:
            return block // 4
        return 32 + (block - 128) // 16

    def key_for(self, block: int, key_b: bool) -> bytes:
        sector = self.sector_of(block)
        table = self.keys_b if key_b else self.keys_a
        return table.get(sector, self.key_default)

    # -- helpers ------------------------------------------------------------

    @staticmethod
    def _bcc(block: bytes) -> int:
        value = 0
        for b in block:
            value ^= b
        return value

    def _cl_block(self, level: int) -> bytes:
        """The 4 UID bytes presented at a cascade level, before the BCC."""
        if len(self.uid) == 4:
            return self.uid
        # 7-byte UID: level 1 is the cascade tag plus the first three bytes.
        if level == 1:
            return bytes((CASCADE_TAG,)) + self.uid[:3]
        return self.uid[3:7]

    def _sak_for(self, level: int) -> int:
        if len(self.uid) == 7 and level == 1:
            return 0x04  # cascade continues
        return self.sak

    # -- the air interface --------------------------------------------------

    # Storage is sparse: a 1K card has 64 blocks and a 4K card 256, and a block
    # nobody set reads as `block_default`, as on a blank card.

    def block(self, addr: int) -> bytes:
        """The 16 bytes at `addr`, defaulting to a blank card's value."""
        return self.blocks.get(addr, self.block_default)

    def set_block(self, addr: int, data: bytes) -> None:
        """Seed a block.  Tests use this to give a read something to return."""
        if len(data) != 16:
            raise ValueError(f"a Mifare block is 16 bytes, got {len(data)}")
        self.blocks[addr] = bytes(data)

    @staticmethod
    def is_trailer(addr: int) -> bool:
        """Is `addr` a sector trailer (the block holding the keys and ACL)?

        Sectors 0-31 are four blocks each, so the trailer is every 4th; sectors
        32-39 on a 4K card are SIXTEEN blocks each, and the trailer is every
        16th from block 128.  Getting this wrong would let a test read key
        material back out of a data block.
        """
        if addr < 128:
            return addr % 4 == 3
        return (addr - 128) % 16 == 15

    def _read_block(self, addr: int) -> bytes | None:
        """READ: 16 bytes + CRC_A, or silence if the sector is not open.

        **A read without auth is answered with SILENCE, not a NAK**, and that is
        deliberate: on a real card the reader is not in Crypto1 sync, so the
        card sees noise and says nothing - the reader reports a TIMEOUT.  A NAK
        here would let firmware that mishandles timeouts still pass.
        """
        if self.authenticated_sector != self.sector_of(addr):
            return None
        data = bytearray(self.block(addr))
        if self.is_trailer(addr):
            # A real card NEVER returns key A, and returns key B only when the
            # ACL permits.  Zeroing both is the conservative model: a test that
            # "reads back" a key it wrote is then testing its own fixture, not
            # the card.
            data[0:6] = b"\x00" * 6
            data[10:16] = b"\x00" * 6
        return bytes(data) + crc_a(bytes(data))

    def transceive(self, frame: bytes, tx_last_bits: int) -> bytes | None:
        """Answer a reader frame, or None for "no reply" (reader times out)."""
        if not self.present or not frame:
            return None

        self.reply_last_bits = 0

        # *** THE PENDING WRITE DATA FRAME IS DISPATCHED FIRST, BEFORE ANY
        # *** COMMAND DECODE, and it has to be.  Phase two of a WRITE carries 16
        # arbitrary bytes of card data whose first byte can be ANY value.
        #
        # Below the REQA/HLTA/SELECT arms, a block that begins `50 00` would halt
        # the card and store nothing, silently; 0x93/0x95/0x97 would hit the
        # SELECT arm the same way.  See test_write_data_frame_beginning_*.
        if self._write_addr is not None:
            addr, self._write_addr = self._write_addr, None
            self.reply_last_bits = 4          # ACK/NAK is a 4-bit frame
            if len(frame) < 16:
                return bytes((PICC_NAK,))
            self.set_block(addr, bytes(frame[:16]))
            return bytes((PICC_ACK,))

        cmd = frame[0]

        if cmd in (PICC_REQA, PICC_WUPA) and tx_last_bits == 7:
            if cmd == PICC_REQA and self.halted:
                return None          # a halted card only wakes on WUPA
            self.halted = False
            self.selected = False
            return bytes((self.atqa & 0xFF, (self.atqa >> 8) & 0xFF))

        if cmd == PICC_HLTA and len(frame) >= 2 and frame[1] == 0x00:
            self.halted = True
            self.selected = False
            return None              # HLTA is answered with silence

        if cmd in (PICC_SEL_CL1, PICC_SEL_CL2, PICC_SEL_CL3) and len(frame) >= 2:
            level = {PICC_SEL_CL1: 1, PICC_SEL_CL2: 2, PICC_SEL_CL3: 3}[cmd]
            if self.halted:
                return None
            nvb = frame[1]
            block = self._cl_block(level)
            if nvb == 0x20:          # anticollision: hand out UID + BCC
                return block + bytes((self._bcc(block),))
            if nvb == 0x70:          # select: the reader echoed the UID back
                if len(frame) >= 7 and frame[2:6] != block:
                    return None      # not us
                if len(self.uid) == 4 or level == 2:
                    self.selected = True
                sak = self._sak_for(level)
                return bytes((sak,)) + crc_a(bytes((sak,)))
            return None

        if cmd == PICC_READ and len(frame) >= 2:
            return self._read_block(frame[1])

        if cmd == PICC_WRITE and len(frame) >= 2:
            addr = frame[1]
            if self.authenticated_sector != self.sector_of(addr):
                return None          # not in sync - the reader times out
            self._write_addr = addr
            self.reply_last_bits = 4          # ACK/NAK is a 4-bit frame
            return bytes((PICC_ACK,))

        return None


class Mfrc522(SerialDevice):
    """The reader chip itself."""

    FRAMED_BY_CHIP_SELECT = True

    def __init__(self, config: Mfrc522Config, gpio_bus):
        self.config = config
        self.peripheral = config.peripheral
        self.name = config.name or "MFRC522"
        self.cs_pin = config.cs_pin

        self.regs = bytearray(0x40)
        self.regs[VersionReg] = config.version
        self.fifo = bytearray()
        self.selected = False
        self.powered_down = False
        self.transactions = 0
        # The last frame handed to MFAuthent, captured BEFORE the FIFO is
        # cleared.  Crypto1 is not modelled (see CMD_MFAUTHENT below), so this
        # is the only way anything outside can see the 12-byte authenticate
        # frame the driver built - opcode, block, the SIX KEY BYTES and the
        # 4-byte UID.  Observability only: nothing in this model reads it.
        self.last_authent: bytes | None = None

        self.card: Picc | None = None
        if config.uid:
            self.card = self._new_card(config.uid, config.atqa, config.sak)
            self.card.present = config.card_present

        # NRSTPD: held low the chip is in hard power-down.
        self.reset_pin = None
        if config.reset_pin:
            self.reset_pin = parse_pin(config.reset_pin)
            gpio_bus.add_write_callback(*self.reset_pin, self._on_reset_pin)

        self._mode: str | None = None
        self._reg = 0
        # A transceive that got a reply has one more edge to deliver; see
        # _transceive and the ComIrqReg branch of write_register.
        self._pending_idle = False
        self.soft_reset()

    # -- reset --------------------------------------------------------------

    def soft_reset(self) -> None:
        version = self.regs[VersionReg]
        self.regs = bytearray(0x40)
        self.regs[VersionReg] = version
        self.regs[CommandReg] = CMD_IDLE
        self.regs[Status1Reg] = 0x21          # CRCReady | TRunning idle-ish
        self.regs[FIFOLevelReg] = 0
        self.regs[WaterLevelReg] = 0x08       # datasheet reset value
        self.fifo.clear()
        self._pending_idle = False

    def _on_reset_pin(self, sys: "System", level: bool) -> None:
        # NRSTPD is active low.
        if not level:
            if not self.powered_down:
                log.debug("%s: NRSTPD asserted (power-down)", self.name)
            self.powered_down = True
        else:
            if self.powered_down:
                log.debug("%s: NRSTPD released (reset)", self.name)
                self.soft_reset()
            self.powered_down = False

    # -- card control (used by the GUI / harness) ---------------------------

    def _new_card(self, uid: bytes, atqa: int, sak: int) -> Picc:
        """A card carrying the board's configured keys. Cards made at run
        time -- the panel's card picker, `present_card(uid)` -- used to get
        factory keys, so authenticating with the board's key failed."""
        card = Picc(uid, atqa, sak)
        config = self.config
        card.key_default = bytes(config.key_default)
        card.keys_a = {int(k): bytes(v) for k, v in config.keys_a.items()}
        card.keys_b = {int(k): bytes(v) for k, v in config.keys_b.items()}
        return card

    def _end_session(self) -> None:
        """The card left the field: whatever it was authenticated for is over."""
        if self.card is not None:
            self.card.authenticated_sector = None
            self.card._write_addr = None
        self.regs[Status2Reg] &= ~STATUS2_MFCRYPTO1ON

    def present_card(self, uid: bytes | None = None, atqa: int = 0x0004, sak: int = 0x08) -> None:
        if uid is not None:
            self.card = self._new_card(uid, atqa, sak)
        if self.card is None:
            raise ValueError(f"{self.name}: no card configured to present")
        self._end_session()
        self.card.present = True
        self.card.halted = False
        log.info("%s: card %s in field", self.name, self.card.uid.hex(":"))

    def remove_card(self) -> None:
        if self.card is not None:
            self.card.present = False
            self.card.selected = False
            self._end_session()
            log.info("%s: card removed", self.name)

    # -- snapshots ----------------------------------------------------------

    #: Reader state that is not the card.
    _STATE_FIELDS = ("selected", "powered_down", "transactions", "_mode", "_reg",
                     "_pending_idle")

    def snapshot_state(self) -> dict:
        """Reader registers, FIFO, and whatever card is in the field.

        The card needs the full hatch rather than ``SNAPSHOT_CHILDREN``
        because it may not exist in the restored board at all: `present_card`
        constructs a :class:`Picc` at run time, so a snapshot taken with a
        card presented has to be able to *create* one, not just refill it.
        Boards that declare no ``uid:`` start with ``card = None``, and those
        are exactly the boards a script is most likely to present a card to.
        """
        state = {name: getattr(self, name) for name in self._STATE_FIELDS}
        state["regs"] = bytes(self.regs)
        state["fifo"] = bytes(self.fifo)
        state["card"] = None if self.card is None else {
            name: getattr(self.card, name) for name in self._CARD_FIELDS
        }
        return state

    #: Everything a card carries. Keys, blocks and the authentication state
    #: used to be left out, so a restored card had factory keys and no data,
    #: and authenticating with the board's key failed.
    _CARD_FIELDS = ("uid", "atqa", "sak", "present", "halted", "selected",
                    "key_default", "keys_a", "keys_b", "authenticated_sector",
                    "blocks", "block_default", "_write_addr", "reply_last_bits")

    def restore_state(self, data: dict) -> None:
        for name in self._STATE_FIELDS:
            if name in data:
                setattr(self, name, data[name])
        self.regs = bytearray(data["regs"])
        self.fifo = bytearray(data["fifo"])

        card = data.get("card")
        if card is None:
            self.card = None
            return
        self.card = self._new_card(card["uid"], card["atqa"], card["sak"])
        for name in self._CARD_FIELDS:
            if name in card:
                value = card[name]
                if name in ("keys_a", "keys_b", "blocks"):
                    value = {int(k): bytes(v) for k, v in value.items()}
                setattr(self.card, name, value)

    # -- SPI ----------------------------------------------------------------

    def chip_select(self, sys: "System", selected: bool) -> None:
        self.selected = selected
        if not selected:
            self._mode = None

    def xfer(self, sys: "System", value: int) -> int:
        value &= 0xFF
        if self.powered_down:
            return 0x00

        if self._mode is None:
            self._mode = "read" if value & 0x80 else "write"
            self._reg = (value >> 1) & 0x3F
            return 0x00

        if self._mode == "read":
            return self.read_register(self._reg)
        self.write_register(sys, self._reg, value)
        return 0x00

    # -- registers ----------------------------------------------------------

    def read_register(self, reg: int) -> int:
        if reg == FIFODataReg:
            if self.fifo:
                byte = self.fifo.pop(0)
            else:
                byte = 0x00
            self.regs[FIFOLevelReg] = len(self.fifo)
            return byte
        if reg == FIFOLevelReg:
            return len(self.fifo)
        if reg == Status1Reg:
            # Status1 bit 4 is IRq, "an enabled interrupt source requests attention".
            # Drivers poll it to wait for a transceive.
            irq = 0x10 if (self.regs[ComIrqReg] & self.regs[ComIEnReg] & 0x7F) else 0x00
            # The FIFO alerts are thresholds, not "empty"/"not empty":
            # LoAlert when FIFOLength <= WaterLevel, HiAlert when
            # 64 - FIFOLength <= WaterLevel -- nearly full. HiAlert used to
            # mean "anything in the FIFO".
            water = self.regs[WaterLevelReg] & 0x3F
            level = len(self.fifo)
            alerts = (0x01 if level <= water else 0) | (0x02 if FIFO_SIZE - level <= water else 0)
            return 0x20 | irq | alerts
        value = self.regs[reg]
        if log.isEnabledFor(5):
            log.log(5, "%s read %s = 0x%02x", self.name, REG_NAMES.get(reg, f"0x{reg:02x}"), value)
        return value

    def write_register(self, sys: "System", reg: int, value: int) -> None:
        if log.isEnabledFor(5):
            log.log(5, "%s write %s = 0x%02x", self.name, REG_NAMES.get(reg, f"0x{reg:02x}"), value)

        if reg == FIFODataReg:
            if len(self.fifo) < FIFO_SIZE:
                self.fifo.append(value)
            else:
                self.regs[ErrorReg] |= 0x10         # BufferOvfl
            self.regs[FIFOLevelReg] = len(self.fifo)
            return

        if reg == FIFOLevelReg:
            if value & 0x80:              # FlushBuffer
                self.fifo.clear()
                self.regs[ErrorReg] = 0
            self.regs[FIFOLevelReg] = len(self.fifo)
            return

        if reg == ComIrqReg:
            # Set1 (bit 7) sets the marked bits, otherwise they are cleared.
            if value & 0x80:
                self.regs[ComIrqReg] |= value & 0x7F
                return
            self.regs[ComIrqReg] &= ~(value & 0x7F) & 0xFF

            # A transceive produces two edges.  RxIRq fires when the reply reaches the FIFO
            # and IdleIRq a moment later when the command ends.  _transceive raises both at
            # once, so a driver that clears ComIrq between the two would lose the second:
            # raise IdleIRq again here.
            if self._pending_idle and (self.regs[CommandReg] & 0x0F) == CMD_TRANSCEIVE:
                self.regs[ComIrqReg] |= IRQ_IDLE
                self._pending_idle = False
            return

        if reg == DivIrqReg:
            if value & 0x80:
                self.regs[DivIrqReg] |= value & 0x7F
            else:
                self.regs[DivIrqReg] &= ~(value & 0x7F) & 0xFF
            return

        self.regs[reg] = value

        if reg == CommandReg:
            self._on_command(value & 0x0F)
        elif reg == BitFramingReg and value & 0x80:
            # StartSend: run the transaction the driver has staged.
            if (self.regs[CommandReg] & 0x0F) == CMD_TRANSCEIVE:
                self._transceive()

    # -- command engine -----------------------------------------------------

    def _on_command(self, cmd: int) -> None:
        if cmd == CMD_SOFTRESET:
            log.debug("%s: soft reset", self.name)
            self.soft_reset()
        elif cmd == CMD_CALCCRC:
            result = crc_a(bytes(self.fifo))
            self.regs[CRCResultRegL] = result[0]
            self.regs[CRCResultRegH] = result[1]
            self.regs[DivIrqReg] |= 0x04       # CRCIRq
        elif cmd == CMD_IDLE:
            pass
        elif cmd == CMD_MFAUTHENT:
            # THE ACCESS DECISION, NOT THE CIPHER.  See Picc.key_default: the
            # MFRC522 performs the three-pass handshake in hardware, so the
            # firmware only ever sees Status2.MFCrypto1On.  Modelling that bit
            # honestly - set on the right key, CLEAR on a wrong one - is what
            # makes the accept AND reject paths testable.  Crypto1 itself is
            # still not implemented and nothing here is evidence about it.
            frame = bytes(self.fifo)
            self.last_authent = frame
            ok = False
            if self.card is not None and self.card.present and len(frame) >= 12:
                key_b = frame[0] == 0x61
                block = frame[1]
                ok = frame[2:8] == self.card.key_for(block, key_b)
                self.card.authenticated_sector = (
                    self.card.sector_of(block) if ok else None
                )
            if ok:
                self.regs[Status2Reg] |= STATUS2_MFCRYPTO1ON
            else:
                self.regs[Status2Reg] &= ~STATUS2_MFCRYPTO1ON
            log.debug(
                "%s: MFAuthent block %s key%s -> %s", self.name,
                frame[1] if len(frame) >= 2 else "?",
                "B" if frame[:1] == bytes([0x61]) else "A",
                "OK" if ok else "REFUSED",
            )
            self.regs[ComIrqReg] |= IRQ_IDLE
            self.fifo.clear()

    def _transceive(self) -> None:
        frame = bytes(self.fifo)
        tx_last_bits = self.regs[BitFramingReg] & 0x07
        self.fifo.clear()
        self.transactions += 1

        reply = None
        if self.card is not None and self._antenna_on():
            reply = self.card.transceive(frame, tx_last_bits)

        log.log(
            5, "%s transceive %s (%d last bits) -> %s",
            self.name, frame.hex(" "), tx_last_bits,
            reply.hex(" ") if reply else "no answer",
        )

        self.regs[ErrorReg] = 0
        if reply is None:
            # Nothing answered: the driver's timer expires.
            self.regs[ComIrqReg] |= IRQ_TIMER | IRQ_IDLE
            self.regs[FIFOLevelReg] = 0
            self.regs[ControlReg] = 0
            self._pending_idle = False
            return

        self.fifo.extend(reply[:FIFO_SIZE])

        # RxCRCEn (RxModeReg bit 7): the reader checks the reply's CRC_A itself and the
        # two CRC bytes do not reach the FIFO.
        if (self.regs[RxModeReg] & 0x80) and len(self.fifo) >= 2:
            del self.fifo[-2:]

        self.regs[FIFOLevelReg] = len(self.fifo)
        # ControlReg[2:0] = RxLastBits: valid bits in the last received byte, 0 meaning
        # all of it.  Non-zero for the Mifare 4-bit ACK/NAK.
        self.regs[ControlReg] = (self.card.reply_last_bits & 0x07) if self.card else 0
        self.regs[ComIrqReg] |= IRQ_RX | IRQ_IDLE | IRQ_TX
        self._pending_idle = True              # the second edge, see write_register
        # Leave Transceive staged the way hardware does; drivers reset it.
        self.regs[BitFramingReg] &= ~0x80 & 0xFF

    def _antenna_on(self) -> bool:
        # TxControlReg Tx1RFEn | Tx2RFEn
        return bool(self.regs[TxControlReg] & 0x03)

    def finish(self, sys: "System") -> None:
        if self.transactions:
            log.info("%s: %d RF transactions", self.name, self.transactions)


def build_mfrc522(config: Mfrc522Config, gpio_bus) -> Mfrc522:
    return Mfrc522(config, gpio_bus)
