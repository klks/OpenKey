# SPDX-License-Identifier: GPL-3.0-or-later
"""Command line interface."""

from __future__ import annotations

import argparse
import logging
import sys

from . import __version__, speed
from .config import Config, load_config, load_device_db
from .devices import build_devices
from .emulator import Emulator, RunOptions, StopReason
from .framebuffer import FramebufferSet
from .logging_setup import add_file_logging, setup_logging
from .svd import parse_svd
from .system import build_system, finish_system
from .util import parse_int

log = logging.getLogger(__name__)


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="stm32emu",
        description="STM32F1/F4 emulator built on the Unicorn Engine",
    )
    parser.add_argument("--version", action="version", version=f"stm32emu {__version__}")
    sub = parser.add_subparsers(dest="command", required=True)

    run = sub.add_parser("run", help="run a firmware image")
    run.add_argument("config", help="board YAML file")
    run.add_argument(
        "-v", "--verbose", action="count", default=0,
        help="-v debug, -vv peripheral traces, -vvv register traces, -vvvv instructions",
    )
    run.add_argument("--color", choices=("auto", "always", "never"), default="auto")
    run.add_argument(
        "-n", "--max-instructions", type=parse_int, default=None,
        help="stop after this many instructions",
    )
    run.add_argument(
        "-s", "--stop-addr", type=parse_int, default=None,
        help="stop when PC reaches this address",
    )
    run.add_argument("-t", "--timeout", type=float, default=None, help="wall-clock limit, seconds")
    run.add_argument(
        "-b", "--busy-loop-stop", action="store_true",
        help="stop when the firmware spins in a tight loop",
    )
    run.add_argument(
        "--interrupt-period", type=parse_int, default=2000, metavar="N",
        help="instructions executed between interrupt checks "
             "(lower is more faithful, higher is faster; default 2000)",
    )
    run.add_argument(
        "--strict-memory", action="store_true",
        help="fault on unmapped access instead of mapping a zero page",
    )
    run.add_argument(
        "--follow-reset", action="store_true",
        help="carry out a firmware-requested reset (NVIC_SystemReset) and keep "
             "running from the reset vector, instead of stopping there",
    )
    run.add_argument(
        "--fault-handlers", action="store_true",
        help="deliver undefined instructions and (with --strict-memory) bus "
             "errors to the firmware's own UsageFault/BusFault/HardFault "
             "handlers, instead of stopping with a report",
    )
    run.add_argument("--dump-stack", type=int, default=0, metavar="N", help="dump N stack words at exit")
    run.add_argument("--gdb", type=int, default=None, metavar="PORT", help="start a GDB server")
    run.add_argument(
        "--gdb-no-wait", action="store_true",
        help="start running immediately instead of waiting for GDB to attach",
    )
    run.add_argument(
        "--window", action="store_true",
        help="show the board's live framebuffer windows (off by default)",
    )
    run.add_argument(
        "--no-window", action="store_true", help="disable framebuffer windows"
    )
    run.add_argument(
        "--png", action="store_true",
        help="write the board's framebuffer images when the run stops (off by default)",
    )
    run.add_argument(
        "--no-speedups", action="store_true",
        help="emulate every instruction the original way (same as STM32EMU_FAST=0)",
    )
    run.add_argument(
        "--no-skip-waits", action="store_true", help="execute wait loops instruction by instruction"
    )
    run.add_argument(
        "--speed-report", action="store_true",
        help="print which speed-ups are on and what is slowing the run",
    )
    run.add_argument(
        "--gui", action="store_true",
        help="open the interactive panel: display, GPIO, registers, disassembly, "
             "keypad, RF cards, and run/pause/step",
    )
    run.add_argument(
        "--gui-scale", type=int, default=1, metavar="N",
        help="shrink the display in the panel by N (for large panels)",
    )
    run.add_argument(
        "--pause", action="store_true", help="start the GUI halted at the reset vector"
    )
    run.add_argument(
        "--trap-bad-dispatch", action="store_true",
        help="fault at a branch into unmapped memory instead of mapping a zero "
             "page, and report the call site. Turns 'died 98M instructions "
             "later' into 'this call site'",
    )
    run.add_argument(
        "--watch", action="append", default=[], metavar="ADDR[:LEN]",
        help="report reads and writes of an address (repeatable), e.g. "
             "--watch 0x20000E4C:4",
    )
    run.add_argument(
        "--no-semihosting", action="store_true",
        help="halt on BKPT 0xAB instead of answering it. Only needed if the "
             "firmware uses that encoding as a real debugger trap",
    )
    run.add_argument(
        "--coverage", metavar="FILE",
        help="record executed basic blocks. A .drcov file imports into "
             "Lighthouse or Ghidra's Cartographer; any other extension writes "
             "one address per line. Installs a block hook, so expect a few MIPS",
    )
    run.add_argument(
        "--restore", metavar="FILE",
        help="start from a snapshot instead of the reset vector",
    )
    run.add_argument(
        "--snapshot", metavar="FILE",
        help="write a snapshot when the run stops, for --restore to pick up",
    )
    run.add_argument(
        "--mmio-profile", type=int, nargs="?", const=20, default=None, metavar="N",
        help="count MMIO accesses and print the N busiest registers at exit "
             "(default 20). The quick way to find firmware stuck polling a "
             "status bit no peripheral model ever sets",
    )
    run.add_argument(
        "--symbols", metavar="FILE",
        help="ELF or `nm` listing to name addresses with; overrides the board's "
             "cpu.symbols",
    )
    run.add_argument(
        "--log-dir", default="logs", metavar="DIR",
        help="write the run log and an exceptions-only log here, keyed by "
             "date-time-pid (default: logs)",
    )
    run.add_argument(
        "--log-file", action="store_true", help="write log files (off by default)"
    )
    run.add_argument(
        "--no-log-file", action="store_true", help="do not write log files"
    )

    info = sub.add_parser("info", help="describe a board config without running it")
    info.add_argument("config")
    info.add_argument("-v", "--verbose", action="count", default=0)
    info.add_argument("--color", choices=("auto", "always", "never"), default="auto")
    info.add_argument(
        "--peripherals", action="store_true", help="list every peripheral and its implementation"
    )

    devices = sub.add_parser("devices", help="list MCUs in the device database")
    devices.add_argument("--color", choices=("auto", "always", "never"), default="auto")

    return parser


