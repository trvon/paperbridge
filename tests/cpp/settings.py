"""The config commands: what they save is what the other commands use."""

import json
import os
import pty
import secrets
import subprocess
import sys
import tempfile
import termios
import threading
import unittest
from concurrent.futures import ThreadPoolExecutor
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

BINARY = Path(__file__).resolve().parents[2] / "target/cpp-debug/paperbridge-cpp"
if __name__ == "__main__" and len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    BINARY = Path(sys.argv.pop(1)).resolve()
SECRET = secrets.token_hex(12)
# The comments, the unknown setting and the table must survive every change.
FILE = """# Mine é🐟
allow_browser = false  # keep é
hf_token = "é🐟" # not read

backend_mode = 'local' # é
[other]
allow_writes = "x"
"""


class Zotero(ThreadingHTTPServer):
    def __init__(self):
        self.calls, self.status = [], 200
        self.reply = {"userID": 4711, "username": "someone"}
        server = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def do_GET(self):
                server.calls.append((self.path, self.headers.get("Zotero-API-Key")))
                body = json.dumps(server.reply).encode()
                self.send_response(server.status)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

        super().__init__(("127.0.0.1", 0), Handler)
        threading.Thread(target=self.serve_forever, daemon=True).start()
        self.base = f"http://127.0.0.1:{self.server_port}"


