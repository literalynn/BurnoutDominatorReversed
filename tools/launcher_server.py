"""What the launcher serves on this machine: its page, its commands and its events, to those who hold its token."""
from __future__ import annotations

import base64
import hashlib
from http.server import BaseHTTPRequestHandler
import json
from pathlib import Path
import secrets
import time

from launcher_updates import PORTABLE, ROOT

TOOLS = Path(__file__).parent


def _image(name: str) -> str:
    return base64.b64encode((TOOLS / name).read_bytes()).decode("ascii")


PAGE = (TOOLS / "launcher.html").read_text(encoding="utf-8").replace("__ICON__", _image("launcher.png")).replace(
    "__WINDOW_ICON__", _image("launcher_icon.png"))
# Changes with anything the page is made of: an open page loads itself again when it sees another one.
BUILD = hashlib.sha256((PAGE + "".join(file.read_text(encoding="utf-8") for file in (
    TOOLS / "launcher_settings.json", *sorted(TOOLS.glob("launcher*.py"))))).encode("utf-8")).hexdigest()[:12]


def handler(app: Launcher, port: int):
    hosts = {f"127.0.0.1:{port}", f"localhost:{port}"}

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *arguments) -> None:  # pythonw has no stderr
            pass

        def handle(self) -> None:
            try:
                super().handle()
            except ConnectionError:
                pass  # the page closed: nothing to report in the terminal

        def allowed(self, token: str) -> bool:
            # Only this machine's launcher page: the address must be ours (a web page elsewhere
            # cannot name it through another host), and the token is only in the page we served.
            return self.headers.get("Host") in hosts and secrets.compare_digest(token or "", app.token)

        def send(self, status: int, body: bytes, content: str) -> None:
            self.send_response(status)
            self.send_header("Content-Type", content)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self) -> None:
            path, _, query = self.path.partition("?")
            token = dict(pair.partition("=")[::2] for pair in query.split("&")).get("t", "")
            if path == "/ping":
                self.send(200, json.dumps({"app": "bdr-launcher", "root": str(PORTABLE or ROOT)}).encode(), "application/json")
            elif not self.allowed(token):
                self.send(403, b"Open the launcher from its file.", "text/plain")
            elif path == "/":
                self.send(200, PAGE.replace("__TOKEN__", app.token).encode("utf-8"), "text/html; charset=utf-8")
            elif path == "/events":
                self.events()
            else:
                self.send(404, b"Not found.", "text/plain")

        def do_POST(self) -> None:
            if not self.allowed(self.headers.get("X-BDR-Token", "")):
                self.send(403, b"Forbidden.", "text/plain")
                return
            try:
                body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", "0") or 0)) or b"{}")
            except ValueError:
                body = {}
            answer = app.command(self.path.removeprefix("/api/"), body if isinstance(body, dict) else {})
            self.send(200, json.dumps(answer).encode("utf-8"), "application/json")

        def events(self) -> None:
            """Server-sent events: console lines as they come, and a word when the state changed."""
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            line, revision = app.first, -1
            with app.changed:
                app.clients += 1
            try:
                while True:
                    with app.changed:
                        if line >= app.first + len(app.lines) and revision == app.revision:
                            app.changed.wait(2)
                        line = max(line, app.first)
                        fresh = app.lines[line - app.first:]
                        line += len(fresh)
                        state, revision = revision != app.revision, app.revision
                    message = {"lines": fresh, "state": state} if fresh or state else None
                    # A comment line keeps the connection checked: writing to a closed page fails.
                    self.wfile.write((f"data: {json.dumps(message)}\n\n" if message else ": waiting\n\n").encode("utf-8"))
                    self.wfile.flush()
            except OSError:
                pass
            finally:
                with app.changed:
                    app.clients -= 1
                    app.client_seen = time.monotonic()

    return Handler
