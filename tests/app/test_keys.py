# SPDX-License-Identifier: MIT
"""tools/openkey: Crypto1, the key solver and "unit.py keys" against a card model; no unit is touched."""
import json
import os
import random
import sys
import tempfile
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).absolute().parents[2] / "tools" / "openkey"))
import capturekeys  # noqa: E402
import crypto1 as c1  # noqa: E402
import findkeys  # noqa: E402
import mfreader  # noqa: E402
import mfsolve  # noqa: E402

CASES = 20  # for each method


def crypto_cases(check):
    # docs/spec/attacks.md section 2
    for n, want in ((64, 0x63E5BCA7), (96, 0x993730BD), (160, 0x7EEF3586), (320, 0x322BC14D), (480, 0x214904F0)):
        check(c1.suc(0x01200145, n) == want, "suc %d" % n)
    check(c1.distance(0x01200145, 0x322BC14D, 400) == 320, "distance")
    check(c1.on_register(0x01200145) and not c1.on_register(0x01200146), "on the register")

    # a published trace, key FF..: {ar} and {at} must decrypt to suc 64 and 96 of nt
    uid, nt, enr, ear, eat = 0x9C599B32, 0x82A4166C, 0xA1E458CE, 0x6EEA41E0, 0x5CADF439
    c = c1.Crypto1(b"\xff" * 6)
    c.word(uid ^ nt)
    for k in range(4):
        e = c1.be(enr, k)
        c.byte(e, encrypted=True)
    check(ear ^ c.word() == c1.suc(nt, 64), "trace: ar")
    check(eat ^ c.word() == c1.suc(nt, 96), "trace: at")

    rng = random.Random(1)
    for _ in range(20):
        key = bytes(rng.getrandbits(8) for _ in range(6))
        uid, nt, nr = (rng.getrandbits(32) for _ in range(3))
        # reader and card agree
        r, frame, par = c1.reader_login(key, uid, nt, nr)
        card = c1.card_start(key, uid, nt)
        got_nr = 0
        ok = True
        for k in range(4):
            p = frame[k] ^ card.byte(frame[k], encrypted=True)
            got_nr = got_nr << 8 | p
            ok &= par[k] == c1.odd_parity(p) ^ card.peek()
        ar = int.from_bytes(frame[4:], "big") ^ card.word()
        check(ok and got_nr == nr and ar == c1.suc(nt, 64), "reader and card agree")
        check(r.s == card.s, "same state after the login")
        # nested: decrypt with the key; parity as the card sends it
        ent, epar = c1.nested_answer(key, uid, nt)
        check(c1.nested_decrypt(key, uid, ent) == nt, "nested decrypt")
        ks = ent ^ nt
        check(all(epar[k] == c1.odd_parity(c1.be(nt, k)) ^ (ks >> (16 - 8 * k) & 1) for k in range(3)),
              "parity bits as attacks.md section 5")
        # back undoes bit
        s = c1.Crypto1(key)
        s.word(uid ^ nt)
        for k in (3, 2, 1, 0):
            for i in range(7, -1, -1):
                s.back(c1.be(uid ^ nt, k) >> i & 1)
        check(c1.state_key(s.s) == key, "steps back to the key")


def stream(key, uid, nt):
    return c1.Crypto1(key).word(uid ^ nt)


def solver_case(seed):
    """A card with a random key: static (seed even) or weak; True if the key is among the candidates."""
    rng = random.Random(seed)
    key = bytes(rng.getrandbits(8) for _ in range(6))
    uid = rng.getrandbits(32)
    if seed % 2 == 0:
        nts = [c1.suc(0x01200145, 160), c1.suc(0x01200145, 320)]
        found = mfsolve.solve(uid, [(nt, stream(key, uid, nt)) for nt in nts])
    else:  # a spread of 30 steps, as measured on the unit
        mid = rng.randrange(130, 1150)
        found = mfsolve.solve_nested(uid, [nested_sample(rng, key, uid, mid + rng.randint(-15, 15)) for _ in range(3)],
                                     mid - 23, mid + 23, mid)
    return key in found and len(found) <= 4


