# SPDX-License-Identifier: MIT
"""Find the missing keys of the Mifare Classic card in the unit's memory. docs/KEYS.md

The unit collects ("keys ..." commands), this PC calculates, the unit tries each candidate with a
login; a key is stored into the card in memory only after it opened its sector. Nothing is written
to the card, and nothing leaves this PC.
"""
import re
import subprocess
import tempfile
import time
from collections import Counter
from pathlib import Path

import mfsolve

SOLVERS = Path(__file__).absolute().parent / "solvers"
JOB_S = 60.0       # one job on the unit
DARK_S = 660.0     # darkside: the unit's 600 s and a margin
POLL_S = 0.2
TOOL_S = 120.0     # one external solver
BATCH = 23         # keys of one "keys any"
RATE = 60          # keys a second, about, for the estimate
ROUNDS = 4         # nested collections for one key


class Failed(Exception):
    pass


# ---- external solvers, optional: programs from tools/solvers, docs/KEYS.md ----

BUILD = "build it with \"python tools/solvers/build.py\", docs/KEYS.md"

_COLOUR = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")
_KEY = re.compile(r"(?<![0-9A-Fa-f])[0-9A-Fa-f]{12}(?![0-9A-Fa-f])")


def find_tool(name, folder=None):
    """The command that runs it, or None."""
    folder = Path(folder or SOLVERS)
    for f in (folder / (name + ".exe"), folder / name):
        if f.is_file():
            return [str(f)]
    return None


def run_tool(name, args, seconds=TOOL_S, folder=None, cwd=None):
    """Its standard output without colour codes."""
    cmd = find_tool(name, folder)
    if not cmd:
        raise Failed("%s is not in %s: %s" % (name, folder or SOLVERS, BUILD))
    try:
        r = subprocess.run(cmd + [str(a) for a in args], capture_output=True, text=True, timeout=seconds,
                           cwd=cwd or str(Path(cmd[-1]).parent))
    except subprocess.TimeoutExpired:
        raise Failed("%s: no end after %d s" % (name, seconds))
    except OSError as e:
        raise Failed("%s: %s" % (name, e))
    return _COLOUR.sub("", r.stdout)


def keys_in(text):
    """Every 12-digit hex word, as 6 bytes, in order and once."""
    return list(dict.fromkeys(bytes.fromhex(m) for m in _KEY.findall(text)))


def staticnested_2nt(uid, samples, folder=None):
    (n1, k1), (n2, k2) = samples
    text = run_tool("staticnested_2nt", ["%08x" % uid, "%08x" % n1, "%08x" % k1, "%08x" % n2, "%08x" % k2],
                    folder=folder)
    return keys_in(text)


def staticnested_1nt(uid, sector, sample, folder=None):
    """Candidates of one sample (nt, enc, parity error bits); the program writes them to a file."""
    nt, enc, err = sample
    with tempfile.TemporaryDirectory() as d:
        run_tool("staticnested_1nt", ["%08x" % uid, sector, "%08x" % nt, "%08x" % enc, err], folder=folder, cwd=d)
        files = sorted(Path(d).glob("keys_*.dic"))
        if not files:
            raise Failed("staticnested_1nt wrote no key file")
        return keys_in(files[0].read_text())


def nonce2key(uid, st, folder=None):
    """Darkside: UID, number, parity and answers of the 8 rounds, as "keys" gives them."""
    d = dict(zip(*[iter(st.get("darkside", "").split())] * 2))
    if not all(k in d for k in ("nt", "par", "ks")):
        raise Failed("darkside: no samples in the answer")
    return keys_in(run_tool("nonce2key", ["%08x" % uid, d["nt"].lower(), d["par"].lower(), d["ks"].lower()],
                            folder=folder))


