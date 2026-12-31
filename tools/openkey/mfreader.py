# SPDX-License-Identifier: MIT
"""Mifare Classic keys from a reader's own logins ("Capture keys"), Crypto1 as in crypto1.py.

A reader that logs in to a card the unit imitates sends, after the card's number nt in clear,
8 bytes: the encrypted reader number {nr} and the encrypted reader answer {ar}. The answer ar is
the card's number 64 steps on, so ar is known and {ar} gives 32 key stream bits of the step after
the nr feed. mfsolve.recover_states() turns those into the cipher states at that point; rolling
each back through the nr feed (the key stream recovers nr bit by bit) and the uid XOR nt feed
gives a candidate key. One login leaves about 65,000 keys; a second with the same key leaves it.
Different nt in the two logins is fine (the form Proxmark3 calls mfkey32v2). docs/KEYS.md

    mfreader.py UID NT1 NR1 AR1 NT2 NR2 AR2      all hex, 8 digits, first byte on air first

From the published Crypto1 description (Garcia et al., 2008 and 2009), not from any other code.
"""
import sys
import time

import crypto1 as c1
import mfsolve


def _login(nt, nr, ar):
    """One captured login as (nt, {nr}{ar}): the 8 bytes on air, {nr} then {ar}."""
    return nt, nr.to_bytes(4, "big") + ar.to_bytes(4, "big")


def _rollback_nr(state, enc_nr):
    """From the state entering the ar phase (after the nr feed), step back through the 32 nr bits,
    recovering each nr bit from the key stream, to the state right after the uid XOR nt feed."""
    enc = mfsolve._bits(enc_nr)  # {nr} bits, air order
    s = state
    for i in range(31, -1, -1):
        top = s >> 47 & 1
        s = (s << 1) & c1.MASK48           # bits 1..47 restored; the filter reads none below bit 9
        ks = c1.FILTER[c1.odd_bits(s)]
        nri = enc[i] ^ ks                  # {nr}_i XOR key stream bit = nr_i
        s |= top ^ nri ^ c1.parity(s & c1.TAP_MASK)
    return s


def keys_of(uid, nt, enc8):
    """Candidate keys from one login. enc8: the 8 bytes on air, {nr} (4) then {ar} (4)."""
    enc_nr = int.from_bytes(enc8[0:4], "big")
    enc_ar = int.from_bytes(enc8[4:8], "big")
    ks_ar = enc_ar ^ c1.suc(nt, 64)        # {ar} XOR ar: 32 key stream bits after the nr feed
    inp = mfsolve._bits(uid ^ nt)
    keys = []
    for s64 in mfsolve.recover_states(ks_ar, [0] * 32):
        c = c1.Crypto1(bytes(6))
        c.s = _rollback_nr(s64, enc_nr)    # state after the uid XOR nt feed
        for i in range(31, -1, -1):
            c.back(inp[i])
        keys.append(c1.state_key(c.s))
    return keys


def fits(key, uid, nt, enc8):
    """Does the key reproduce this login's {ar}? Decrypt {nr}, then the ar key stream must agree."""
    c = c1.Crypto1(key)
    c.word(uid ^ nt)
    for k in range(4):
        c.byte(enc8[k], encrypted=True)    # feed the plain nr byte back in
    return (c.word() ^ int.from_bytes(enc8[4:8], "big")) == c1.suc(nt, 64)


def solve(uid, logins):
    """logins: (nt, enc8) of two or more logins with the same key; the keys that fit all of them."""
    (nt, enc8), rest = logins[0], logins[1:]
    return [k for k in keys_of(uid, nt, enc8) if all(fits(k, uid, n, e) for n, e in rest)]


def main(argv):
    if len(argv) != 7:
        print(__doc__.split("\n\n")[1].strip())
        return 2
    v = [int(a, 16) for a in argv]
    start = time.monotonic()
    found = solve(v[0], [_login(v[1], v[2], v[3]), _login(v[4], v[5], v[6])])
    for k in found:
        print("key", k.hex().upper())
    print("%d keys, %.1f s" % (len(found), time.monotonic() - start))
    return 0 if found else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