class Settings(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.home = Path(temp.name).resolve()
        self.env = {"HOME": str(self.home), "XDG_CONFIG_HOME": str(self.home)}
        self.file = self.home / "paperbridge/config.toml"

    def run_raw(self, *args, stdin=""):
        return subprocess.run(
            [BINARY, *args],
            cwd=self.home,
            env=self.env,
            input=stdin,
            capture_output=True,
            text=True,
            timeout=20,
            check=False,
        )

    def config(self, *args, code=0, stdin="", leaks=False):
        result = self.run_raw("config", *args, "--json", stdin=stdin)
        self.assertEqual(result.returncode, code, result.stderr)
        if not leaks:
            self.assertNotIn(SECRET, result.stdout + result.stderr)
        return json.loads(result.stdout or result.stderr)

    def write(self, text):
        self.file.parent.mkdir(exist_ok=True)
        self.file.write_text(text)

    def allowed(self, name):
        status = json.loads(self.run_raw("status", "--json").stdout)
        return status["permissions"][name]["allowed"]

    def test_saved_settings_take_effect(self):
        self.assertFalse(self.allowed("browser"))
        self.config("set", "allow_browser", "true")
        self.assertTrue(self.allowed("browser"))
        self.config("set", "allow_providers", "false")
        self.assertFalse(self.allowed("providers"))
        self.config("unset", "allow_browser")
        self.assertFalse(self.allowed("browser"))
        self.assertFalse(self.allowed("library"))
        self.config("set", "user_id", "4711")
        self.config("set", "api_key", "-", stdin=SECRET + "\n")
        self.assertTrue(self.allowed("library"))
        self.config("set", "paperseed_corpus_root", str(self.home / "none"))
        self.assertEqual(self.config("check")["problems"], [])
        if os.name == "posix":
            self.assertEqual(self.file.stat().st_mode & 0o777, 0o600)
        self.assertEqual(
            # Windows locks a file, which stays.
            {entry.name for entry in self.file.parent.iterdir()}
            - {".paperbridge.lock"},
            {"config.toml"},
        )

    def test_a_change_keeps_the_rest_of_the_file(self):
        self.write(FILE)
        self.config("set", "allow_browser", "true")
        self.config("set", "backend_mode", "hybrid")
        text = FILE.replace("= false ", "= true ").replace("'local'", "'hybrid'")
        self.assertEqual(self.file.read_text(), text)
        self.config("set", "allow_writes", "true")
        self.assertEqual(
            self.file.read_text(),
            text.replace("[other]", "allow_writes = true\n[other]"),
        )
        self.config("unset", "allow_writes")
        self.config("unset", "backend_mode")
        self.config("unset", "backend_mode")
        self.assertEqual(
            self.file.read_text(), text.replace("backend_mode = 'hybrid' # é\n", "")
        )
        for value in ("a\"b'c\\d é", "'", "#x"):
            self.write("core_api_key = 'x'#y")
            self.config("set", "core_api_key", value)
            self.assertTrue(self.file.read_text().endswith("#y"))
            shown = self.config("get", "core_api_key", "--show-secret")
            self.assertEqual(shown["value"], value)

    def test_a_link_stays_a_link(self):
        real = self.home / "dotfiles.toml"
        real.write_text("user_id = 1\n")
        self.file.parent.mkdir()
        self.file.symlink_to(real)
        self.config("set", "user_id", "2")
        self.assertTrue(self.file.is_symlink())
        self.assertEqual(real.read_text(), "user_id = 2\n")

    def test_changes_at_the_same_time_are_all_kept(self):
        names = ["core_api_key", "ads_api_token", "scholarapi_key", "pdftotext"]
        with ThreadPoolExecutor(4) as pool:
            list(pool.map(lambda name: self.config("set", name, str(self.home)), names))
        self.assertEqual(
            sorted([line.split()[0] for line in self.file.read_text().splitlines()]),
            sorted(names),
        )

    @unittest.skipUnless(sys.platform == "darwin", "macOS keeps an older location")
    def test_the_file_in_use_is_the_one_changed(self):
        del self.env["XDG_CONFIG_HOME"]
        old = self.home / "Library/Application Support/paperbridge/config.toml"
        old.parent.mkdir(parents=True)
        old.write_text("user_id = 1\n")
        self.assertEqual(self.config("path")["path"], str(old))
        self.config("set", "allow_browser", "true")
        self.assertIn("allow_browser", old.read_text())
        self.assertFalse((self.home / ".config").exists())

    def test_wrong_input_changes_nothing(self):
        self.write(FILE)
        for name, value in (
            ("allow_browser", "yes"),
            ("user_id", "12a"),
            ("user_id", "01"),
            ("paperseed_corpus_root", "papers"),
            ("backend_mode", "zzz"),
            ("pdftotext", "bin/pdftotext"),
            ("api_key", SECRET + "!"),
            ("cloud_api_base", "https://example.org"),
            ("local_api_base", "http://10.0.0.1:1/api"),
            ("institution_gateway_url", "http://example.org/login"),
            ("core_api_key", "a\nb"),
            ("core_api_key", ""),
            ("hf_token", "x"),
            ("grobid_url", "localhost:8070"),
            ("grobid_url", "http://me@host:8070"),
            ("grobid_image", "-v/:/x"),
            ("grobid_image", "a b"),
            ("grobid_timeout_secs", "soon"),
        ):
            with self.subTest(name=name, value=value):
                self.config("set", name, value, code=2)
        self.assertEqual(self.file.read_text(), FILE)
        self.write(f'api_key = "{SECRET}\n')
        self.config("set", "user_id", "1", code=1)
        self.assertEqual(self.file.read_text(), f'api_key = "{SECRET}\n')
        self.assertIn("line 1", self.config("check", code=1)["problems"][0])
        self.assertEqual(self.run_raw("config", "path").returncode, 0)

    def test_get_masks_secrets(self):
        self.write(f'api_key = "{SECRET}"\ncore_api_key = "{SECRET}"\nuser_id = 5\n')
        rows = {row["key"]: row for row in self.config("get")["settings"]}
        self.assertTrue(rows["api_key"]["masked"])
        self.assertEqual(rows["user_id"]["value"], "5")
        self.assertEqual(rows["allow_writes"]["value"], "false")
        self.assertIsNone(rows["group_id"]["value"])
        self.assertNotIn(SECRET, self.run_raw("config", "get").stdout)
        self.config("get", "api_key")
        shown = self.config("get", "api_key", "--show-secret", leaks=True)
        self.assertEqual(shown["value"], SECRET)
        self.env["PAPERBRIDGE_USER_ID"] = "6"
        shown = self.config("get", "user_id")
        self.assertEqual((shown["value"], shown["source"]), ("6", "environment"))
        changed = self.run_raw("config", "set", "user_id", "7")
        self.assertIn("PAPERBRIDGE_USER_ID", changed.stderr)

    def test_check(self):
        result = self.config("check")
        self.assertTrue(result["valid"])
        self.assertIn("config init", result["notes"][0])
        self.write('allow_writes = "true"\nuser_id = "5"\nhf_token = "x"\n')
        result = self.config("check", code=1)
        self.assertEqual(len(result["problems"]), 2)
        self.assertIn("hf_token", result["notes"][0])
        self.write(f'api_key = "{SECRET}"\n')
        self.file.chmod(0o644)
        result = self.config("check", code=1)
        self.assertIn("Zotero", result["problems"][0])
        self.assertIn("Other accounts", result["notes"][0])
        self.write('backend_mode = "local"\nuser_id = 0\npaperseed_corpus_root = "p"\n')
        self.assertTrue(self.allowed("library"))
        self.assertEqual(self.config("check")["problems"], [])
        self.config("set", "user_id", "0")
        self.write("allow_zotero = false\n")
        self.assertIn("allow_zotero", self.config("check")["notes"][0])
        for value in ("1.5", "[]", "{}", "1"):
            self.write(f'cloud_api_base = {value}\napi_key = "{SECRET}"\n')
            self.config("init", code=1)
            self.config("get")
        for old in ("validate", "doctor"):
            self.assertFalse(self.config(old, code=1)["valid"])

    def test_init(self):
        self.config("init", code=2)
        api = Zotero()
        self.addCleanup(api.server_close)
        self.addCleanup(api.shutdown)
        self.config("set", "cloud_api_base", api.base)
        self.config("init", "--key-file", "-", stdin=SECRET, code=1)
        self.assertEqual(api.calls, [], "a real key must not reach a test server")
        self.env["PAPERBRIDGE_LOOPBACK_FIXTURE_KEY"] = SECRET
        before = self.file.read_text()
        result = self.config("init", "--key-file", "-", "--dry-run", stdin=SECRET)
        self.assertEqual((result["user_id"], result["saved"]), ("4711", False))
        self.assertEqual(self.file.read_text(), before)
        api.reply["access"] = {"user": {"library": True, "write": True}}
        result = self.config("init", "--key-file", "-", stdin=SECRET + "\n")
        self.assertTrue(result["key_can_write"])
        self.assertEqual(api.calls[-1], ("/keys/current?format=json", SECRET))
        self.assertTrue(self.allowed("library"))
        self.assertEqual(self.config("init", "--dry-run")["user_id"], "4711")
        self.assertEqual(self.config("resolve-user-id")["saved"], False)
        saved = self.file.read_text()
        for status, reply in (
            (403, {}),
            (404, {}),
            (200, {}),
            (200, []),
            (200, {"userID": "4711"}),
            (200, {"userID": 0}),
        ):
            api.status, api.reply = status, reply
            with self.subTest(status=status, reply=reply):
                self.config("init", code=1)
        self.assertEqual(self.file.read_text(), saved)

    def type_key(self, typed, end):
        """Types at the prompt. Returns the exit status, the screen, and if echo is back on."""
        parent, child = pty.openpty()
        try:
            with subprocess.Popen(
                [BINARY, "config", "init"],
                env=self.env,
                stdin=child,
                stdout=child,
                stderr=child,
            ) as process:
                shown = b""
                while b"API key: " not in shown:
                    shown += os.read(parent, 1000)
                os.write(parent, typed)
                while end not in shown:
                    shown += os.read(parent, 1000)
                echo = termios.tcgetattr(child)[3] & termios.ECHO
                return process.wait(10), shown, bool(echo)
        finally:
            os.close(child)
            os.close(parent)

    def test_a_typed_key_is_not_shown(self):
        api = Zotero()
        self.addCleanup(api.server_close)
        self.addCleanup(api.shutdown)
        self.config("set", "cloud_api_base", api.base)
        self.env["PAPERBRIDGE_LOOPBACK_FIXTURE_KEY"] = SECRET
        before = self.file.read_text()
        status, _, echo = self.type_key(SECRET[:4].encode() + b"\x03", b"cancelled")
        self.assertEqual((status, echo), (1, True))
        self.assertEqual((api.calls, self.file.read_text()), ([], before))
        typed = b"x\x7f" + SECRET.encode() + b"\n"
        status, shown, echo = self.type_key(typed, b"Saved.")
        self.assertEqual((status, echo), (0, True))
        self.assertNotIn(SECRET.encode(), shown)
        self.assertIn(SECRET, self.file.read_text())

    def test_refusals_lead_to_setup(self):
        status = json.loads(self.run_raw("status", "--json").stdout)
        self.assertEqual(
            status["permissions"]["library"]["try"], ["paperbridge config init"]
        )
        self.assertIn("config init", self.run_raw("status").stdout)
        refused = json.loads(self.run_raw("library", "search", "x", "--json").stderr)
        self.assertIn("paperbridge config init", refused["try"])

    def test_snippet(self):
        claude = self.config("snippet", "--target", "claude")
        self.assertEqual(
            claude["mcpServers"]["paperbridge"],
            {"command": "paperbridge", "args": ["serve"]},
        )
        code = self.config(
            "snippet", "opencode", "--profile", "full", "--binary-path", "/x"
        )
        command = code["mcp"]["paperbridge"]["command"]
        self.assertEqual(command, ["/x", "serve", "--profile", "full"])
        for words in self.config("snippet", "pi")["paperbridge"]["commands"].values():
            usage = self.run_raw(*words[1:3], "--help").stdout
            for word in words[3:]:
                if word.startswith("--"):
                    self.assertIn(word, usage)


if __name__ == "__main__":
    unittest.main()