def darkside(u, sectors, uid, say, folder=None):
    """No key at all on a weak card: one key by darkside, stored. True if found."""
    if not find_tool("nonce2key", folder):
        say("no key known, and nonce2key is not in %s: %s" % (folder or SOLVERS, BUILD))
        return False
    s, k = missing(sectors)[0]
    for _ in range(ROUNDS):  # nonce2key may want another round
        say("sector %d key %s: darkside, up to %d min" % (s, "AB"[k], DARK_S // 60))
        st = job(u, "keys darkside %d %s" % (trailer(s), "ab"[k]), seconds=DARK_S, poll=1.0)
        if st.get("state") != "done":
            say("darkside: %s" % st.get("why", st.get("state")))
            return False
        found = nonce2key(uid, st, folder)
        say("sector %d key %s: %d candidates" % (s, "AB"[k], len(found)))
        key = next((c for c in found if try_key(u, trailer(s), k, c)), None)
        if key:
            store(u, s, k, key, say)
            sectors[s][0][k] = key
            return True
    return False


def cut_pair(uid, sector, a, b):
    """For staticnested_2x1nt_rf08s, which shortens the two lists of a sector. Its input is not in
    docs/spec/, so the lists stay as they are."""
    return a, b


# ---- the unit ----

def trailer(sector):
    return sector * 4 + 3 if sector < 32 else 128 + (sector - 32) * 16 + 15


def b_is_data(access):
    """Trailer conditions 000, 001, 010: key B can be read, so it is no key."""
    try:
        b = bytes.fromhex(access)
    except ValueError:
        return False
    c1_, c2, c3 = b[1] >> 4, b[2] & 15, b[2] >> 4
    if (b[0] & 15) != (~c1_ & 15) or b[0] >> 4 != (~c2 & 15) or (b[1] & 15) != (~c3 & 15):
        return False
    return (c1_ >> 3 & 1) << 2 | (c2 >> 3 & 1) << 1 | (c3 >> 3 & 1) <= 2


def card_keys(u):
    """Per sector: [key A, key B] as bytes or None, and whether key B is data."""
    out = []
    for line in u.command("card keys"):
        w = line.split()
        if len(w) != 4 or not w[0].isdigit():
            continue
        keys = [None if k == "-" else bytes.fromhex(k) for k in w[1:3]]
        out.append((keys, b_is_data(w[3])))
    if not out:
        raise Failed("no Mifare Classic card in the unit's memory: read one first")
    return out


def parse(lines):
    """The answer to "keys" as a dict; samples as (nt, ks) and their lines."""
    st = {"samples": [], "nts": []}
    for line in lines:
        w = line.split()
        if not w:
            continue
        if w[0] == "sample":
            d = dict(zip(w[2::2], w[3::2]))
            st["samples"].append((int(d["nt"], 16), int(d["ks"], 16), d.get("fits") == "yes"))
            st.setdefault("raw", []).append((int(d["first"], 16), int(d["enc"], 16), [int(b) for b in d["par"]]))
        elif w[0] == "nt":
            st["nts"].append(int(w[1], 16))
        elif w[0] == "maker":  # maker <sector> <a|b> nt X enc X err bbbb
            d = dict(zip(w[3::2], w[4::2]))
            st.setdefault("maker", {})[int(w[1]), "ab".index(w[2])] = (int(d["nt"], 16), int(d["enc"], 16), d["err"])
        else:
            st[w[0]] = " ".join(w[1:])
    return st


def job(u, line, seconds=JOB_S, poll=POLL_S):
    """Start a job on the unit and wait for its end."""
    u.command(line)
    end = time.monotonic() + seconds
    while True:
        st = parse(u.command("keys"))
        if st.get("state") != "running":
            return st
        if time.monotonic() > end:
            u.command("keys stop")
            raise Failed("%s: no end after %d s" % (line, seconds))
        time.sleep(poll)


def try_key(u, block, slot, key):
    st = job(u, "keys try %d %s %s" % (block, "ab"[slot], key.hex().upper()))
    return st.get("try") == "good"


def missing(sectors, skip=(), data_b=False):
    """data_b: also key B where it is data; the chip maker's way can bring those bytes."""
    return [(s, k) for s, (keys, b_data) in enumerate(sectors) for k in (0, 1)
            if keys[k] is None and (data_b or not (k and b_data)) and (s, k) not in skip]


def store(u, sector, slot, key, say):
    u.command("edit key %d %s %s" % (sector, "ab"[slot], key.hex().upper()))
    say("sector %d key %s: %s" % (sector, "AB"[slot], key.hex().upper()))


def spread(u, sectors, key, say, data_b=False):
    """A new key on every sector still missing one: copies often use one key everywhere."""
    for s, k in missing(sectors, data_b=data_b):
        if try_key(u, trailer(s), k, key):
            store(u, s, k, key, say)
            sectors[s][0][k] = key


def candidates(uid, st, solver, folder=None):
    pairs = [(nt, ks) for nt, ks, _ in st["samples"]]
    if st.get("job") == "nested":
        m = re.search(r"mid (\d+) .*window (\d+) (\d+)", st.get("distances", ""))
        if not m:
            raise Failed("nested: no window in the answer")
        mid, lo, hi = (int(g) for g in m.groups())
        return mfsolve.solve_nested(uid, st["raw"], lo, hi, mid)
    if solver == "own":
        return mfsolve.solve(uid, pairs)
    if solver == "staticnested_2nt":
        return staticnested_2nt(uid, pairs, folder)
    raise Failed("unknown solver %s" % solver)


def try_list(u, block, slot, keys):
    """The first of the keys that opens, or None."""
    for i in range(0, len(keys), BATCH):
        line = "keys any %d %s %s" % (block, "ab"[slot], b"".join(keys[i:i + BATCH]).hex().upper())
        for _ in range(2):  # the card may have moved
            st = job(u, line, poll=0.05)
            if st.get("state") == "done":
                break
        if st.get("state") != "done":
            raise Failed("trying keys: %s" % st.get("why", st.get("state")))
        if st.get("any", "").startswith("good "):
            return bytes.fromhex(st["any"][5:])
    return None


def run_maker(u, say=print, folder=None):
    """Static encrypted numbers, collected through the chip maker's key: collect, calculate, try, store."""
    if not find_tool("staticnested_1nt", folder):
        raise Failed("staticnested_1nt is not in %s: %s" % (folder or SOLVERS, BUILD))
    sectors = card_keys(u)
    st = job(u, "keys maker")
    if st.get("state") != "done":
        raise Failed("collecting: %s" % st.get("why", st.get("state")))
    uid, samples = int(st["uid"], 16), st.get("maker", {})
    say("card %08X %s: %s samples" % (uid, st.get("chip", ""), st.get("samples")))
    for key in dict.fromkeys(k for keys, _ in sectors for k in keys if k):
        spread(u, sectors, key, say, data_b=True)

    lists = {}
    for s, k in missing(sectors, data_b=True):
        if (s, k) in samples:
            start = time.monotonic()
            lists[s, k] = staticnested_1nt(uid, s, samples[s, k], folder)
            say("sector %d key %s: %d candidates in %.0f s" %
                (s, "AB"[k], len(lists[s, k]), time.monotonic() - start))
    for s in sorted({s for s, _ in lists}):
        if (s, 0) in lists and (s, 1) in lists:
            lists[s, 0], lists[s, 1] = cut_pair(uid, s, lists[s, 0], lists[s, 1])
    # a candidate of two sectors is almost surely a key: those first
    seen = Counter(key for s in {s for s, _ in lists}
                   for key in set(lists.get((s, 0), [])) | set(lists.get((s, 1), [])))
    shared = {key for key, n in seen.items() if n > 1}
    say("%d candidates are in more than one sector" % len(shared))

    for only_shared in (True, False):
        for s, k in sorted(lists, key=lambda t: len(lists[t])):
            if sectors[s][0][k]:
                continue
            todo = [c for c in lists[s, k] if (c in shared) == only_shared]
            if not only_shared:
                say("sector %d key %s: trying %d, at most %.0f min" % (s, "AB"[k], len(todo), len(todo) / RATE / 60))
            key = try_list(u, trailer(s), k, todo)
            if key:
                store(u, s, k, key, say)
                sectors[s][0][k] = key
                spread(u, sectors, key, say, data_b=True)
    left = missing(sectors)
    if left:
        say("still missing: " + ", ".join("%d%s" % (s, "AB"[k]) for s, k in left))
    else:
        say("all keys known; SAVE the card")
    return left


def run(u, say=print, solver="own", folder=None):
    """The whole: kind, collect, calculate, try, store. Returns what is still missing."""
    if solver == "fm11rf08s":
        return run_maker(u, say, folder)
    sectors = card_keys(u)
    st = job(u, "keys kind")
    if st.get("state") != "done":
        raise Failed("kind of card: %s" % st.get("why", st.get("state")))
    kind, uid = st.get("kind"), int(st["uid"], 16)
    say("card %08X, kind %s, %d sectors" % (uid, kind, len(sectors)))
    if kind not in ("static", "weak"):
        say("a card of kind %s cannot be done here: see docs/KEYS.md" % kind)
        return missing(sectors)
    if solver == "staticnested_2nt" and kind != "static":
        raise Failed("staticnested_2nt is for static cards only")
    method = "static" if kind == "static" else "nested"
    if kind == "weak" and not any(k for keys, _ in sectors for k in keys) and missing(sectors):
        darkside(u, sectors, uid, say, folder)
    for s, k in [(s, k) for s, (keys, _) in enumerate(sectors) for k in (0, 1) if keys[k]]:
        spread(u, sectors, sectors[s][0][k], say)
        break
    given_up = set()
    while True:
        todo = missing(sectors, given_up)
        known = [(s, k) for s, (keys, _) in enumerate(sectors) for k in (0, 1) if keys[k]]
        if not todo:
            break
        if not known:
            say("no key known: find one first, with the key lists of READ")
            break
        (ks_, kk), (ts, tk) = known[0], todo[0]
        line = "keys %s %d %s %d %s" % (method, trailer(ks_), "ab"[kk], trailer(ts), "ab"[tk])
        key = None
        for _ in range(ROUNDS if method == "nested" else 1):  # the window of nested may miss
            st = job(u, line)
            if st.get("state") != "done" or len(st["samples"]) < 2:
                say("sector %d key %s: %s" % (ts, "AB"[tk], st.get("why", st.get("state"))))
                break
            start = time.monotonic()
            found = candidates(uid, st, solver, folder)
            say("sector %d key %s: %d candidates in %.0f s" % (ts, "AB"[tk], len(found), time.monotonic() - start))
            key = next((c for c in found if try_key(u, trailer(ts), tk, c)), None)
            if key:
                break
        if not key:
            say("sector %d key %s: not found" % (ts, "AB"[tk]))
            given_up.add((ts, tk))
            continue
        store(u, ts, tk, key, say)
        sectors[ts][0][tk] = key
        spread(u, sectors, key, say)
    left = missing(sectors)
    if left:
        say("still missing: " + ", ".join("%d%s" % (s, "AB"[k]) for s, k in left))
    else:
        say("all keys known; READ the card again for its data")
    return left