def nested_sample(rng, key, uid, distance):
    """(first, enc, par) of a login inside a login, the true number this many steps after first."""
    first = c1.suc(0x01200145, rng.randrange(65535))
    enc, par = c1.nested_answer(key, uid, c1.suc(first, distance))
    return first, enc, par


def dark_rounds(key, uid, nt):
    """Parity bits (bit i for byte i) and answers XOR 5 of the 8 rounds, as the card takes them."""
    par, ks = [], []
    for r in range(8):
        c = c1.card_start(key, uid, nt)
        p = 0
        for i, b in enumerate([0, 0, 0, r << 5, 0, 0, 0, 0]):
            plain = b ^ c.byte(b if i < 4 else 0, encrypted=i < 4)
            p |= (c1.odd_parity(plain) ^ c.peek()) << i
        par.append(p)
        ks.append(sum(c.bit() << i for i in range(4)))
    return par, ks


def dark_fits(key, uid, nt):
    """The key stream of reader number byte 3 is the same in all rounds: nonce2key needs that. docs/KEYS.md"""
    seen = set()
    for r in range(8):
        c = c1.card_start(key, uid, nt)
        seen.add([c.byte(b, encrypted=True) for b in (0, 0, 0, r << 5)][3])
    return len(seen) == 1


def flow_case(kind, seed):
    """findkeys.run() on the model: all keys found, nothing wrong stored."""
    u = FakeUnit(kind, seed)
    left = findkeys.run(u, lambda s: None)
    want = [(s, k) for s in range(16) for k in (0, 1) if not (k and u.b_data[s])]
    return (not left and all(u.memory[s][k] == u.card[s][k] for s, k in want),
            not u.wrong_stored and u.memory[5][1] is None and (kind != "weak" or not u.misses))


def solver_cases(check):
    """Each case in a process of its own, the two flows of flow_cases() beside them."""
    with ProcessPoolExecutor(max_workers=max(1, min(8, (os.cpu_count() or 2) - 1))) as pool:
        flows = [pool.submit(flow_case, kind, seed) for kind, seed in (("static", 1), ("weak", 2))]
        got = list(pool.map(solver_case, range(2 * CASES)))
        for (kind, f) in zip(("static", "weak"), flows):
            found, clean = f.result()
            check(found, "%s: all keys found" % kind)
            check(clean, "%s: nothing wrong stored, a missed window collected again" % kind)
    check(all(got[0::2]), "static nested: %d of %d" % (sum(got[0::2]), CASES))
    check(all(got[1::2]), "nested: %d of %d" % (sum(got[1::2]), CASES))


