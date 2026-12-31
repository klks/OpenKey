# SPDX-License-Identifier: GPL-3.0-or-later
r"""Importing pygame when the virtualenv lives on a network share.

Depending on how the interpreter was launched -- a console-script shim, `uv
run`, pytest, cmd.exe versus PowerShell -- Windows may resolve parts of the
installation through the extended-length path form, so pygame ends up at
``\\?\UNC\host\share\...`` rather than ``\\host\share\...`` or a mapped drive
letter. The DLL loader refuses that form: loading pygame's bundled SDL2.dll
from it fails with ``[WinError 87] The parameter is incorrect``, and the import
dies with

    ImportError: DLL load failed while importing base

even though the identical import succeeds from another launcher. The forms can
even be mixed within one process, so there is nothing reliable to test up
front.

So :func:`load_pygame` simply tries the import, and only if that fails loads
the bundled DLLs through their ordinary path first -- which puts them in the
process under their own names and satisfies the extension module on a second
attempt. On a normal installation this module does nothing at all.
"""

from __future__ import annotations

import importlib.util
import os
import sys
from pathlib import Path

#: Handles are kept forever: releasing them would unload the libraries.
_preloaded: list = []
_attempted = False


def strip_extended_prefix(path: str) -> str:
    r"""``\\?\UNC\host\share\x`` -> ``\\host\share\x``; ``\\?\C:\x`` -> ``C:\x``."""
    for prefix, replacement in (("\\\\?\\UNC\\", "\\\\"), ("\\\\?\\", "")):
        if path.startswith(prefix):
            return replacement + path[len(prefix) :]
    return path


def package_dir(package: str) -> str | None:
    """Locate an installed package without importing it, in ordinary path form."""
    try:
        spec = importlib.util.find_spec(package)
    except (ImportError, ValueError):
        spec = None
    if spec is not None and spec.origin:
        return strip_extended_prefix(str(Path(spec.origin).parent))
    # Fall back to the conventional layout if the finder could not help.
    guess = strip_extended_prefix(
        str(Path(sys.prefix) / "Lib" / "site-packages" / package)
    )
    return guess if os.path.isdir(guess) else None


def preload_dlls(package: str = "pygame") -> int:
    """Load a package's bundled DLLs by their ordinary path.

    Returns how many were loaded. Safe to call more than once, and a no-op off
    Windows.
    """
    global _attempted
    if os.name != "nt" or _attempted:
        return len(_preloaded)
    _attempted = True

    directory = package_dir(package)
    if not directory or not os.path.isdir(directory):
        return 0

    import ctypes

    pending = sorted(f for f in os.listdir(directory) if f.lower().endswith(".dll"))
    # Several of them depend on each other, so keep retrying until it settles.
    for _ in range(4):
        remaining = []
        for name in pending:
            try:
                _preloaded.append(ctypes.WinDLL(os.path.join(directory, name)))
            except OSError:
                remaining.append(name)
        if not remaining:
            break
        pending = remaining
    return len(_preloaded)


def load_pygame():
    """Import and return pygame, repairing the DLL search if the first try fails."""
    try:
        import pygame

        return pygame
    except ImportError:
        if not preload_dlls("pygame"):
            raise
    import pygame  # noqa: E402  -- retried with the DLLs already resident

    return pygame
