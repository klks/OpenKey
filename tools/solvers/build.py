#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the key solvers into tools/openkey/solvers/, where unit.py looks for them. docs/KEYS.md

Compiler: $CC, else cc/gcc/clang on PATH. It must take GNU C and have pthread.
"""
import os
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).absolute().parent
OUT = HERE.parent / "openkey" / "solvers"
CRAPTO1 = ["common/crapto1/crapto1.c", "common/crapto1/crypto1.c", "common/bucketsort.c"]
PROGRAMS = {
    "nonce2key": ["card_only/nonce2key.c"],
    "staticnested_1nt": ["card_only/staticnested_1nt.c"],
    "staticnested_2nt": ["card_only/staticnested_2nt.c", "card_only/nested_util.c"],
    "mfkey32v2": ["card_reader/mfkey32v2.c", "common/util_posix.c"],
}
NEEDED = """The solvers need GCC or Clang with pthread; Visual Studio's cl cannot build them.
Windows: MSYS2 (or ProxSpace) with its MinGW 64-bit GCC, its mingw64/bin folder on PATH or gcc.exe in CC.
Linux: the packages gcc and libc6-dev or their like. macOS: the Xcode command line tools."""
PROBE = "#include <pthread.h>\n#ifndef __GNUC__\n#error GNU C needed\n#endif\nint main(void) { return 0; }\n"


def compiler():
    """The compiler and an environment in which it finds its own DLLs."""
    name = os.environ.get("CC")
    cc = shutil.which(name) if name else next(filter(None, map(shutil.which, ("cc", "gcc", "clang"))), None)
    if not cc:
        sys.exit(("CC=%s was not found.\n" % name if name else "No C compiler found.\n") + NEEDED)
    env = dict(os.environ, PATH=str(Path(cc).absolute().parent) + os.pathsep + os.environ.get("PATH", ""))
    try:
        r = subprocess.run([cc, "-E", "-x", "c", "-"], input=PROBE, capture_output=True, text=True, env=env)
        good = r.returncode == 0
    except OSError:
        good = False
    if not good:
        sys.exit("%s cannot be used here.\n%s" % (cc, NEEDED))
    return str(Path(cc).absolute()), env


def main():
    cc, env = compiler()
    flags = ["-O3", "-D_ISOC99_SOURCE", "-pthread", "-Iinclude", "-Icommon"]
    if os.name == "nt":
        flags.append("-static")  # no libwinpthread-1.dll beside the programs
    OUT.mkdir(parents=True, exist_ok=True)
    for name, files in PROGRAMS.items():
        exe = OUT / (name + (".exe" if os.name == "nt" else ""))
        r = subprocess.run([cc] + flags + files + CRAPTO1 + ["-o", str(exe)], cwd=HERE, env=env)
        if r.returncode:
            sys.exit("%s: compile failed" % name)
        print("built", exe)


if __name__ == "__main__":
    main()
