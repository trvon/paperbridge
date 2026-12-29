"""The browser commands, with a stand-in and, if PAPERBRIDGE_TEST_CHROME is set, real Chrome."""

import importlib
import json
import os
import secrets
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.request
from contextlib import suppress
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/dev"))
fixture = importlib.import_module("browser_fixture")
BINARY = ROOT / "target/cpp-debug/paperbridge-cpp"
if __name__ == "__main__" and len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    BINARY = Path(sys.argv.pop(1)).resolve()
SECRET = secrets.token_hex(12)


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


class Case(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(temp.cleanup)
        self.home = Path(temp.name).resolve()
        self.env = {
            "HOME": str(self.home),
            "PATH": "/usr/bin:/bin",
            "TMPDIR": str(self.home),
            "PAPERBRIDGE_ALLOW_BROWSER": "1",
            "PAPERBRIDGE_API_KEY": SECRET,
        }
        self.profile = self.home / ".local/share/paperbridge/chrome-profile"
        self.url = f"http://127.0.0.1:{free_port()}"

    def gateway(self, host):
        self.env |= {
            "PAPERBRIDGE_INSTITUTION_ACCESS_MODE": "prefer",
            "PAPERBRIDGE_INSTITUTION_GATEWAY_URL": f"https://{host}/login?url=",
        }

    def run_command(self, *args, code=0):
        # Captured output also shows that a started browser does not hold it open.
        result = subprocess.run(
            [BINARY, "browser", *args, "--cdp-url", self.url, "--json"],
            env=self.env,
            capture_output=True,
            text=True,
            timeout=60,
            check=False,
        )
        self.assertNotIn(SECRET, result.stdout + result.stderr)
        self.assertEqual(result.returncode, code, result.stdout + result.stderr)
        return json.loads(result.stdout or result.stderr)

    def script(self, text):
        path = self.home / "chrome"
        path.write_text("#!/bin/sh\n" + text)
        path.chmod(0o755)
        return str(path)


class StandIn(Case):
    def lock(self, pid):
        if os.name == "nt":
            self.skipTest("SingletonLock symlinks are POSIX-only")
        self.profile.mkdir(parents=True, exist_ok=True)
        lock = self.profile / "SingletonLock"
        lock.unlink(missing_ok=True)
        lock.symlink_to(f"some-host-{pid}")
        return lock

    def chrome(self):
        manager = fixture.fake_chrome(fixture.Web())
        chrome = manager.__enter__()
        self.addCleanup(manager.__exit__, None, None, None)
        self.url = chrome.url
        return chrome

    def test_off_by_default(self):
        chrome = self.chrome()
        del self.env["PAPERBRIDGE_ALLOW_BROWSER"]
        for command in ("start", "status", "stop"):
            refused = self.run_command(command, code=1)
            self.assertEqual(refused["error"], "browser_disabled")
            self.assertNotIn("set allow", json.dumps(refused["try"]))
        self.assertEqual(chrome.commands, [])
        self.assertFalse(self.profile.exists())

    def test_nothing_runs(self):
        self.assertEqual(self.run_command("stop")["status"], "not_running")
        status = self.run_command("status")
        self.assertEqual(status["status"], "not_running")
        self.assertEqual(status["profile"], str(self.profile))
        self.assertFalse(status["profile_exists"])
        self.assertIn("browser start", status["next"])
        self.lock(os.getpid())
        self.assertEqual(
            self.run_command("start", code=1)["error"], "browser_profile_in_use"
        )
        self.run_command("stop", code=1)

    def test_only_its_own_browser_is_closed(self):
        chrome = self.chrome()
        for pid in (None, os.getppid(), 2**22 + 5):
            if pid:
                self.lock(pid)
            self.assertEqual(
                self.run_command("stop", code=1)["error"], "browser_not_ours"
            )
            self.assertFalse(self.run_command("status")["own_profile"])
            self.assertFalse(self.run_command("start")["own_profile"])
        lock = self.lock(os.getpid())
        self.assertEqual(self.run_command("stop", "--dry-run")["status"], "would_stop")
        self.assertNotIn("Browser.close", chrome.commands)
        chrome.closing = lock.unlink
        self.assertEqual(self.run_command("stop")["status"], "stopped")
        chrome.process = {"type": "browser", "id": 0}
        self.run_command("stop", code=1)

    def test_a_browser_that_stays_is_reported(self):
        self.chrome()
        self.lock(os.getpid())
        self.assertEqual(self.run_command("stop", code=1)["status"], "not_stopped")

    def test_cookies_are_only_counted(self):
        chrome = self.chrome()
        self.lock(os.getpid())
        chrome.cookies = [
            {"name": SECRET, "value": SECRET, "domain": domain} | rest
            for domain, rest in (
                ("proxy.example.edu", {"session": True, "expires": -1}),
                (".example.edu", {"session": False, "expires": 1900000000.5}),
                (".proxy.example.edu", {"session": False, "expires": 1800000000}),
                ("example.edu", {"session": True}),
                ("a.proxy.example.edu", {"session": True}),
                (".ple.edu", {"session": True}),
                (".other.org", {"session": True}),
            )
        ]
        self.assertNotIn("gateway", self.run_command("status"))
        self.assertNotIn("Storage.getCookies", chrome.commands)
        self.gateway("proxy.example.edu")
        self.assertEqual(
            self.run_command("status")["gateway"],
            {
                "host": "proxy.example.edu",
                "cookies": 3,
                "session_cookies": 1,
                "earliest_expiry": "2027-01-15T08:00:00Z",
                "latest_expiry": "2030-03-17T17:46:40Z",
            },
        )
        chrome.cookies = []
        self.assertIn("Sign in", self.run_command("status")["next"])

    def test_refused_before_anything_starts(self):
        mark = self.home / "started"
        chrome = self.script(f"touch '{mark}'\n")
        for url in ("http://10.0.0.1:9222", "http://example.org", "ws://127.0.0.1:1/x"):
            self.url = url
            refused = self.run_command("start", "--chrome", chrome, code=1)
            self.assertEqual(refused["error"], "invalid_input")
        self.url = f"http://127.0.0.1:{free_port()}"
        for own in ("Library/Application Support/Google/Chrome", ".config/chromium"):
            for path in (self.home / own, self.home / own / "Default"):
                self.run_command(
                    "start", "--chrome", chrome, "--profile-dir", str(path), code=1
                )
        self.assertFalse(mark.exists())

    @unittest.skipUnless(sys.platform == "darwin", "macOS has an older location")
    def test_an_older_profile_is_used(self):
        old = self.home / "Library/Application Support/paperbridge/chrome-profile"
        old.mkdir(parents=True)
        self.assertEqual(self.run_command("status")["profile"], str(old))
        self.profile.mkdir(parents=True)
        self.assertEqual(self.run_command("status")["profile"], str(self.profile))

    def test_what_is_started(self):
        chrome = self.script('printf "%s\\n" "$@" > "$HOME/args"; env > "$HOME/env"\n')
        refused = self.run_command("start", "--chrome", chrome, "--headless", code=1)
        self.assertEqual(refused["error"], "browser_unavailable")
        words = (self.home / "args").read_text().splitlines()
        self.assertIn(f"--user-data-dir={self.profile}", words)
        self.assertIn("--remote-debugging-port=" + self.url.rsplit(":", 1)[1], words)
        self.assertIn("--headless=new", words)
        self.assertNotIn("PAPERBRIDGE", (self.home / "env").read_text())
        if os.name == "posix":
            self.assertEqual(self.profile.stat().st_mode & 0o777, 0o700)
        mine = self.home / "mine"
        mine.mkdir(mode=0o755)
        self.run_command(
            "start", "--chrome", chrome, "--profile-dir", str(mine), code=1
        )
        if os.name == "posix":
            self.assertEqual(mine.stat().st_mode & 0o777, 0o755)
        missing = self.run_command("start", "--chrome", "/nonexistent", code=1)
        self.assertEqual(missing["error"], "browser_not_found")


class Site(ThreadingHTTPServer):
    """Sets a session cookie on /set, and records the cookies that come back."""

    def __init__(self):
        self.seen = {}
        site = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def do_GET(self):
                site.seen[self.path] = self.headers.get("Cookie")
                self.send_response(200)
                if self.path == "/set":
                    self.send_header("Set-Cookie", f"proxy={SECRET}; Path=/")
                self.send_header("Content-Length", "0")
                self.end_headers()

        super().__init__(("127.0.0.1", 0), Handler)
        threading.Thread(target=self.serve_forever, daemon=True).start()


@unittest.skipUnless(fixture.test_browser(), "PAPERBRIDGE_TEST_CHROME is not set")
class RealChrome(Case):
    def setUp(self):
        super().setUp()
        self.site = Site()
        self.addCleanup(self.site.server_close)
        self.addCleanup(self.site.shutdown)
        # A temporary home has no keychain, so macOS would show a dialog.
        words = [*fixture.LOCAL_ONLY] if sys.platform == "darwin" else []
        words += [
            fixture.test_browser(),
            "--no-sandbox",
            "--use-mock-keychain",
            "--disable-features=MacAppCodeSignClone",
        ]
        words += ["--password-store=basic", "--disable-background-networking"]
        quoted = " ".join("'" + word.replace("'", "'\\''") + "'" for word in words)
        self.program = self.script(f'exec {quoted} "$@"\n')
        self.addCleanup(self.end)

    def end(self):
        with suppress(OSError):
            lock = os.readlink(self.profile / "SingletonLock")
            os.kill(int(lock.rsplit("-", 1)[1]), signal.SIGKILL)

    def start(self):
        # PAPERBRIDGE_TEST_WINDOW opens real windows for a few seconds.
        window = os.environ.get("PAPERBRIDGE_TEST_WINDOW")
        options = [] if window else ["--headless"]
        return self.run_command("start", *options, "--chrome", self.program)

    def visit(self, path):
        page = f"http://127.0.0.1:{self.site.server_port}{path}"
        self.site.seen.pop(path, None)
        request = urllib.request.Request(f"{self.url}/json/new?{page}", method="PUT")
        urllib.request.urlopen(request, timeout=10).close()
        deadline = time.monotonic() + 15
        while path not in self.site.seen:
            self.assertLess(time.monotonic(), deadline)
            time.sleep(0.05)
        return self.site.seen[path]

    def test_a_sign_in_survives_a_restart(self):
        self.gateway("127.0.0.1")
        self.assertEqual(self.start()["status"], "started")
        self.assertEqual(self.start()["status"], "already_running")
        status = self.run_command("status")
        self.assertTrue(status["own_profile"])
        self.assertEqual(status["gateway"]["cookies"], 0)
        self.visit("/set")
        self.assertEqual(self.run_command("status")["gateway"]["session_cookies"], 1)
        self.assertEqual(self.run_command("stop")["status"], "stopped")
        self.assertEqual(self.run_command("stop")["status"], "not_running")
        self.assertEqual(self.start()["status"], "started")
        self.assertEqual(self.visit("/again"), f"proxy={SECRET}")
        self.assertEqual(self.run_command("stop")["status"], "stopped")

    def test_another_profile_is_left_alone(self):
        self.start()
        other = ("--profile-dir", str(self.home / "other"))
        refused = self.run_command("stop", *other, code=1)
        self.assertEqual(refused["error"], "browser_not_ours")
        self.assertEqual(self.run_command("status")["status"], "running")
        mine, self.url = self.url, f"http://127.0.0.1:{free_port()}"
        refused = self.run_command("start", "--chrome", self.program, code=1)
        self.assertEqual(refused["error"], "browser_profile_in_use")
        self.url = mine
        self.assertEqual(self.run_command("stop")["status"], "stopped")


if __name__ == "__main__":
    unittest.main()
