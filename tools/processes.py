"""Starts other programs without ever opening a console window.

Windows gives a console program its parent's console, or a window of its own when the parent has none: the launcher
runs on pythonw, which has none. Everything the launcher may start goes through this file."""
from __future__ import annotations

import os
import subprocess

HIDDEN = getattr(subprocess, "CREATE_NO_WINDOW", 0)


def _flags() -> int:
    """Hidden when this program has no console; else its children share it, for their output and Ctrl+C."""
    if os.name != "nt":
        return 0
    import ctypes
    return 0 if ctypes.windll.kernel32.GetConsoleCP() else HIDDEN


def run(command, **options) -> subprocess.CompletedProcess:
    """subprocess.run."""
    return subprocess.run(command, creationflags=_flags(), **options)


def start(command, *, apart: bool = False, **options) -> subprocess.Popen:
    """subprocess.Popen; `apart`: closing this program, or its terminal, does not stop the other one."""
    return subprocess.Popen(command, creationflags=HIDDEN if apart else _flags(), start_new_session=apart and os.name != "nt", **options)