def _prepare(config: Config, args) -> tuple[Emulator, FramebufferSet]:
    """Build the whole machine from a config. Shared by `run` and `info`."""
    svd_path = config.find_svd(config.cpu.svd or "")
    svd = parse_svd(svd_path)
    log.debug("using SVD %s (%d peripherals)", svd_path.name, len(svd.peripherals))

    framebuffers = FramebufferSet(config.framebuffers, config.base_dir)
    quiet = speed.enabled("quiet")
    for fb in framebuffers.by_name.values():
        if getattr(args, "no_window", False) or (quiet and not getattr(args, "window", False)):
            fb.config.window = False
        if quiet and not getattr(args, "png", False):
            fb.config.image = None

    system = build_system(config, svd)
    system.machine.devices = build_devices(config, framebuffers, system.machine.gpio)
    system.machine.framebuffers = framebuffers
    finish_system(system)

    options = RunOptions(
        max_instructions=getattr(args, "max_instructions", None),
        stop_addr=getattr(args, "stop_addr", None),
        timeout=getattr(args, "timeout", None),
        busy_loop_stop=getattr(args, "busy_loop_stop", False),
        interrupt_period=getattr(args, "interrupt_period", 0),
        trace_instructions=getattr(args, "verbose", 0) >= 4,
        auto_map=not getattr(args, "strict_memory", False),
        dump_stack=getattr(args, "dump_stack", 0),
        trap_bad_dispatch=getattr(args, "trap_bad_dispatch", False),
        watch=_parse_watches(getattr(args, "watch", [])),
        gdb_port=getattr(args, "gdb", None),
        gdb_wait=not getattr(args, "gdb_no_wait", False),
        coverage=getattr(args, "coverage", None),
        semihosting=not getattr(args, "no_semihosting", False),
        follow_reset=getattr(args, "follow_reset", False),
        fault_exceptions=getattr(args, "fault_handlers", False),
        skip_waits=not getattr(args, "no_skip_waits", False),
    )
    system.peripherals.trace_level = getattr(args, "verbose", 0)
    if getattr(args, "mmio_profile", None):
        system.peripherals.profiling = True

    emulator = Emulator(system, options)
    return emulator, framebuffers


def _parse_watches(specs) -> tuple:
    """``ADDR`` or ``ADDR:LEN`` into (start, length) pairs."""
    out = []
    for spec in specs:
        addr, _, length = str(spec).partition(":")
        try:
            out.append((parse_int(addr), parse_int(length) if length else 4))
        except ValueError:
            raise SystemExit(f"error: bad --watch {spec!r}; expected ADDR[:LEN]") from None
    return tuple(out)