class FakeUnit:
    """The commands findkeys.py uses, on a card model with Crypto1: kind "static", "weak" or "hard"."""

    def __init__(self, kind, seed):
        rng = self.rng = random.Random(seed)
        self.kind, self.uid = kind, rng.getrandbits(32)
        shared = bytes(rng.getrandbits(8) for _ in range(6))
        self.card = [[shared if rng.random() < 0.9 else bytes(rng.getrandbits(8) for _ in range(6))
                      for _ in range(2)] for _ in range(16)]
        self.card[0][0] = b"\xff" * 6
        self.b_data = [s == 5 for s in range(16)]  # sector 5: key B is data
        self.memory = [[self.card[0][0], None]] + [[None, None] for _ in range(15)]
        self.status, self.tries, self.wrong_stored, self.misses, self.darks = ["state idle"], 0, 0, 1, 0

    def sector(self, block):
        return block // 4 if block < 128 else 32 + (block - 128) // 16

    def command(self, line):
        w = line.split()
        if line == "card keys":
            return ["%d %s %s %s" % (s, *(k.hex().upper() if k else "-" for k in self.memory[s]),
                                     "FF0780" if self.b_data[s] else "7F0788") for s in range(16)]
        if line == "keys":
            return self.status
        if w[:2] == ["edit", "key"]:
            s, k, key = int(w[2]), "ab".index(w[3]), bytes.fromhex(w[4])
            self.memory[s][k] = key
            self.wrong_stored += key != self.card[s][k]
            return []
        head = ["state done", "job " + w[1], "uid %08X" % self.uid]
        if w[1] == "kind":
            self.status = head + ["kind " + self.kind]
        elif w[1] == "darkside":
            self.darks += 1
            s, k = self.sector(int(w[2])), "ab".index(w[3])
            nt = c1.suc(0x01200145, self.rng.randrange(65535))
            par, ks = dark_rounds(self.card[s][k], self.uid, nt)
            self.status = head + ["kind weak", "target %s %s" % (w[2], w[3].upper()), "rounds 8 of 8",
                                  "darkside nt %08X par %s ks %s sent 000000E000000000" %
                                  (nt, bytes(par).hex().upper(), bytes(ks).hex().upper()), "fails 0"]
        elif w[1] == "try":
            self.tries += 1
            s, k = self.sector(int(w[2])), "ab".index(w[3])
            self.status = head + ["try " + ("good" if bytes.fromhex(w[4]) == self.card[s][k] else "refused")]
        elif w[1] in ("static", "nested"):
            ks_, kk, ts, tk = self.sector(int(w[2])), "ab".index(w[3]), self.sector(int(w[4])), "ab".index(w[5])
            if self.memory[ks_][kk] != self.card[ks_][kk]:
                self.status = ["state failed", "job " + w[1], "why the known key was refused"]
                return []
            lines = list(head)
            key = self.card[ts][tk]
            if self.kind == "static":
                for n in range(2):
                    nt = c1.suc(0x01200145, 160 * (n + 1))
                    ks = stream(key, self.uid, nt)
                    lines.append("sample %d first 01200145 enc %08X par 0000 err 0000 nt %08X ks %08X fits yes"
                                 % (n, nt ^ ks, nt, ks))
            else:
                lines.append("distances 817 827 mid 822 from 17, window 809 835")  # narrow: the wide one is in solver_case
                for n in range(3):
                    # the first collection misses the window once: findkeys collects again
                    d = 850 if self.misses and n == 0 else 822 + self.rng.randint(-5, 5)
                    first, enc, par = nested_sample(self.rng, key, self.uid, d)
                    lines.append("sample %d first %08X enc %08X par %s err 0000 nt %08X ks %08X fits yes cands 6"
                                 % (n, first, enc, "".join(map(str, par)), first, enc ^ first))
                self.misses = 0
            self.status = lines
        return []


class MakerUnit(FakeUnit):
    """A static encrypted card read with the chip maker's key: "keys maker" and "keys any"."""

    def __init__(self, seed):
        super().__init__("static", seed)
        rng = self.rng
        shared = bytes(rng.getrandbits(8) for _ in range(6))
        self.card = [[bytes(rng.getrandbits(8) for _ in range(6)) for _ in range(2)] for _ in range(16)]
        for s in (2, 3, 4):
            self.card[s][0] = shared  # one key in several sectors
        self.memory = [[None, None] for _ in range(16)]
        self.nts = [[(rng.getrandbits(32), rng.getrandbits(32)) for _ in range(2)] for _ in range(16)]
        self.batches, self.first = 0, []

    def command(self, line):
        w = line.split()
        if w[:2] == ["keys", "maker"]:
            self.status = ["state done", "job maker", "uid %08X" % self.uid, "backdoor A396EFA4E24F", "chip FM11RF08S"]
            self.status += ["maker %d %s nt %08X enc %08X err 0101" % (s, "ab"[k], *self.nts[s][k])
                            for s in range(16) for k in (0, 1)]
            self.status += ["samples 32 of 32", "fails 0"]
            return []
        if w[:2] == ["keys", "any"]:
            s, k = self.sector(int(w[2])), "ab".index(w[3])
            keys = [bytes.fromhex(w[4][i:i + 12]) for i in range(0, len(w[4]), 12)]
            self.batches += 1
            self.first.append((s, k, keys[0]))
            assert len(keys) <= findkeys.BATCH and len(line) < 300
            hit = self.card[s][k] in keys
            self.status = ["state done", "job any", "uid %08X" % self.uid,
                           "any good " + self.card[s][k].hex().upper() if hit else "any none", "tried %d" % len(keys)]
            return []
        return super().command(line)


