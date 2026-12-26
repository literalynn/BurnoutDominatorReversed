#!/usr/bin/env python3
"""The launcher: the ISO, the installation, save profiles, the game with its console, the settings and updates.

Usage: BurnoutDominator.exe (portable installation), Launcher.pyw (a Git copy on Windows), or  python3 tools/launcher.py
Python's standard library only: a portable installation runs it with the embeddable Python.

It answers the commands of the launcher's window (tools/launcher/) and serves the same thing as a local page
(launcher.html), shown in an app window or a browser where the window cannot be had. This file starts it: one launcher
per folder, which ends with its window or hands over to a newer one after an update.
  launcher_app.py       what it knows and does          launcher_desktop.py   dialogs, browser windows, folders
  launcher_server.py    the page and its requests       launcher_window.py    the window's build, for a Git copy
  launcher_settings.py  settings.ini, the languages     launcher_updates.py   the changelog, GitHub
"""
from __future__ import annotations

import argparse
import contextlib
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import sys
import tempfile
import threading
import time
import urllib.request

sys.path.insert(0, str(Path(__file__).resolve().parent))  # the embeddable Python does not add it
from launcher_paths import PORTABLE, ROOT  # noqa: E402
from launcher_app import Launcher, install_status, work_dir  # noqa: E402
import launcher_desktop as desktop  # noqa: E402
import launcher_mods  # noqa: E402
from launcher_server import handler  # noqa: E402
import launcher_updates as updates  # noqa: E402
import launcher_window  # noqa: E402
import install  # noqa: E402
import processes  # noqa: E402

PORTS = range(47800, 47810)  # a fixed first choice: the app window remembers its size per address


def session_file() -> Path:
    """Where a running launcher of this folder says how to reach it."""
    name = hashlib.sha256(str(PORTABLE or ROOT).encode("utf-8")).hexdigest()[:16]
    return Path(tempfile.gettempdir()) / f"bdr-launcher-{name}.json"


def running_instance() -> str | None:
    """The page address of a launcher already running for this folder."""
    try:
        session = json.loads(session_file().read_text(encoding="utf-8"))
        with urllib.request.urlopen(f"http://127.0.0.1:{session['port']}/ping", timeout=2) as response:
            if json.loads(response.read()).get("root") == str(PORTABLE or ROOT):
                return f"http://127.0.0.1:{session['port']}/?t={session['token']}"
    except (OSError, ValueError, KeyError):
        pass
    return None


def parse_arguments(arguments: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="The launcher of Burnout Dominator Reversed.")
    parser.add_argument("--no-window", action="store_true", help="only serve the page, until this program is stopped")
    parser.add_argument("--port", type=int, help=f"the page's port (default: the first free one from {PORTS[0]})")
    parser.add_argument("--token", help="what the page's address must hold; the launcher's window chooses it")
    # The launcher's window names its own file: it finds this launcher there when it opens again while the game runs.
    parser.add_argument("--session", type=Path, default=session_file(), help="the file that says how to reach this launcher")
    parser.add_argument("--install", action="store_true", help="start the installation at once, as after an update")
    # Not parse_args: the program that starts this file may be older or newer than it.
    return parser.parse_known_args(arguments)[0]


def listen(port: int | None, patient: bool) -> ThreadingHTTPServer | None:
    """A server on `port`, or on the first free one; `patient`: a launcher being replaced may still hold it."""
    for candidate in [port] if port is not None else [*PORTS, 0]:
        for _ in range(20 if patient else 1):
            try:
                return ThreadingHTTPServer(("127.0.0.1", candidate), BaseHTTPRequestHandler)
            except OSError:
                time.sleep(0.25)
    return None


def serve(arguments: argparse.Namespace) -> int:
    own_page = not arguments.no_window and not arguments.token  # with a token, the launcher's window started this
    if own_page:
        if existing := running_instance():
            desktop.open_page(existing)
            return 0
        if launcher_window.show(work_dir()):
            return 0
    app = Launcher(arguments.token)
    server = listen(arguments.port, patient=bool(arguments.token))
    if not server:
        return 1
    port = server.server_address[1]
    server.RequestHandlerClass = handler(app, port)
    server.daemon_threads = True
    arguments.session.write_text(json.dumps({"port": port, "token": app.token}), encoding="utf-8")
    threading.Thread(target=server.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{port}/?t={app.token}"
    print(url, flush=True)
    if own_page:
        desktop.open_page(url)
    threading.Thread(target=app.check_updates, daemon=True).start()
    if updates.launcher_exe() and not os.environ.get("BDR_LAUNCHER_EXE") and updates.installed_version():
        threading.Thread(target=app.replace_old_exe, daemon=True).start()
    if arguments.install and install_status(app.work)["ISO found"]:
        app.install()
    elif not app.finish_update():
        threading.Thread(target=app.build_window, daemon=True).start()
    started, listed = time.monotonic(), None
    while True:
        time.sleep(0.5)
        with contextlib.suppress(OSError):  # the player puts mods in the folder and deletes some; one may go while it is read
            if app.clients and listed != (listed := launcher_mods.mods()):
                app.touch()
        if app.restart is not None and not app.job:
            # The project changed under us: a new launcher takes over the same address and token,
            # so the open page just carries on (it reloads itself when it sees the new build).
            server.shutdown()
            server.server_close()
            processes.start([sys.executable, str(Path(__file__).resolve()), "--port", str(port), "--token", app.token,
                             "--session", str(arguments.session), *app.restart], cwd=ROOT)
            return 0
        idle = time.monotonic() - max(app.client_seen, started)
        seen = app.client_seen > started or app.clients
        if not arguments.no_window and not app.clients and not app.job and idle > (4 if seen else 90):
            arguments.session.unlink(missing_ok=True)
            return 0  # the window was closed


def main() -> int:
    try:
        return serve(parse_arguments(sys.argv[1:]))
    except install.SetupError as error:  # a work directory the installer refuses, an unreadable project file
        desktop.show_error(str(error))
        return 2  # BurnoutDominator.exe: already reported


if __name__ == "__main__":
    raise SystemExit(main())
