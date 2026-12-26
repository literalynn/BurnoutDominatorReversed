"""Where the project is, and the portable installation around it. Imported before install.py and project.py, which read
the environment set here."""
from __future__ import annotations

import os
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
# A portable installation: one folder holds the launcher's file, this project (source/), the work directory, the saves
# and the settings, so that the folder can be moved. BurnoutDominator.exe/.py sets it.
PORTABLE = Path(os.environ["BDR_PORTABLE"]).resolve() if os.environ.get("BDR_PORTABLE") else None

if PORTABLE:
    os.environ["BDR_WORK_DIR"] = str(PORTABLE / "work")
    os.environ["BDR_SETTINGS"] = str(PORTABLE / "settings.ini")
    if (PORTABLE / "git" / "cmd").is_dir():  # the Git the Windows file brought, for the build's dependencies
        os.environ["PATH"] = str(PORTABLE / "git" / "cmd") + os.pathsep + os.environ.get("PATH", "")