# a stand-in for staticnested_1nt: the key among others, in a file as the program writes it
ONE_NT = """import json, random, sys
uid, sector, nt, enc, err = sys.argv[1:]
assert len(uid) == len(nt) == len(enc) == 8 and len(err) == 4
truth = json.load(open(%r))
rng = random.Random(nt)
keys = ["%%012x" %% rng.getrandbits(48) for _ in range(60)]
keys.insert(rng.randrange(60), truth[nt])
open("keys_%%s_%%02d_%%s.dic" %% (uid, int(sector), nt), "w").write("\\n".join(keys) + "\\n")
"""


def maker_cases(check):
    u = MakerUnit(7)
    with tempfile.TemporaryDirectory() as d:
        truth = {"%08x" % u.nts[s][k][0]: u.card[s][k].hex() for s in range(16) for k in (0, 1)}
        (Path(d) / "truth.json").write_text(json.dumps(truth))
        stub = Path(d) / "staticnested_1nt.py"
        stub.write_text(ONE_NT % str(Path(d) / "truth.json"))
        old = findkeys.find_tool
        findkeys.find_tool = lambda name, folder=None: [sys.executable, str(stub)] if name == "staticnested_1nt" else None
        try:
            said = []
            left = findkeys.run(u, said.append, solver="fm11rf08s")
        finally:
            findkeys.find_tool = old
        want = [(s, k) for s in range(16) for k in (0, 1) if not (k and u.b_data[s])]
        check(not left and all(u.memory[s][k] == u.card[s][k] for s, k in want), "fm11rf08s: all keys found\n%s" % said)
        check(not u.wrong_stored, "fm11rf08s: nothing wrong stored")
        check(u.first[0][2] == u.card[2][0], "fm11rf08s: the key of several sectors first")
        try:
            findkeys.run(MakerUnit(8), said.append, solver="fm11rf08s", folder=d + "/none")
            check(False, "fm11rf08s without the program")
        except findkeys.Failed as e:
            check("staticnested_1nt" in str(e) and "tools/solvers/build.py" in str(e), "the missing program is named")


# a stand-in for nonce2key: checks the rounds against the true key; no key the first time, then a wrong one and it
NONCE2KEY = """import json, os, sys
sys.path.insert(0, %r)
import crypto1 as c1
sys.path.insert(0, %r)
from test_keys import dark_rounds
uid, nt, par, ks = sys.argv[1:]
assert len(uid) == len(nt) == 8 and len(par) == len(ks) == 16
key = bytes.fromhex(json.load(open(%r))[uid])
mark = os.path.join(os.path.dirname(%r), "asked")
if not os.path.exists(mark):
    open(mark, "w").close()
    print("\\x1b[33mno key, another round\\x1b[0m")
elif dark_rounds(key, int(uid, 16), int(nt, 16)) == (list(bytes.fromhex(par)), list(bytes.fromhex(ks))):
    print("key recovered: 112233445566")
    print("key recovered: \\x1b[32m" + key.hex() + "\\x1b[0m")
"""


