# SPDX-License-Identifier: GPL-3.0-or-later
"""Run independent emulator jobs in parallel, each with its own flash file.

    runjobs.py [-j N] [--flash-seed IMAGE] [--out DIR] -- "cmd args" "cmd args"
    runjobs.py --file jobs.txt            (one command per line, # comments)

Each job sees STM32EMU_FLASH_DIR=DIR/jobNN/flash: an SPI flash the board would
write back (or any image whose name contains "scratch") is copied there first,
from IMAGE if given, so no two jobs share a file.  Output goes to
DIR/jobNN/log.txt.  Exit status is the number of failed jobs.
"""

import argparse
import os
import shlex
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

#: A third of the cores, at most 8: other work shares the machine.
DEFAULT_JOBS = max(1, min(8, (os.cpu_count() or 2) // 3))


def run_one(index: int, command: str, out: Path, seed: str | None) -> tuple:
    work = out / f"job{index:02d}"
    (work / "flash").mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, STM32EMU_FLASH_DIR=str(work / "flash"), STM32EMU_JOB=str(index),
               PYTHONUNBUFFERED="1", PYTHONDONTWRITEBYTECODE="1")
    if seed:
        env["STM32EMU_FLASH_SEED"] = str(Path(seed).resolve())
    args = shlex.split(command, posix=os.name != "nt")
    args = [a[1:-1] if len(a) > 1 and a[0] == a[-1] == '"' else a for a in args]
    if args[0].endswith(".py"):
        args.insert(0, sys.executable)
    start = time.time()
    with open(work / "log.txt", "w", encoding="utf-8") as log:
        try:
            code = subprocess.run(args, env=env, stdout=log, stderr=subprocess.STDOUT).returncode
        except OSError as exc:
            log.write(f"{exc}\n")
            code = 127
    return index, code, time.time() - start, work / "log.txt", command


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-j", "--jobs", type=int, default=DEFAULT_JOBS)
    ap.add_argument("--flash-seed", help="image every job's flash starts from")
    ap.add_argument("--out", help="where the job folders go (default: a new temp dir)")
    ap.add_argument("--file", help="commands, one per line")
    ap.add_argument("commands", nargs="*")
    args = ap.parse_args(argv)

    commands = list(args.commands)
    if args.file:
        for line in Path(args.file).read_text(encoding="utf-8").splitlines():
            if line.strip() and not line.lstrip().startswith("#"):
                commands.append(line.strip())
    if not commands:
        ap.error("no commands")
    out = Path(args.out or tempfile.mkdtemp(prefix="emujobs-")).resolve()

    start = time.time()
    failed = 0
    with ThreadPoolExecutor(max(1, args.jobs)) as pool:
        futures = [pool.submit(run_one, i, c, out, args.flash_seed)
                   for i, c in enumerate(commands)]
        for future in futures:
            index, code, seconds, logfile, command = future.result()
            failed += code != 0
            print(f"job{index:02d} exit {code} {seconds:6.1f}s {logfile}  {command}", flush=True)
    print(f"{len(commands)} job(s), {failed} failed, {time.time() - start:.1f}s wall, "
          f"{min(args.jobs, len(commands))} at a time")
    return failed


if __name__ == "__main__":
    sys.exit(main())
