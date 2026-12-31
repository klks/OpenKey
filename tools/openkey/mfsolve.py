# SPDX-License-Identifier: MIT
"""Mifare Classic keys from 32 bits of key stream, Crypto1 as in crypto1.py. docs/KEYS.md

One sample: UID, the card's number nt of a login and the key stream that encrypted it (32 bits of
uid XOR nt fed in). About 65,000 keys fit one sample; a second sample leaves the key.

    mfsolve.py UID NT1 KS1 NT2 KS2      all hex, 8 digits, first byte on air first

The state bits a_i: the filter reads a_i+9, a_i+11 .. a_i+47, so the key stream bits of even
steps depend on the odd a only and those of odd steps on the even a only. Both halves are built
on their own and joined by the linear feedback, then stepped back to the key.
"""
import itertools
import sys
import time

import crypto1 as c1

MASK19 = (1 << 19) - 1
MASK20 = (1 << 20) - 1


def _bits(word):
    """32 bits in air order."""
    return [c1.be(word, i // 8) >> (i % 8) & 1 for i in range(32)]


def _codes():
    """Which new top bits fit 19 known ones. One bit, per filter value: 0 none, 1 zero, 2 one, 3 both.
    Two bits, per pair of filter values: bit b1 * 2 + b2 set if b1 then b2 fit."""
    f, n = c1.FILTER, 1 << 19
    one = (bytearray(n), bytearray(n))
    for low in range(n):
        f0, f1 = f[low], f[low | 1 << 19]
        for v in (0, 1):
            one[v][low] = (f0 == v) | (f1 == v) << 1
    first = [f[b1 << 19:(b1 << 19) + n] for b1 in (0, 1)]
    # the second window: (low >> 1) | b1 << 18 | b2 << 19
    second = [[bytes(itertools.chain.from_iterable(zip(h, h)))
               for h in (f[b1 << 18 | b2 << 19:(b1 << 18 | b2 << 19) + n // 2] for b2 in (0, 1))] for b1 in (0, 1)]
    two = {}
    for v1 in (0, 1):
        for v2 in (0, 1):
            t1 = [bytes(x == v1 for x in first[b1]) for b1 in (0, 1)]
            parts = [bytes(a & (x == v2) for a, x in zip(t1[b1], second[b1][b2])) for b1 in (0, 1) for b2 in (0, 1)]
            two[v1, v2] = bytes(a | b << 1 | c << 2 | d << 3 for a, b, c, d in zip(*parts))
    return one, two


_CODES = None


def _half(ks):
    """All 35-bit sequences b0..b34 with FILTER(b_m .. b_m+19) == ks[m] for m = 0..15, two bits a pass."""
    global _CODES
    if _CODES is None:
        _CODES = _codes()
    one, two = _CODES
    f = c1.FILTER
    cur = [w for w in range(1 << 20) if f[w] == ks[0]]
    m = 1
    while m < 16:
        sh = m + 19
        if m + 1 < 16:
            vals = [(i >> 1) << sh | (i & 1) << (sh + 1) for i in range(4)]
            opts = [tuple(vals[i] for i in range(4) if c >> i & 1) for c in range(16)]
            code, step = two[ks[m], ks[m + 1]], 2
        else:
            opts, code, step = ((), (0,), (1 << sh,), (0, 1 << sh)), one[ks[m]], 1
        cur = [x | b for x in cur for b in opts[code[(x >> m) & MASK19]]]
        m += step
    return cur


def _relations():
    """Feedback for k = 9..30: masks over the odd half (a9 + 2j) and the even half (a10 + 2j)."""
    rel = []
    for k in range(9, 31):
        mo = me = 0
        for idx in [k + t for t in c1.TAPS] + [48 + k]:
            if idx % 2:
                mo ^= 1 << ((idx - 9) // 2)
            else:
                me ^= 1 << ((idx - 10) // 2)
        rel.append((mo, me))
    return rel


def _chunk_tables(masks):
    """Signature of a 35-bit half, linear: five tables of 7 bits."""
    tables = []
    for ch in range(5):
        t = []
        for v in range(128):
            x = v << (7 * ch)
            s = 0
            for i, m in enumerate(masks):
                s |= (bin(x & m).count("1") & 1) << i
            t.append(s)
        tables.append(t)
    return tables


_SPREAD = [sum((v >> i & 1) << (2 * i) for i in range(8)) for v in range(256)]


def _spread24(x):
    return _SPREAD[x & 255] | _SPREAD[x >> 8 & 255] << 16 | _SPREAD[x >> 16 & 255] << 32


def recover_states(ks, inp):
    """Every 48-bit cipher state whose 32 key stream bits are ks while the 32 input bits inp are
    fed in: the state before the first of those steps. inp: 32 bits in air order (only 0..30 used).
    keys_of() is this with the key as that state; the reader attack (mfreader.py) feeds zeros."""
    stream = _bits(ks)
    odd = _half(stream[0::2])
    even = _half(stream[1::2])
    rel = _relations()
    to = _chunk_tables([m for m, _ in rel])
    te = _chunk_tables([m for _, m in rel])
    const = sum(inp[k] << i for i, k in enumerate(range(9, 31)))
    t0, t1, t2, t3, t4 = te
    by = {}
    for e in even:
        s = t0[e & 127] ^ t1[e >> 7 & 127] ^ t2[e >> 14 & 127] ^ t3[e >> 21 & 127] ^ t4[e >> 28 & 127] ^ const
        by.setdefault(s, []).append(e)
    t0, t1, t2, t3, t4 = to
    states = []
    for o in odd:
        es = by.get(t0[o & 127] ^ t1[o >> 7 & 127] ^ t2[o >> 14 & 127] ^ t3[o >> 21 & 127] ^ t4[o >> 28 & 127])
        if not es:
            continue
        so = _spread24(o & 0xFFFFFF)
        for e in es:
            c = c1.Crypto1(bytes(6))
            c.s = so | _spread24(e & 0xFFFFFF) << 1  # a9 .. a56: the state after 9 steps
            for k in range(8, -1, -1):
                c.back(inp[k])
            states.append(c.s & c1.MASK48)
    return states


def keys_of(uid, nt, ks):
    """All keys that give this key stream for uid XOR nt."""
    return [c1.state_key(s) for s in recover_states(ks, _bits(uid ^ nt))]


def fits(key, uid, nt, ks, par=None):
    """Does the key give this key stream? Stops at the first wrong bit.
    par: also the parity bit of the last byte, encrypted with the next key stream bit."""
    s = c1.key_state(key)
    f, odd, taps, x = c1.FILTER, c1.odd_bits, c1.TAP_MASK, uid ^ nt
    for i in range(32):
        k = 24 - 8 * (i // 8) + i % 8
        if f[odd(s)] != (ks >> k & 1):
            return False
        s = s >> 1 | (((s & taps).bit_count() ^ (x >> k)) & 1) << 47
    return par is None or (c1.odd_parity(nt & 0xFF) ^ f[odd(s)]) == par[3]


def solve(uid, samples):
    """samples: (nt, ks) pairs, at least one; the keys that fit all of them."""
    (nt, ks), rest = samples[0], samples[1:]
    return [k for k in keys_of(uid, nt, ks) if all(fits(k, uid, n, s) for n, s in rest)]


def window(first, enc, par, lo, hi, mid):
    """nested: the numbers lo..hi steps after first whose parity bits 0..2 fit, nearest mid first.
    par: the 4 parity bits as received, byte 0 first."""
    out, nt = [], c1.suc(first, lo)
    for d in range(lo, hi + 1):
        ks = enc ^ nt
        if all(c1.odd_parity(c1.be(nt, k)) ^ (ks >> (16 - 8 * k) & 1) == par[k] for k in range(3)):
            out.append((abs(d - mid), nt))
        nt = c1.suc(nt, 1)
    return [nt for _, nt in sorted(out)]


def solve_nested(uid, samples, lo, hi, mid):
    """samples: (first, enc, par) of logins on the target, the distance unknown within lo..hi.
    The sample with the fewest numbers is solved for each of them in turn; the others must fit one of theirs."""
    cands = [window(f, e, p, lo, hi, mid) for f, e, p in samples]
    base = min(range(len(samples)), key=lambda i: len(cands[i]))
    enc, par = samples[base][1], samples[base][2]
    others = [(samples[j][1], samples[j][2], cands[j]) for j in range(len(samples)) if j != base]
    for nt in cands[base]:
        keys = [k for k in keys_of(uid, nt, enc ^ nt)
                if all(any(fits(k, uid, c, e ^ c, p) for c in cs) for e, p, cs in others)]
        good = [k for k in keys if fits(k, uid, nt, enc ^ nt, par)]
        if good:
            return good
    return []


def main(argv):
    if len(argv) != 5:
        print(__doc__.split("\n\n")[1].strip())
        return 2
    v = [int(a, 16) for a in argv]
    start = time.monotonic()
    found = solve(v[0], [(v[1], v[2]), (v[3], v[4])])
    for k in found:
        print("key", k.hex().upper())
    print("%d keys, %.1f s" % (len(found), time.monotonic() - start))
    return 0 if found else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
