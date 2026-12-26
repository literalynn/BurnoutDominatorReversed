"""Burnout Dominator Reversed: opens the launcher, without a console window. Double-click it (Windows)."""
from pathlib import Path
import runpy

runpy.run_path(str(Path(__file__).resolve().with_name("tools") / "launcher.py"), run_name="__main__")
