"""Offline policy contracts, exercised through the candidate CLI only."""

import json
import secrets
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BINARY = Path(__file__).resolve().parents[2] / "target/cpp-debug/paperbridge-cpp"
if __name__ == "__main__" and len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    BINARY = Path(sys.argv.pop(1)).resolve()
PAPER_ID = "64cb51ec4e8d"
SECRET = secrets.token_hex(16)


class Policy(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.home = Path(temp.name)
        self.env = {
            "HOME": temp.name,
            "XDG_CONFIG_HOME": temp.name,
            "XDG_DATA_HOME": temp.name,
        }
        self.config = self.home / "paperbridge" / "config.toml"

    def invoke(self, *args, code=0):
        result = subprocess.run(
            [BINARY, "--json", *args],
            cwd=self.home,
            env=self.env,
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )
        self.assertNotIn(SECRET, result.stdout + result.stderr)
        self.assertEqual(result.returncode, code, result.stderr)
        self.assertEqual(result.stdout if code else result.stderr, "")
        return json.loads(result.stderr if code else result.stdout)

    def corpus(self, name):
        root = self.home / name
        root.mkdir()
        metadata = {"id": PAPER_ID, "title": name}
        manifest = {"papers": [{"paper": {"metadata": metadata}}]}
        (root / "corpus.json").write_text(json.dumps(manifest))
        return root

    def read_title(self, *options):
        result = self.invoke("papers", "open", "--paper-id", PAPER_ID, *options)
        return result["metadata"]["title"]

    def test_empty_home(self):
        self.env |= {
            "PAPERBRIDGE_ALLOW_PROVIDERS": "0",
            "PAPERBRIDGE_ALLOW_ZOTERO": "0",
        }
        status = self.invoke("status")
        self.assertEqual(status["network"], "local_only")
        self.assertFalse(status["paperseed"]["ready"])
        self.assertEqual(self.invoke("paperseed", "corpus", "status")["papers"], 0)
        error = self.invoke("papers", "open", "--paper-id", PAPER_ID, code=1)
        self.assertEqual(error["error"], "not_found")
        self.assertEqual(list(self.home.iterdir()), [])

    def test_precedence(self):
        self.config.parent.mkdir()
        self.config.write_text(
            f"paperseed_corpus_root = '{self.corpus('toml')}'\n"
            f"api_key = '{SECRET}'\npaperseed_auto_download = true\n"
        )
        self.assertEqual(self.read_title(), "toml")
        self.env["PAPERBRIDGE_PAPERSEED_CORPUS_ROOT"] = str(self.corpus("env"))
        self.assertEqual(self.read_title(), "env")
        self.assertEqual(self.read_title("--corpus", self.corpus("cli")), "cli")
        self.assertEqual(self.invoke("paperseed", "corpus", "status")["papers"], 1)

    def allowed(self):
        permissions = self.invoke("status")["permissions"]
        return {name for name, value in permissions.items() if value["allowed"]}

    def test_permissions(self):
        self.assertEqual(self.allowed(), {"providers"})
        self.config.parent.mkdir()
        library = f"backend_mode = 'cloud'\napi_key = '{SECRET}'\nuser_id = 1\n"
        self.config.write_text(library)
        self.assertEqual(self.allowed(), {"providers", "library"})
        self.config.write_text(library + "allow_writes = true\nallow_browser = true\n")
        everything = {"providers", "library", "changes", "browser"}
        self.assertEqual(self.allowed(), everything)
        # The environment overrides the file, both ways.
        for name in ("PROVIDERS", "ZOTERO", "WRITES", "BROWSER"):
            self.env["PAPERBRIDGE_ALLOW_" + name] = "0"
        self.assertEqual(self.allowed(), set())
        self.assertEqual(self.invoke("status")["network"], "local_only")
        self.config.write_text(library + "allow_providers = false\n")
        for name in [n for n in self.env if "ALLOW" in n]:
            del self.env[name]
        self.assertEqual(self.allowed(), {"library"})
        # A value of the wrong type never allows anything.
        self.config.write_text(library + "allow_zotero = 'yes'\nallow_writes = 1\n")
        self.assertEqual(self.allowed(), {"providers"})

    @unittest.skipUnless(sys.platform == "darwin", "macOS keeps settings elsewhere")
    def test_macos_settings(self):
        library = self.home / "Library/Application Support/paperbridge/config.toml"
        library.parent.mkdir(parents=True)
        library.write_text(f"paperseed_corpus_root = '{self.corpus('mac')}'\n")
        del self.env["XDG_CONFIG_HOME"]
        self.assertEqual(self.read_title(), "mac")
        config = self.home / ".config/paperbridge/config.toml"
        config.parent.mkdir(parents=True)
        config.write_text(f"paperseed_corpus_root = '{self.corpus('dot')}'\n")
        self.assertEqual(self.read_title(), "dot")

    def test_config_override_and_redaction(self):
        custom = self.home / "custom.toml"
        self.env["PAPERBRIDGE_CONFIG"] = str(custom)
        custom.write_text(f"paperseed_corpus_root = '{self.corpus('custom')}'\n")
        self.assertEqual(self.read_title(), "custom")
        custom.write_text(f"api_key = '{SECRET}\n")
        self.assertEqual(self.invoke("status", code=1)["error"], "invalid_config")

    def test_audit_preserves_manifest(self):
        root = self.corpus("local")
        manifest = root / "corpus.json"
        before = manifest.read_bytes()
        error = self.invoke(
            "papers",
            "open",
            "--paper-id",
            PAPER_ID,
            "--corpus",
            root,
            "--audit-jsonl",
            manifest,
            code=1,
        )
        self.assertEqual(error["error"], "audit_failed")
        self.assertEqual(manifest.read_bytes(), before)

    def test_audit_is_explicit_and_minimal(self):
        root = self.corpus("private-title")
        audit = self.home / "audit.jsonl"
        self.read_title("--corpus", root)
        self.assertFalse(audit.exists())
        for _ in range(2):
            self.read_title("--corpus", root, "--audit-jsonl", audit)
        events = [json.loads(line) for line in audit.read_text().splitlines()]
        self.assertEqual(
            events,
            [{"operation": "open", "source": "paperseed", "view": "metadata"}] * 2,
        )


if __name__ == "__main__":
    unittest.main()
