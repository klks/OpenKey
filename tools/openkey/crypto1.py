# SPDX-License-Identifier: MIT
"""Crypto1 of the Mifare Classic, from the published description (Garcia et al., 2008 and 2009).

Bits are in the order on air: bytes in order, each least significant bit first. The state holds
a_i .. a_i+47 with a_i in bit 0. Numbers of 4 bytes are ints, the first byte on air the highest.
docs/KEYS.md
"""

# x^48 + x^43 + x^39 + x^38 + x^36 + x^34 + x^33 + x^31 + x^29 + x^24 + x^23 + x^21 + x^19
#      + x^13 + x^9 + x^7 + x^6 + x^5 + 1
TAPS = (0, 5, 9, 10, 12, 14, 15, 17, 19, 24, 25, 27, 29, 35, 39, 41, 42, 43)
TAP_MASK = sum(1 << t for t in TAPS)
MASK48 = (1 << 48) - 1


def fa(y0, y1, y2, y3):
    return ((y0 | y1) ^ (y0 & y3)) ^ (y2 & ((y0 ^ y1) | y3))


def fb(y0, y1, y2, y3):
    return ((y0 & y1) | y2) ^ ((y0 ^ y1) & (y2 | y3))


def fc(y0, y1, y2, y3, y4):
    return (y0 | ((y1 | y4) & (y3 ^ y4))) ^ ((y0 ^ (y1 & y3)) & ((y2 ^ y3) | (y1 & y4)))


def _table(f, n):
    """Truth table, input y0 in bit 0 of the index."""
    return [f(*(i >> b & 1 for b in range(n))) for i in range(1 << n)]


def _filter():
    """f of a9, a11 .. a47 for all 20 bits, a9 in bit 0."""
    a, b, c = _table(fa, 4), _table(fb, 4), _table(fc, 5)
    ab = [a[w & 15] | b[w >> 4] << 1 for w in range(256)]   # a9 .. a23
    bab = [b[w & 15] | a[w >> 4 & 15] << 1 | b[w >> 8] << 2 for w in range(4096)]  # a25 .. a47
    return bytes(c[ab[w & 255] | bab[w >> 8] << 2] for w in range(1 << 20))


FILTER = _filter()


_EVERY_OTHER = [sum((v >> (2 * i) & 1) << i for i in range(8)) for v in range(1 << 16)]


def odd_bits(state):
    """a9, a11 .. a47 as 20 bits."""
    x = state >> 9
    return _EVERY_OTHER[x & 0xFFFF] | _EVERY_OTHER[x >> 16 & 0xFFFF] << 8 | _EVERY_OTHER[x >> 32 & 0x7F] << 16


def parity(v):
    return v.bit_count() & 1


def odd_parity(byte):
    return parity(byte) ^ 1


def key_state(key):
    """6 key bytes: key byte 0 in a0..a7."""
    return int.from_bytes(bytes(key), "little")


def state_key(state):
    return (state & MASK48).to_bytes(6, "little")


def be(word, k):
    """Byte k of a 4-byte number, 0 = first on air."""
    return word >> (24 - 8 * k) & 0xFF


class Crypto1:
    def __init__(self, key):
        self.s = key_state(key)

    def peek(self):
        """The next key stream bit, no step. It also encrypts the parity of the byte before."""
        return FILTER[odd_bits(self.s)]

    def bit(self, inp=0, encrypted=False):
        """Key stream bit, then one step. encrypted: inp is cipher text, its plain bit goes in."""
        ks = self.peek()
        if encrypted:
            inp ^= ks
        fb = parity(self.s & TAP_MASK) ^ (inp & 1)
        self.s = (self.s >> 1) | (fb << 47)
        return ks

    def byte(self, inp=0, encrypted=False):
        ks = 0
        for i in range(8):
            ks |= self.bit(inp >> i & 1, encrypted) << i
        return ks

    def word(self, inp=0, encrypted=False):
        ks = 0
        for k in range(4):
            ks = ks << 8 | self.byte(be(inp, k), encrypted)
        return ks

    def back(self, inp=0):
        """One step back; inp: the plain bit that went in."""
        top = self.s >> 47 & 1
        self.s = (self.s << 1) & MASK48
        self.s |= top ^ (inp & 1) ^ parity(self.s & TAP_MASK)  # bit 0 is still 0 here

    def crypt(self, data):
        """Encrypt or decrypt bytes, feeding nothing; returns (bytes, parity key stream bits)."""
        out, ks_par = bytearray(), []
        for b in data:
            out.append(b ^ self.byte())
            ks_par.append(self.peek())
        return bytes(out), ks_par


# ---- the card's 16-bit generator, docs/spec/attacks.md section 2 ----

def _swap(x):
    return int.from_bytes(x.to_bytes(4, "big"), "little")


def suc(x, n=1):
    """n steps on the number as sent."""
    x = _swap(x)
    for _ in range(n):
        x = (x >> 1) | (((x >> 16) ^ (x >> 18) ^ (x >> 19) ^ (x >> 21)) & 1) << 31
    return _swap(x)


def on_register(x):
    """All 32 bits come from the 16-bit register: the last 16 follow from the first."""
    y = _swap(x)
    return all((y >> (n + 16) & 1) == ((y >> n) ^ (y >> (n + 2)) ^ (y >> (n + 3)) ^ (y >> (n + 5))) & 1
               for n in range(16))


def distance(a, b, most=65535):
    """Steps from a to b, None if more than most."""
    x = a
    for n in range(most + 1):
        if x == b:
            return n
        x = suc(x)
    return None


def odd_parity_bits(word):
    return [odd_parity(be(word, k)) for k in range(4)]


# ---- a login ----

def card_start(key, uid, nt):
    """The card's side after it sent nt in clear."""
    c = Crypto1(key)
    c.word(uid ^ nt)
    return c


def reader_login(key, uid, nt, nr):
    """Reader after nt in clear: returns cipher, {nr}{ar} as 8 bytes, their 8 encrypted parity bits."""
    c = Crypto1(key)
    c.word(uid ^ nt)
    out, par = bytearray(), []
    for k in range(4):
        p = be(nr, k)
        out.append(p ^ c.byte(p))
        par.append(odd_parity(p) ^ c.peek())
    ar = suc(nt, 64)
    for k in range(4):
        p = be(ar, k)
        out.append(p ^ c.byte())
        par.append(odd_parity(p) ^ c.peek())
    return c, bytes(out), par


def nested_answer(key, uid, nt):
    """What the card sends for a login inside a login: {nt} and its 4 encrypted parity bits."""
    c = Crypto1(key)
    ks = 0
    par = []
    for k in range(4):
        p = be(nt, k)
        ks = ks << 8 | c.byte(be(uid, k) ^ p)
        par.append(odd_parity(p) ^ c.peek())
    return nt ^ ks, par


def nested_decrypt(key, uid, ent):
    """nt of a login inside a login, from {nt}, with the key known."""
    c = Crypto1(key)
    nt = 0
    for k in range(4):
        e = be(ent, k)
        nt = nt << 8 | (e ^ c.byte(be(uid, k) ^ e, encrypted=True))
    return nt
