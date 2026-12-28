"""Offline PDF extraction using synthetic Paperseed bytes and disposable helpers."""

import importlib
import json
import os
import select
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/dev"))
ref = importlib.import_module("reference_contract")
fixture = importlib.import_module("pdf_fixture")
BINARY = ROOT / "target/cpp-debug/paperbridge-cpp"
if __name__ == "__main__" and len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    BINARY = Path(sys.argv.pop(1)).resolve()
HASH = "9e7538bf57016be3174c6aaa6c29485fc47f333fd5f11e537c4d39e046a6aee1"
HIT = "paperseed:" + HASH[:12]


class Pdf(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.home = Path(tmp.name)
        self.env = ref.sandbox(self.home)
        self.root = self.home / "corpus"
        self.pdf = self.root / "files" / HASH[:2] / (HASH + ".pdf")
        self.pdf.parent.mkdir(parents=True)
        self.pdf.write_bytes(fixture.river_pdf())
        self.row: dict[str, object] = {
            "paper": {
                "metadata": {"id": HASH[:12], "title": "River"},
                "file": {
                    "hash": HASH,
                    "path": "/ignore/manifest/path.pdf",
                    "mime": "application/pdf",
                },
            }
        }
        self.manifest = self.root / "corpus.json"
        self.save()

    def save(self):
        self.manifest.write_text(json.dumps({"papers": [self.row]}))

    def helper(self, body):
        exe = self.home / "extract"
        exe.write_text("#!/bin/sh\n" + body + "\n")
        exe.chmod(0o700)
        self.env["PAPERBRIDGE_PDFTOTEXT"] = str(exe)

    def read(self, **args):
        with ref.server(BINARY, "core", self.home, self.env) as rpc:
            rpc(
                "initialize",
                protocolVersion="2025-06-18",
                capabilities={},
                clientInfo={"name": "test", "version": "1"},
            )
            rpc("notifications/initialized")
            return rpc(
                "tools/call",
                name="open_paper",
                arguments={"hit_id": HIT, "want": ["fulltext"], **args},
            )["result"]["structuredContent"]

    @unittest.skipUnless(shutil.which("pdftotext"), "optional pdftotext not installed")
    def test_pdftotext(self):
        self.env["PAPERBRIDGE_PDFTOTEXT"] = str(shutil.which("pdftotext"))
        self.check_real_pdf()

    def test_built_in_reader(self):
        self.check_real_pdf()

    def stored(self, data):
        (self.home / "other.pdf").write_bytes(data)
        command = [BINARY, "--json", "papers", "add", "other.pdf", "--no-fulltext"]
        added = subprocess.check_output(command, cwd=self.home, env=self.env)
        return self.read(hit_id="paperseed:" + json.loads(added)["metadata"]["id"])

    def test_encrypted_without_a_password(self):
        result = self.stored(fixture.ENCRYPTED_RIVER_PDF)
        self.assertEqual(result["fulltext"]["content"], "Café river ecology.")

    def test_a_server_sees_every_change(self):
        """Rows are kept between calls, but never after corpus.json changed."""

        def write(title, how):
            self.row["paper"]["metadata"]["title"] = title
            if how == "replaced":
                other = self.root / "new.json"
                other.write_text(json.dumps({"papers": [self.row]}))
                other.replace(self.manifest)
            else:
                self.save()
            if how == "old times":  # Same size and modification time.
                os.utime(self.manifest, (1_000_000_000, 1_000_000_000))

        with ref.server(BINARY, "core", self.home, self.env) as rpc:
            rpc(
                "initialize",
                protocolVersion="2025-06-18",
                capabilities={},
                clientInfo={"name": "test", "version": "1"},
            )
            rpc("notifications/initialized")

            def title():
                args = {"hit_id": HIT, "want": ["metadata"]}
                result = rpc("tools/call", name="open_paper", arguments=args)["result"]
                return result["structuredContent"]["metadata"]["title"]

            for how in ("in place", "replaced", "old times"):
                write("aaaaa", how)
                self.assertEqual(title(), "aaaaa", how)
                time.sleep(2.2)
                for _ in range(
                    3
                ):  # The first call keeps the rows, the others use them.
                    self.assertEqual(title(), "aaaaa", how)
                write("bbbbb", how)
                self.assertEqual(title(), "bbbbb", how)

    def test_words_placed_by_position(self):
        # No space is shown. The second move is sideways, the third to the next line.
        words = b"(Many) Tj 40 0 Td (river) Tj 32 0 Td (stu-) Tj -72 -14 Td (dies) Tj"
        data = fixture.river_pdf(b"BT /F1 12 Tf 72 720 Td " + words + b" ET\n")
        content = self.stored(data)["fulltext"]["content"]
        self.assertEqual(content.split(), ["Many", "river", "studies"])

    def test_font_after_a_restored_state(self):
        # In F1 the code of A shows B. F2 does not exist.
        text = b"BT /F1 12 Tf 72 720 Td q /F2 12 Tf (one ) Tj Q (AAA) Tj ET\n"
        font = b"/Encoding << /Differences [65 /B] >> "
        content = self.stored(fixture.river_pdf(text, font))["fulltext"]["content"]
        self.assertEqual(content.split(), ["one", "BBB"])

    def test_built_in_reader_failures(self):
        good = fixture.river_pdf()
        for name, data, reason in (
            (
                "locked",
                good.replace(b"/Root", b"/Encrypt 1 0 R /Root"),
                "needs a password",
            ),
            ("junk", b"%PDF-1.4\njunk", "No readable PDF text"),
            ("no text", good.replace(b") Tj", b") Xj"), "No readable PDF text"),
        ):
            with self.subTest(name):
                self.assertNotEqual(data, good)
                result = self.stored(data)
                self.assertEqual(result["error"], "pdf_extraction_failed", result)
                self.assertIn(reason, result["reason"])

    def check_real_pdf(self):
        before = self.manifest.read_bytes()
        cli = json.loads(
            subprocess.check_output(
                [
                    BINARY,
                    "--json",
                    "papers",
                    "open",
                    "--hit-id",
                    HIT,
                    "--want",
                    "fulltext",
                    "--max-chars",
                    "4",
                ],
                cwd=self.home,
                env=self.env,
                timeout=10,
            )
        )
        self.assertEqual(cli["fulltext"]["next_offset"], 5)
        tail = self.read(offset=5)
        self.assertEqual(
            cli["fulltext"]["content"] + tail["fulltext"]["content"],
            "Café river ecology.",
        )
        self.assertEqual(tail["content_provenance"]["origin"], "direct_pdf_text")
        self.assertEqual(
            self.read(want=["structure"], selector="sections[0].text")["structure"],
            "Café river ecology.",
        )
        self.assertEqual(before, self.manifest.read_bytes())
        self.assertFalse((self.root / "text").exists())

    def test_policy_and_integrity(self):
        self.env["PAPERBRIDGE_PDFTOTEXT"] = str(self.home / "missing")
        self.assertEqual(self.read()["error"], "pdf_extractor_unavailable")
        self.helper("echo ignored")
        original = self.pdf.read_bytes()
        self.pdf.write_bytes(original + b"changed")
        self.assertEqual(self.read()["error"], "invalid_corpus")
        self.pdf.unlink()
        target = self.home / "outside.pdf"
        target.write_bytes(original)
        self.pdf.symlink_to(target)
        self.assertEqual(self.read()["error"], "invalid_corpus")

    def test_text_first(self):
        self.row["full_text_path"] = "ignored"
        self.save()
        self.helper("/bin/cat >/dev/null; printf fallback")
        self.assertEqual(self.read()["fulltext"]["content"], "fallback")
        path = self.root / "text" / HASH[:2] / (HASH + ".txt")
        path.parent.mkdir(parents=True)
        path.write_text("Preferred")
        self.assertEqual(self.read()["fulltext"]["content"], "Preferred")

    def test_helper_isolation(self):
        self.env["PAPERBRIDGE_API_KEY"] = "test-only"
        self.helper(
            'test -z "$PAPERBRIDGE_API_KEY" || exit 1; /bin/cat >/dev/null; printf isolated'
        )
        self.assertEqual(self.read()["fulltext"]["content"], "isolated")
        self.helper(r"/bin/cat >/dev/null; printf '\377'")
        self.assertEqual(self.read()["error"], "pdf_extraction_failed")

    def test_bounds(self):
        self.helper("exec /bin/sleep 10")
        self.assertEqual(self.read(timeout_ms=150)["error"], "timeout")
        self.helper("echo private-error >&2; exit 2")
        failed = self.read()
        self.assertEqual(failed["error"], "pdf_extraction_failed")
        self.assertNotIn("private-error", str(failed))
        self.helper("exec /usr/bin/yes x")
        self.assertEqual(self.read()["error"], "pdf_too_large")

    def test_cancel(self):
        marker = self.home / "pid"
        self.helper(f'echo $$ > "{marker}"; exec /bin/sleep 10')
        with subprocess.Popen(
            [BINARY, "serve"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            env=self.env,
            cwd=self.home,
            bufsize=0,
        ) as p:
            assert p.stdin and p.stdout
            writer, reader = p.stdin, p.stdout

            def send(method, key=None, **params):
                frame = {"jsonrpc": "2.0", "method": method, "params": params}
                if key is not None:
                    frame["id"] = key
                writer.write(json.dumps(frame).encode() + b"\n")

            def receive():
                self.assertTrue(select.select([reader], [], [], 2)[0])
                return json.loads(reader.readline())

            try:
                send(
                    "initialize",
                    0,
                    protocolVersion="2025-06-18",
                    capabilities={},
                    clientInfo={"name": "test", "version": "1"},
                )
                receive()
                send("notifications/initialized")
                send(
                    "tools/call",
                    1,
                    name="open_paper",
                    arguments={"hit_id": HIT, "want": ["fulltext"]},
                )
                for _ in range(100):
                    if marker.exists() and marker.stat().st_size:
                        break
                    self.assertFalse(select.select([reader], [], [], 0.02)[0])
                pid = int(marker.read_text())
                send("notifications/cancelled", requestId=1)
                send("tools/call", 2, name="open_paper", arguments={"hit_id": HIT})
                self.assertEqual(receive()["id"], 2)
                with self.assertRaises(ProcessLookupError):
                    os.kill(pid, 0)
            finally:
                p.kill()


if __name__ == "__main__":
    unittest.main()