def dark_cases(check):
    tools, here = str(Path(__file__).absolute().parents[2] / "tools" / "openkey"), str(Path(__file__).absolute().parent)
    with tempfile.TemporaryDirectory() as d:
        u = FakeUnit("weak", 4)
        u.memory[0][0] = None  # no key at all
        truth = Path(d) / "truth.json"
        truth.write_text(json.dumps({"%08x" % u.uid: u.card[0][0].hex()}))
        stub = Path(d) / "nonce2key.py"
        stub.write_text(NONCE2KEY % (tools, here, str(truth), str(truth)))
        old = findkeys.find_tool
        findkeys.find_tool = lambda name, folder=None: [sys.executable, str(stub)] if name == "nonce2key" else None
        try:
            said = []
            left = findkeys.run(u, said.append)
        finally:
            findkeys.find_tool = old
        want = [(s, k) for s in range(16) for k in (0, 1) if not (k and u.b_data[s])]
        check(not left and all(u.memory[s][k] == u.card[s][k] for s, k in want),
              "darkside: all keys found\n%s" % "\n".join(said))
        check(u.darks == 2 and not u.wrong_stored, "darkside: collected again once, nothing wrong stored")

    said = []
    u = FakeUnit("weak", 5)
    u.memory[0][0] = None
    left = findkeys.run(u, said.append, folder=d + "/none")
    check(len(left) == 31 and not u.darks and any("nonce2key" in s and "tools/solvers/build.py" in s for s in said),
          "darkside without nonce2key: named, nothing collected")
    u = FakeUnit("static", 6)
    u.memory[0][0] = None
    left = findkeys.run(u, said.append)
    check(len(left) == 31 and not u.darks, "static card without a key: no darkside")


def reader_cases(check):
    """The reader attack (mfreader.py) and the capture flow (capturekeys.py)."""
    # docs/spec/card_mode.md section 4: two logins with the same key give A0A1A2A3A4A5, FF fits neither
    uid = 0x12345678
    logins = [(0x1AD8DF2B, bytes.fromhex("1D316024620EF048")),
              (0x30D6CB07, bytes.fromhex("C52077E2837AC61A"))]
    found = mfreader.solve(uid, logins)
    check(found == [bytes.fromhex("A0A1A2A3A4A5")], "reader attack: spec vector gives %s" % [k.hex() for k in found])
    check(not mfreader.fits(bytes.fromhex("FFFFFFFFFFFF"), uid, *logins[0]), "reader attack: FF does not fit")

    rng = random.Random(11)
    ok = 0
    for _ in range(6):
        key = bytes(rng.getrandbits(8) for _ in range(6))
        card = rng.getrandbits(32)
        ls = []
        for _ in range(2):  # a fresh card number and reader number each time, as mfkey32v2 allows
            nt, nr = rng.getrandbits(32), rng.getrandbits(32)
            ls.append((nt, c1.reader_login(key, card, nt, nr)[1]))
        got = mfreader.solve(card, ls)
        ok += key in got and len(got) <= 2
    check(ok == 6, "reader attack: %d of 6 random keys" % ok)

    # the capture flow: parse the file form and the command form, group, solve
    key = bytes.fromhex("A0A1A2A3A4A5")
    card = 0x04A1B2C3
    file_lines = ["OpenKey captured reader logins", "uid block key nt nr ar"]
    cmd_lines = ["state idle", "uid %08X" % card, "logins 2 of 8"]
    for nr in (0x11223344, 0x55667788):
        nt = rng.getrandbits(32)
        frame = c1.reader_login(key, card, nt, nr)[1]
        enr, ear = int.from_bytes(frame[:4], "big"), int.from_bytes(frame[4:], "big")
        file_lines.append("%08X 04 A %08X %08X %08X" % (card, nt, enr, ear))
        cmd_lines.append("login 0 04 A nt %08X nr %08X ar %08X" % (nt, enr, ear))
    for src, name in ((file_lines, "file"), (cmd_lines, "command")):
        parsed = capturekeys.parse(src)
        check(len(parsed) == 2 and parsed[0][0] == card and parsed[0][2] == "A", "capture parse (%s): %s" % (name, parsed))
        run = capturekeys.run(src, say=lambda s: None)
        check(run.get((card, 4, "A")) == [key], "capture run (%s): %s" % (name, run))
    check(capturekeys.all_keys({(card, 4, "A"): [key]}) == ["A0A1A2A3A4A5"], "capture all_keys")


