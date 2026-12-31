# Built key solvers

`python tools/solvers/build.py` puts its programs here; git ignores them. `unit.py keys` and `unit.py capture` start them as
programs. They are GPL-3.0-or-later, from the Proxmark3 project: source, licence and authors in `tools/solvers/`.

What needs them: darkside (`nonce2key`) and `--solver fm11rf08s` (`staticnested_1nt`). Optional: `--solver staticnested_2nt`
and `--solver mfkey32v2`. The own solver needs none. More: `docs/KEYS.md`, "Other solvers".