def cmd_run(args) -> int:
    if args.no_speedups:
        speed.disable()
    formatter = setup_logging(args.verbose, args.color)
    if not args.no_log_file and (args.log_file or not speed.enabled("quiet")):
        try:
            log_path, exc_path = add_file_logging(args.log_dir, args.verbose)
            log.info("logging to %s", log_path)
            log.info("exceptions to %s", exc_path)
        except OSError as exc:
            log.warning("could not open log files in %s: %s", args.log_dir, exc)
    config = load_config(args.config)
    if getattr(args, "symbols", None):
        config.cpu.symbols = args.symbols
    emulator, framebuffers = _prepare(config, args)
    formatter.emulator = emulator
    formatter._pc_unavailable = False

    gui = None
    if args.gui:
        from .gui import attach_gui

        # The panel owns the display, so it must be built before the
        # framebuffers get a chance to open windows of their own.
        gui = attach_gui(emulator, framebuffers, max(1, args.gui_scale))
        gui.paused = args.pause

    framebuffers.open_windows()

    # Touch panels need polling so the pen-interrupt pin follows the mouse.
    from .devices.touchscreen import Touchscreen

    touchscreens = [d for d in emulator.machine.devices if isinstance(d, Touchscreen)]

    def pump_ui() -> None:
        framebuffers.pump_events(emulator.cycles)
        for ts in touchscreens:
            ts.poll(emulator.system)
        if framebuffers.quit_requested or (gui is not None and gui.quit_requested):
            emulator.request_stop(StopReason.INTERRUPTED)

    if framebuffers.windows or touchscreens or gui is not None:
        emulator.pump_callbacks.append(pump_ui)

    if args.gdb:
        from .gdbserver import GdbServer

        emulator.gdb = GdbServer(emulator, args.gdb)
        if not args.gdb_no_wait:
            emulator.gdb.wait_for_connection()

    emulator.install_hooks()
    emulator.reset()
    if args.speed_report:
        print(emulator.speed_report())

    if args.restore:
        # Reset first, then overwrite: peripherals start from a known state, so
        # anything the snapshot does not carry is at its power-on value rather
        # than at whatever the previous board left behind.
        from .snapshot import restore_snapshot

        restore_snapshot(emulator, args.restore)

    exit_code = 0
    try:
        if gui is not None and gui.paused:
            # Draw once and hold at the reset vector so the first thing the
            # user sees is the state before any instruction ran.
            gui.serve_while_halted()
        if emulator.gdb is not None and emulator.gdb.attached:
            # Hold at the reset vector until GDB says continue. Accepting the
            # connection is not the same as halting for it: `target remote`
            # assumes an all-stop target that is *stopped*, and everything
            # GDB does next -- read the registers, plant breakpoints -- takes
            # real time over a socket. Free-running through that meant a short
            # firmware could reach exit() before the handshake finished, and
            # the session died with "Remote communication error. Target
            # disconnected." on the very first command. Longer firmware
            # merely gave GDB a register dump of a moving target and set its
            # breakpoints too late.
            #
            # This is also the first moment it *can* halt usefully: the
            # connection is accepted before `reset()`, so anything served
            # earlier would describe a machine that has not started yet.
            killed = not emulator.gdb.serve_while_halted()
        else:
            killed = False

        stats = emulator.stats if killed else emulator.run()
        if killed:
            log.info("GDB ended the session before the first instruction")
        if stats.stop_reason == StopReason.ERROR:
            exit_code = 1
        elif stats.stop_reason == StopReason.SEMIHOSTING_EXIT:
            # Firmware called exit(). Its status is the interesting one --
            # this is how a self-testing image reports pass or fail to a
            # script -- so it becomes ours.
            exit_code = emulator.semihosting.exit_code or 0
    except KeyboardInterrupt:
        log.warning("interrupted")
        exit_code = 130
    except Exception:
        log.exception("emulation failed")
        exit_code = 1
    finally:
        if args.dump_stack:
            emulator.dump_stack(args.dump_stack)
        if args.snapshot:
            # Before devices.finish(), which flushes flash images to disk and
            # would otherwise make the snapshot disagree with them.
            from .snapshot import save_snapshot

            try:
                save_snapshot(emulator, args.snapshot)
            except Exception as exc:
                log.error("could not write snapshot %s: %s", args.snapshot, exc)
        if emulator.coverage is not None:
            try:
                emulator.coverage.save()
            except Exception as exc:
                log.error("could not write coverage %s: %s", args.coverage, exc)
        _flush_trace_devices(emulator)
        emulator.machine.devices.finish(emulator.system)
        if gui is not None:
            gui.close()
        framebuffers.finish()
        if emulator.gdb is not None:
            emulator.gdb.close()

    _print_summary(emulator, getattr(args, "mmio_profile", None))
    return exit_code


def _flush_trace_devices(emulator: Emulator) -> None:
    """Log the partial last line of every text channel.

    ITM and semihosting both log a line at a time, so a firmware that stops
    mid-sentence -- which is every firmware that stops at an instruction limit
    -- would otherwise lose its final, often most interesting, line.
    """
    from .peripherals.coredebug import Itm

    for p in emulator.machine.bus:
        if isinstance(p, Itm):
            p.flush()
    emulator.semihosting.flush()