def built_cases(check):
    """The programs of tools/solvers, those that are built. Returns the others."""
    rng = random.Random(21)
    absent = [n for n in ("mfkey32v2", "nonce2key", "staticnested_1nt", "staticnested_2nt") if not findkeys.find_tool(n)]

    if "mfkey32v2" not in absent:
        # docs/spec/card_mode.md section 4
        logins = [(0x1AD8DF2B, 0x1D316024, 0x620EF048), (0x30D6CB07, 0xC52077E2, 0x837AC61A)]
        got = capturekeys.solve_group(0x12345678, logins, "mfkey32v2")
        check(got == [bytes.fromhex("A0A1A2A3A4A5")], "mfkey32v2: spec vector gives %s" % [k.hex() for k in got])

    dark = 0
    while dark < 4 and "nonce2key" not in absent:
        key, uid, nt = rng.randbytes(6), rng.getrandbits(32), c1.suc(0x01200145, rng.randrange(65535))
        if not dark_fits(key, uid, nt):
            continue
        dark += 1
        par, ks = dark_rounds(key, uid, nt)
        got = findkeys.nonce2key(uid, {"darkside": "nt %08X par %s ks %s" % (nt, bytes(par).hex(), bytes(ks).hex())})
        check(got == [key], "nonce2key: %s, not %s" % ([k.hex() for k in got], key.hex()))

    for sector in range(4):
        key, uid = rng.randbytes(6), rng.getrandbits(32)
        nts = [c1.suc(0x01200145, 160), c1.suc(0x01200145, 320)]
        if "staticnested_1nt" not in absent:
            enc, par = c1.nested_answer(key, uid, nts[0])
            err = "".join(str(p ^ o) for p, o in zip(par, c1.odd_parity_bits(enc)))
            got = findkeys.staticnested_1nt(uid, sector, (nts[0], enc, err))
            check(key in got and len(got) < 200000, "staticnested_1nt: %s in %d" % (key in got, len(got)))
        if "staticnested_2nt" not in absent:
            got = findkeys.staticnested_2nt(uid, [(nt, stream(key, uid, nt)) for nt in nts])
            check(key in got and len(got) <= 4, "staticnested_2nt: %s in %d" % (key in got, len(got)))
    return absent


def flow_cases(check):
    said = []
    u = FakeUnit("hard", 3)
    left = findkeys.run(u, said.append)
    check(len(left) == 30 and "cannot be done here" in said[-1], "hard: nothing tried")

    # an external solver: a stand-in that answers in colour, as the documented form
    with tempfile.TemporaryDirectory() as d:
        stub = Path(d) / "staticnested_2nt.py"
        stub.write_text("import sys\nprint('\\x1b[32m[+]\\x1b[0m args ' + ' '.join(sys.argv[1:]))\n"
                        "print('\\x1b[32mkey: A0A1A2A3A4A5\\x1b[0m')\n")
        old = findkeys.find_tool
        findkeys.find_tool = lambda name, folder=None: [sys.executable, str(stub)] if name == "staticnested_2nt" else None
        try:
            got = findkeys.staticnested_2nt(0x0A1B2C3D, [(0x7EEF3586, 0x5D1E7C44), (0x322BC14D, 0x1F60A9E2)])
            check(got == [bytes.fromhex("A0A1A2A3A4A5")], "stand-in solver: %s" % got)
        finally:
            findkeys.find_tool = old
        try:
            findkeys.run_tool("staticnested_2nt", [], folder=d)
            check(False, "a missing solver")
        except findkeys.Failed as e:
            check("tools/solvers/build.py" in str(e), "a missing solver points to its build script")
    check(findkeys.b_is_data("FF0780") and not findkeys.b_is_data("7F0788"), "key B as data")


def run():
    bad = 0
    count = 0

    def check(cond, what):
        nonlocal bad, count
        count += 1
        if not cond:
            print("FAIL keys.py:", what)
            bad += 1

    crypto_cases(check)
    solver_cases(check)
    reader_cases(check)
    flow_cases(check)
    maker_cases(check)
    dark_cases(check)
    absent = built_cases(check)
    if absent:
        print("  keys.py: SKIPPED, not built: %s; python tools/solvers/build.py" % ", ".join(absent))
    print("  keys.py: %d checks, %d failures" % (count, bad))
    return bad


if __name__ == "__main__":
    sys.exit(1 if run() else 0)
