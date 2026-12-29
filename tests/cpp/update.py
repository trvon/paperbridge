"""The update command and its notice, with a fake npm and a copy where npm would put it."""

import json
import os
import pty
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

BINARY = Path(sys.argv.pop(1)).resolve()


class Update(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.home = Path(temp.name).resolve()
        folder = self.home / "lib/node_modules/@trevonistrevon/paperbridge-test"
        folder.mkdir(parents=True)
        self.binary = folder / BINARY.name
        self.binary.write_bytes(BINARY.read_bytes())
        if sys.platform != "win32":
            self.binary.chmod(0o755)
        self.answer, self.asked = {"version": "99.1.0"}, []
        test = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def do_GET(self):
                test.asked.append((self.path, dict(self.headers)))
                body = json.dumps(test.answer).encode()
                self.send_response(200)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

        server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.env = {
            "HOME": str(self.home),
            "PATH": f"{self.home}/bin:/usr/bin:/bin",
            "PAPERBRIDGE_PROVIDER_FIXTURE_PORT": str(server.server_port),
            "PAPERBRIDGE_ALLOW_ZOTERO": "0",
        }

    def npm(self, status=0):
        if sys.platform == "win32":
            return  # It is never started there.
        (self.home / "bin").mkdir(exist_ok=True)
        program = self.home / "bin/npm"
        program.write_text(
            f'#!/bin/sh\necho "npm says hello"\necho "$@" >> "$HOME/npm"\nexit {status}\n'
        )
        program.chmod(0o755)

    def update(self, code=0, binary=None, **env):
        result = subprocess.run(
            [binary or self.binary, "update", "--json"],
            check=False,
            capture_output=True,
            text=True,
            env=self.env | env,
            timeout=30,
        )
        self.assertEqual(result.returncode, code, result.stderr)
        return json.loads(
            result.stderr[result.stderr.index("{") :] if code else result.stdout
        )

    def test_newer(self):
        self.npm()
        done = self.update()
        if sys.platform == "win32":  # It cannot replace a program that runs.
            self.assertEqual(done["run"], "npm install -g paperbridge@latest")
            return self.assertEqual(done["status"], "ready")
        self.assertEqual((done["status"], done["latest"]), ("updated", "99.1.0"))
        self.assertEqual(
            (self.home / "npm").read_text(), "install -g paperbridge@latest\n"
        )
        self.assertEqual([path for path, _ in self.asked], ["/npm/paperbridge/latest"])
        self.npm(status=3)
        self.assertEqual(self.update(code=1)["error"], "update_failed")

    def test_never_goes_back(self):
        self.npm()
        for version in ("2.5.0", "0.1.0", "2.5.0-0"):
            self.answer = {"version": version}
            self.assertEqual(self.update()["status"], "current", version)
        for bad in (
            {},
            [],
            {"version": 3},
            {"version": "3"},
            {"version": "9.9.9\x1b[2J"},
        ):
            self.answer = bad
            self.assertEqual(self.update(code=1)["error"], "invalid_response")
        self.assertFalse((self.home / "npm").exists())

    def test_only_a_copy_from_npm(self):
        self.npm()
        self.assertEqual(self.update(code=1, binary=BINARY)["error"], "not_from_npm")
        disabled = self.update(code=1, PAPERBRIDGE_ALLOW_PROVIDERS="0")
        self.assertEqual(disabled["error"], "provider_disabled")
        self.assertEqual(self.asked, [])
        self.assertFalse((self.home / "npm").exists())

    def search(self, *more, binary=None, terminal=True, **env):
        """What a search says on stderr."""
        ours, theirs = pty.openpty()
        try:
            subprocess.run(
                [
                    binary or self.binary,
                    "papers",
                    "search",
                    "x",
                    "--cache",
                    "only",
                    *more,
                ],
                check=True,
                stdout=subprocess.DEVNULL,
                stderr=theirs if terminal else subprocess.DEVNULL,
                env=self.env | env,
                timeout=30,
            )
            os.write(theirs, b"\x00.")
            said = b""  # A terminal may give it in parts.
            while not said.endswith(b"\x00."):
                said += os.read(ours, 10000)
            return said.decode()[:-2]
        finally:
            os.close(ours)
            os.close(theirs)

    def test_notice(self):
        said = "Paperbridge 99.1.0 is available. Run paperbridge update.\r\n"
        self.assertEqual(self.search("--json"), "")
        self.assertEqual(self.search(terminal=False), "")
        self.assertEqual(self.search(binary=BINARY), "")
        self.assertEqual(self.search(PAPERBRIDGE_UPDATE_CHECK_ENABLED="false"), "")
        self.assertEqual(self.search(PAPERBRIDGE_ALLOW_PROVIDERS="0"), "")
        self.assertEqual(self.asked, [])
        file = self.home / ".local/share/paperbridge/update-check.json"
        file.unlink()
        self.assertEqual(self.search(), said)
        self.assertEqual(self.search(), said)
        self.assertEqual(len(self.asked), 1)
        for text in ("junk", "[]", '{"checked_at": 5, "latest": "1.0.0"}'):
            file.write_text(text)
            self.assertEqual(self.search(), said)
        self.assertEqual(len(self.asked), 4)
        self.answer = {"version": "2.5.0"}
        old = {"checked_at": int(time.time()) - 90000, "latest": "99.1.0"}
        file.write_text(json.dumps(old))
        self.assertEqual(self.search(), "")


if __name__ == "__main__":
    unittest.main()
