"""What the launcher asks of the desktop: file dialogs, a browser window for its page, a folder's window."""
from __future__ import annotations

import ctypes
import os
from pathlib import Path
import shutil
import sys
import webbrowser

from launcher_settings import translate
import processes


def _windows_dialog(folder: bool, title: str, kinds: tuple[str, str]) -> str:
    """The PowerShell script of a file dialog, which prints the choice; `kinds` names the ISOs and all files."""
    # The dialog belongs to the launcher's window, where the click just came from: without an owner it
    # opens behind that window. Another program's window in front is left alone.
    user32, front = ctypes.windll.user32, ctypes.create_unicode_buffer(64)
    owner = user32.GetForegroundWindow()
    user32.GetWindowTextW(owner, front, 64)
    owner = owner if front.value.startswith("Burnout Dominator Reversed") else 0
    title, isos, files = (text.replace("'", "''") for text in (title, *kinds))  # inside PowerShell's '...'
    if folder:
        kind, setup, picked = "FolderBrowserDialog", f"$dialog.Description = '{title}'", "SelectedPath"
    else:
        kind, setup, picked = "OpenFileDialog", f"$dialog.Title = '{title}'; $dialog.Filter = '{isos} (*.iso)|*.iso|{files}|*.*'", "FileName"
    return ("Add-Type -AssemblyName System.Windows.Forms; $owner = New-Object System.Windows.Forms.NativeWindow;"
            f"$owner.AssignHandle([IntPtr]{owner});"
            f"$dialog = New-Object System.Windows.Forms.{kind}; {setup};"
            # ReleaseHandle: else .NET posts WM_CLOSE to the borrowed window as PowerShell ends (issue 10)
            "$answer = $dialog.ShowDialog($owner); $owner.ReleaseHandle();"
            f"if ($answer -eq 'OK') {{ [Console]::OutputEncoding = [Text.Encoding]::UTF8; $dialog.{picked} }}")


def choose(folder: bool, words: dict[str, str]) -> str:
    """A native dialog for the ISO, or for a folder of saves, its titles in `words`' language; "" when cancelled or
    when the system has none we know."""
    title = translate("The folder that holds your saves" if folder else "Burnout Dominator ISO", words)
    if os.name == "nt":
        kinds = translate("ISO image", words), translate("All files", words)
        command = ["powershell", "-NoProfile", "-Command", _windows_dialog(folder, title, kinds)]
    elif sys.platform == "darwin":
        prompt = title.replace("\\", "\\\\").replace('"', '\\"')
        command = ["osascript", "-e", f'POSIX path of (choose {"folder" if folder else "file"} with prompt "{prompt}")']
    elif shutil.which("zenity"):
        command = ["zenity", "--file-selection", f"--title={title}", "--directory" if folder else "--file-filter=*.iso"]
    elif shutil.which("kdialog"):
        command = ["kdialog", "--title", title,
                   *(["--getexistingdirectory", str(Path.home())] if folder else ["--getopenfilename", str(Path.home()), "*.iso"])]
    else:
        return ""
    return processes.run(command, capture_output=True, encoding="utf-8", errors="replace").stdout.strip()


def _edge() -> str | None:
    folders = (os.environ.get(name) for name in ("ProgramFiles(x86)", "ProgramFiles", "LocalAppData"))
    programs = (Path(folder, "Microsoft", "Edge", "Application", "msedge.exe") for folder in folders if folder)
    return next((str(program) for program in programs if program.is_file()), None)


def open_page(url: str) -> None:
    """The launcher's page: an app window without browser controls where Edge offers one, else a browser tab."""
    if os.name == "nt" and (edge := _edge()):
        processes.start([edge, f"--app={url}", "--window-size=1280,720"])  # the page sets this size itself the first time
    else:
        webbrowser.open(url)


def open_folder(folder: Path) -> None:
    folder.mkdir(parents=True, exist_ok=True)
    if os.name == "nt":
        os.startfile(folder)
    else:
        processes.start(["open" if sys.platform == "darwin" else "xdg-open", str(folder)])


def show_error(text: str) -> None:
    """The launcher cannot start: said in a message box, since it has no window yet and pythonw no terminal."""
    if os.name == "nt":
        ctypes.windll.user32.MessageBoxW(None, text, "Burnout Dominator Reversed", 0x10)
    if sys.stderr:
        print(text, file=sys.stderr)