def _print_summary(emulator: Emulator, mmio_profile: int | None = None) -> None:
    stats = emulator.stats
    bus = emulator.machine.bus
    log.info("--- summary ---")
    log.info(
        "%s instructions, %s basic blocks, %s exceptions taken",
        f"{stats.instructions:,}", f"{stats.blocks:,}", f"{stats.exceptions_taken:,}",
    )
    if stats.elapsed:
        log.info("%.2fs elapsed, %.2f million instructions/second", stats.elapsed, stats.rate / 1e6)

    if emulator.coverage is not None:
        for line in emulator.coverage.report():
            log.info("%s", line)

    if mmio_profile:
        for line in emulator.mmio_profile_report(mmio_profile):
            log.info("%s", line)

    from .peripherals.spi import Spi
    from .peripherals.usart import Usart

    for p in bus:
        if isinstance(p, Usart) and p.tx_count:
            log.info("%s transmitted %d bytes", p.name, p.tx_count)
        elif isinstance(p, Spi) and p.frames:
            log.info("%s clocked %d frames", p.name, p.frames)


def cmd_info(args) -> int:
    setup_logging(args.verbose, args.color)
    config = load_config(args.config)
    emulator, _ = _prepare(config, args)
    machine = emulator.machine

    print(f"config    : {args.config}")
    print(f"mcu       : {config.mcu or '(explicit)'}")
    print(f"core      : {config.cpu.core}  fpu={config.cpu.fpu}  family={config.family}")
    print(f"svd       : {config.cpu.svd}  ({machine.svd.name})")
    print(f"clock     : {machine.hclk / 1e6:.0f} MHz (nominal)")
    print(f"vectors   : 0x{config.vector_table:08x}")
    print(f"idcode    : 0x{machine.idcode:08x}")
    print()
    print("memory map:")
    for r in config.regions:
        load = f"  <- {r.load}" if r.load else ""
        print(
            f"  {r.name:<8} 0x{r.start:08x}..0x{r.start + r.size:08x} "
            f"{r.size // 1024:>6} KiB  {r.permissions}{load}"
        )

    if machine.devices.all:
        print()
        print("external devices:")
        for d in machine.devices:
            print(f"  {d.peripheral:<12} {d.name}  ({type(d).__name__})")

    if config.framebuffers:
        print()
        print("framebuffers:")
        for fb in config.framebuffers:
            outputs = []
            if fb.window:
                outputs.append("window")
            if fb.image:
                outputs.append(fb.image)
            print(f"  {fb.name:<12} {fb.width}x{fb.height} {fb.mode}  {', '.join(outputs) or '-'}")

    from .peripherals.base import GenericPeripheral

    modelled = [p for p in machine.bus if not isinstance(p, GenericPeripheral)]
    print()
    print(f"peripherals: {len(list(machine.bus))} total, {len(modelled)} with behaviour")
    if args.peripherals:
        for p in machine.bus:
            kind = type(p).__name__
            marker = " " if isinstance(p, GenericPeripheral) else "*"
            print(f"  {marker} {p.name:<12} 0x{p.base:08x}+0x{p.size:<6x} {kind}")
        print("  (* = behavioural model, blank = register storage only)")
    return 0


def cmd_devices(args) -> int:
    db = load_device_db()
    rows = []
    for name, entry in sorted(db["devices"].items()):
        merged = dict(db["defaults"][entry["family"]])
        merged.update(entry)
        rows.append(
            (
                name,
                merged["family"].upper(),
                merged["core"],
                f"{parse_int(merged['flash']) // 1024}K",
                f"{parse_int(merged['ram']) // 1024}K",
                f"{parse_int(merged.get('ccm') or 0) // 1024}K" if merged.get("ccm") else "-",
                merged["svd"],
            )
        )
    headers = ("part", "family", "core", "flash", "ram", "ccm", "svd")
    widths = [max(len(str(r[i])) for r in [headers] + rows) for i in range(len(headers))]
    print("  ".join(h.ljust(w) for h, w in zip(headers, widths)))
    print("  ".join("-" * w for w in widths))
    for row in rows:
        print("  ".join(str(c).ljust(w) for c, w in zip(row, widths)))
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        if args.command == "run":
            return cmd_run(args)
        if args.command == "info":
            return cmd_info(args)
        if args.command == "devices":
            return cmd_devices(args)
    except FileNotFoundError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2
    except (KeyError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2
    parser.error("unknown command")
    return 2


if __name__ == "__main__":
    sys.exit(main())
