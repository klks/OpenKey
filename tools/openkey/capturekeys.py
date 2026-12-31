# SPDX-License-Identifier: MIT
"""Find a reader's Mifare Classic keys from the logins the unit captured. docs/KEYS.md

The unit records a reader's logins to logs/captured.txt (or they can be read with the "capture"
command). Each login is UID, block, key type, the card number nt and the reader's encrypted
{nr}{ar}. Two logins with the same key give the key; the solver is mfreader.py (own), or the
optional external mfkey32v2 (Proxmark3, built by tools/solvers/build.py). Nothing leaves this PC.
"""
import re
import time

import findkeys
import mfreader

# file line: "uid block key nt nr ar", all hex, first byte on air first
_LINE = re.compile(r"([0-9A-Fa-f]{8})\s+([0-9A-Fa-f]{1,2})\s+([ABab])"
                   r"\s+([0-9A-Fa-f]{8})\s+([0-9A-Fa-f]{8})\s+([0-9A-Fa-f]{8})\s*$")


def parse(lines):
    """Logins as (uid, block, key 'A'/'B', nt, nr, ar), from the file or the "capture" command."""
    out, uid = [], None
    for line in lines:
        w = line.split()
        if len(w) == 2 and w[0] == "uid":
            try:
                uid = int(w[1], 16)
            except ValueError:
                uid = None
            continue
        m = _LINE.match(line.strip())
        if m:
            u, block, key, nt, nr, ar = m.groups()
            out.append((int(u, 16), int(block, 16), key.upper(), int(nt, 16), int(nr, 16), int(ar, 16)))
        elif len(w) >= 10 and w[0] == "login" and uid is not None:
            d = dict(zip(w[4::2], w[5::2]))
            if all(k in d for k in ("nt", "nr", "ar")):
                out.append((uid, int(w[2], 16), w[3].upper(), int(d["nt"], 16), int(d["nr"], 16), int(d["ar"], 16)))
    return out


def group(logins):
    """By (uid, block, key); each a list of (nt, nr, ar) that share the key."""
    g = {}
    for uid, block, key, nt, nr, ar in logins:
        g.setdefault((uid, block, key), []).append((nt, nr, ar))
    return g


def solve_group(uid, samples, solver="own", folder=None):
    """samples: (nt, nr, ar) with the same key, two or more; the candidate keys as bytes."""
    if solver == "own":
        logins = [(nt, nr.to_bytes(4, "big") + ar.to_bytes(4, "big")) for nt, nr, ar in samples]
        return mfreader.solve(uid, logins)
    if solver == "mfkey32v2":
        (n1, r1, a1), (n2, r2, a2) = samples[0], samples[1]
        args = ["%08x" % v for v in (uid, n1, r1, a1, n2, r2, a2)]
        return findkeys.keys_in(findkeys.run_tool("mfkey32v2", args, folder=folder))
    raise findkeys.Failed("unknown solver %s; use own or mfkey32v2" % solver)


def run(lines, say=print, solver="own", folder=None):
    """Parse, group, solve. Returns {(uid, block, key): [keys as bytes]} for the groups solved."""
    logins = parse(lines)
    if not logins:
        say("no captured logins found")
        return {}
    found = {}
    for (uid, block, key), samples in sorted(group(logins).items()):
        where = "uid %08X block %d key %s" % (uid, block, key)
        if len(samples) < 2:
            say("%s: only %d login, two with the same key are needed" % (where, len(samples)))
            continue
        start = time.monotonic()
        keys = solve_group(uid, samples, solver, folder)
        say("%s: %d candidate%s in %.0f s" % (where, len(keys), "" if len(keys) == 1 else "s",
                                              time.monotonic() - start))
        for k in keys:
            say("  %s" % k.hex().upper())
        if keys:
            found[uid, block, key] = keys
    return found


def all_keys(found):
    """Every candidate key as a 12-hex string, in order and once."""
    return list(dict.fromkeys(k.hex().upper() for keys in found.values() for k in keys))
