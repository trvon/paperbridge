"""Import into disposable corpora through the public CLI. No network or user config."""

import json
import os
import random
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts/dev"))
import pdf_fixture as fixture

BINARY = Path(__file__).resolve().parents[2] / "target/cpp-debug/paperbridge-cpp"
if __name__ == "__main__" and len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    BINARY = Path(sys.argv.pop(1)).resolve()

HELD = """import os, sys
if os.name == "posix":
    import fcntl
    fcntl.flock(os.open(sys.argv[1], os.O_RDONLY), fcntl.LOCK_EX)
else:
    import msvcrt
    lock = os.open(os.path.join(sys.argv[1], ".paperbridge.lock"), os.O_RDWR | os.O_CREAT)
    msvcrt.locking(lock, msvcrt.LK_LOCK, 1)
print("held", flush=True)
sys.stdin.read()
"""


def tree(root):
    return {
        str(path.relative_to(root)): path.read_bytes()
        for path in sorted(root.rglob("*"))
        if path.is_file() and path.name != ".paperbridge.lock"
    }


class Corpus(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.home = Path(temp.name)
        self.env = {
            "HOME": temp.name,
            "XDG_CONFIG_HOME": temp.name,
            "XDG_DATA_HOME": temp.name,
            "PAPERBRIDGE_ALLOW_PROVIDERS": "0",
            "PAPERBRIDGE_ALLOW_ZOTERO": "0",
        }
        self.root = self.home / "corpus"

    def command(self, *args):
        return [BINARY, "--json", *args, "--corpus", self.root]

    def run_cli(self, *args, code=0):
        result = subprocess.run(
            self.command(*args),
            env=self.env,
            cwd=self.home,
            capture_output=True,
            text=True,
            timeout=30,
            check=False,
        )
        self.assertEqual(result.returncode, code, result.stderr)
        self.assertEqual(result.stdout if code else result.stderr, "")
        return json.loads(result.stderr if code else result.stdout)

    def add(self, name, *args, code=0):
        return self.run_cli("paperseed", "corpus", "import", name, *args, code=code)

    def file(self, name, data):
        path = self.home / name
        path.write_bytes(data if isinstance(data, bytes) else data.encode())
        return name

    def papers(self):
        return json.loads((self.root / "corpus.json").read_text())["papers"]

    def check_corpus(self):
        """Every record must point at complete files."""
        rows = self.papers()
        ids = [row["paper"]["metadata"]["id"] for row in rows]
        self.assertEqual(len(ids), len(set(ids)))
        for row in rows:
            stored = Path(row["paper"]["file"]["path"])
            self.assertEqual(stored.stat().st_size, row["paper"]["file"]["size_bytes"])
            self.assertTrue(stored.name.startswith(row["paper"]["file"]["hash"]))
            if "full_text_path" in row:
                self.assertTrue(Path(row["full_text_path"]).is_file())
        return rows

    def spawn(self, name):
        return subprocess.Popen(
            self.command("paperseed", "corpus", "import", name),
            env=self.env,
            cwd=self.home,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )


class Imports(Corpus):
    def test_import_search_and_open(self):
        paper = self.add(self.file("River study.txt", "Café kingfisher.\n"))
        key = paper["metadata"]["id"]
        self.assertEqual(paper["metadata"]["title"], "River study")
        self.assertEqual(paper["metadata"]["license"], "user-owned-private")
        self.assertTrue(paper["file"]["hash"].startswith(key))
        row = self.check_corpus()[0]
        self.assertEqual(row["paper"], paper)
        self.assertEqual(Path(row["full_text_path"]).read_text(), "Café kingfisher.\n")
        hits = self.run_cli("papers", "search", "River study", "--cache", "only")[
            "hits"
        ]
        self.assertEqual([hit["hit_id"] for hit in hits], ["paperseed:" + key])
        opened = self.run_cli(
            "papers", "open", "--hit-id", "paperseed:" + key, "--want", "fulltext"
        )
        self.assertEqual(opened["fulltext"]["content"], "Café kingfisher.\n")
        self.assertEqual(
            self.run_cli("paperseed", "corpus", "reindex")["index_docs"], 1
        )
        self.assertEqual(
            self.run_cli("papers", "search", "kingfisher", "--cache", "only")[
                "total_count"
            ],
            1,
        )

    def test_rust_index_is_not_touched(self):
        self.add(self.file("a.txt", "alpha"))
        (self.root / "corpus.idx.bin").write_bytes(b"rust index")
        self.run_cli("paperseed", "corpus", "reindex")
        before = tree(self.root)
        self.add(self.file("b.txt", "beta"))
        after = tree(self.root)
        changed = {name for name in before if before[name] != after[name]}
        self.assertEqual(changed, {"corpus.json", "paperbridge-fts.sqlite3"})
        added = {Path(name).parts[0] for name in after.keys() - before.keys()}
        self.assertEqual(added, {"files", "text"})

    def test_reimport_keeps_metadata(self):
        source = self.file("a.txt", "alpha")
        key = self.add(source, "--title", "Kept", "--license", "CC BY")["metadata"][
            "id"
        ]
        self.add(self.file("b.txt", "beta"))
        manifest = self.root / "corpus.json"
        data = json.loads(manifest.read_text())
        extra = {
            "doi": "10.5555/a",
            "authors": ["Ada"],
            "arxiv_id": "2401.01234",
            "new": [1],
        }
        data["papers"][0]["paper"]["metadata"].update(extra)
        data["papers"][0]["note"] = data["other"] = {"z": 1, "a": 2}
        manifest.write_text(json.dumps(data))
        manifest.chmod(0o640)
        again = self.add(source, "--no-fulltext")["metadata"]
        self.assertEqual(again, {**extra, **again})
        self.assertEqual((again["title"], again["license"]), ("Kept", "cc-by"))
        self.assertEqual(json.loads(manifest.read_text()), data)
        if os.name == "posix":
            self.assertEqual(manifest.stat().st_mode & 0o777, 0o640)
        self.assertIn('"z": 1,\n', manifest.read_text().split('"other"')[1])
        moved = self.add(source, "--title", "New")["metadata"]
        self.assertEqual((moved["title"], moved["license"]), ("New", "cc-by"))
        self.assertEqual(
            next(r["paper"]["metadata"]["id"] for r in self.check_corpus()), key
        )

    def test_reimport_keeps_a_known_type(self):
        self.add(self.file("a.PDF", b"%PDF-1.4 x"), "--no-fulltext")
        paper = self.add(self.file("noname", b"%PDF-1.4 x"), "--no-fulltext")
        self.assertEqual(paper["file"]["mime"], "application/pdf")
        self.assertTrue(paper["file"]["path"].endswith(".pdf"))
        self.assertEqual(len(self.check_corpus()), 1)

    def test_types_and_links(self):
        for name, mime, text in (
            ("a.md", "text/markdown", True),
            ("b.TXT", "text/plain", True),
            ("c.html", "application/octet-stream", False),
            ("noext", "application/octet-stream", False),
            ("empty.txt", "text/plain", True),
        ):
            with self.subTest(name):
                paper = self.add(
                    self.file(name, "" if "empty" in name else "body " + name)
                )
                self.assertEqual(paper["file"]["mime"], mime)
                self.assertEqual("full_text_path" in self.papers()[-1], text)
        (self.home / "link.txt").symlink_to("a.md")
        self.assertEqual(self.add("link.txt")["metadata"]["title"], "a")
        self.assertEqual(len(self.check_corpus()), 5)

    def test_pdf_text(self):
        source = self.file("r.pdf", fixture.river_pdf())
        self.env["PAPERBRIDGE_PDFTOTEXT"] = str(self.home / "missing")
        error = self.add(source, code=1)
        self.assertEqual(error["error"], "pdf_extractor_unavailable")
        self.assertIn("--no-fulltext", error["reason"])
        self.assertFalse(self.root.exists())
        helper = self.home / "extract"
        helper.write_text("#!/bin/sh\nexit 1\n")
        helper.chmod(0o700)
        self.env["PAPERBRIDGE_PDFTOTEXT"] = str(helper)
        self.assertEqual(self.add(source, code=1)["error"], "pdf_extraction_failed")
        self.assertFalse(self.root.exists())
        self.add(source, "--no-fulltext")
        self.assertNotIn("full_text_path", self.papers()[0])
        helper.write_text("#!/bin/sh\ncat >/dev/null\necho 'Extracted river'\n")
        self.add(source)
        row = self.check_corpus()[0]
        self.assertEqual(Path(row["full_text_path"]).read_text(), "Extracted river")
        # Stored text is reused, not extracted again.
        helper.write_text("#!/bin/sh\nexit 1\n")
        self.add(source)
        self.assertEqual(self.check_corpus(), [row])

    def test_real_pdf(self):
        self.add(self.file("r.pdf", fixture.river_pdf()))
        text = Path(self.check_corpus()[0]["full_text_path"]).read_text()
        self.assertEqual(text, "Café river ecology.")

    def test_bad_input_writes_nothing(self):
        cases = [
            (self.file("x.pdf", "not a pdf"), "invalid_input"),
            (self.file("latin.txt", b"caf\xe9"), "invalid_input"),
            ("missing.txt", "invalid_input"),
            (".", "invalid_input"),
        ]
        with (self.home / "big.bin").open("wb") as big:
            big.truncate(64 * 1024 * 1024 + 1)
        cases.append(("big.bin", "invalid_input"))
        for name, code in cases:
            with self.subTest(name):
                self.assertEqual(self.add(name, code=1)["error"], code)
                self.assertFalse(self.root.exists())
        self.assertEqual(
            self.add("x.pdf", "--no-fulltext", code=1)["error"], "invalid_input"
        )
        self.assertFalse(self.root.exists())

    def test_unreadable_manifest_is_left_alone(self):
        source = self.file("a.txt", "alpha")
        self.root.mkdir()
        manifest = self.root / "corpus.json"
        for raw in ("{bad", "[]", '{"papers":{}}', ""):
            with self.subTest(raw):
                manifest.write_text(raw)
                self.assertEqual(self.add(source, code=1)["error"], "invalid_corpus")
                self.assertEqual(tree(self.root), {"corpus.json": raw.encode()})
        manifest.unlink()
        elsewhere = self.home / "elsewhere.json"
        elsewhere.write_text('{"papers":[]}')
        manifest.symlink_to(elsewhere)
        self.assertEqual(self.add(source, code=1)["error"], "invalid_corpus")
        self.assertEqual(elsewhere.read_text(), '{"papers":[]}')

    def test_links_and_damage_inside_the_corpus(self):
        source = self.file("a.txt", "alpha")
        outside = self.home / "outside"
        outside.mkdir()
        for name in ("files", "text", ".staging"):
            with self.subTest(name):
                root = self.root = self.home / ("corpus" + name.strip("."))
                root.mkdir()
                (root / name).symlink_to(outside)
                self.add(source, code=1)
                self.assertEqual(list(outside.iterdir()), [])
                self.assertFalse((root / "corpus.json").exists())
        self.root = self.home / "damaged"
        stored = Path(self.add(source)["file"]["path"])
        stored.write_text("altered")
        before = tree(self.root)
        self.assertEqual(self.add(source, code=1)["error"], "invalid_corpus")
        self.assertEqual(tree(self.root), before)

    def test_id_conflict(self):
        source = self.file("a.txt", "alpha")
        self.add(source)
        manifest = self.root / "corpus.json"
        data = json.loads(manifest.read_text())
        digest = data["papers"][0]["paper"]["file"]["hash"]
        data["papers"][0]["paper"]["file"]["hash"] = digest[:12] + "0" * 52
        manifest.write_text(json.dumps(data))
        before = manifest.read_bytes()
        self.assertEqual(self.add(source, code=1)["error"], "id_conflict")
        self.assertEqual(manifest.read_bytes(), before)

    @unittest.skipIf(os.geteuid() == 0, "root ignores permissions")
    def test_read_only_corpus(self):
        source = self.file("a.txt", "alpha")
        self.add(source)
        before = tree(self.root)
        self.root.chmod(0o500)
        (self.root / ".staging").chmod(0o500)
        try:
            error = self.add(self.file("b.txt", "beta"), code=1)
        finally:
            self.root.chmod(0o700)
        self.assertEqual(error["error"], "corpus_unwritable")
        self.assertEqual(tree(self.root), before)

    def test_waits_for_another_import(self):
        self.root.mkdir()
        source = self.file("a.txt", "alpha")
        with subprocess.Popen(
            [sys.executable, "-c", HELD, self.root],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
        ) as holder:
            assert holder.stdin and holder.stdout
            holder.stdout.readline()
            with subprocess.Popen(
                self.command("paperseed", "corpus", "import", source),
                env=self.env,
                cwd=self.home,
                stdout=subprocess.DEVNULL,
            ) as process:
                time.sleep(0.3)
                self.assertIsNone(process.poll())
                self.assertEqual(tree(self.root), {})
                holder.stdin.close()
                self.assertEqual(process.wait(20), 0)
        self.assertEqual(len(self.check_corpus()), 1)

    def test_keeps_a_change_made_while_waiting(self):
        self.root.mkdir()
        self.assertEqual(self.spawn(self.file("a.txt", "alpha")).wait(20), 0)
        manifest = self.root / "corpus.json"
        changed = json.loads(manifest.read_bytes())
        changed["papers"][0]["paper"]["metadata"]["title"] = "Renamed"
        source = self.file("b.txt", "beta")
        with subprocess.Popen(
            [sys.executable, "-c", HELD, self.root],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
        ) as holder:
            assert holder.stdin and holder.stdout
            holder.stdout.readline()
            with self.spawn(source) as process:
                time.sleep(0.5)  # The import has read the old manifest by now.
                self.assertIsNone(process.poll())
                manifest.write_text(json.dumps(changed))
                holder.stdin.close()
                self.assertEqual(process.wait(20), 0)
        titles = {r["paper"]["metadata"]["title"] for r in self.check_corpus()}
        self.assertEqual(titles, {"Renamed", "b"})

    def test_parallel_imports_all_land(self):
        names = [self.file(f"{i}.txt", f"paper {i}") for i in range(24)]
        running = [self.spawn(name) for name in names]
        self.assertEqual([process.wait(60) for process in running], [0] * 24)
        self.assertEqual(
            {r["paper"]["metadata"]["title"] for r in self.check_corpus()},
            {str(i) for i in range(24)},
        )
        self.assertEqual(list((self.root / ".staging").iterdir()), [])

    def test_killed_imports_leave_a_usable_corpus(self):
        chance = random.Random(7)
        self.add(self.file("first.txt", "first"))
        started = time.monotonic()
        self.add(self.file("timed.txt", "timed " * 200_000))
        window = 1.2 * (time.monotonic() - started)
        killed, done = 0, {"first", "timed"}
        staging = self.root / ".staging"
        for i in range(40):
            process = self.spawn(self.file(f"{i}.txt", f"{i} " * 200_000))
            if i % 2:
                time.sleep(chance.uniform(0, window))
            else:  # Kill during a write.
                left = set(staging.iterdir())
                while process.poll() is None and not set(staging.iterdir()) - left:
                    pass
            process.send_signal(signal.SIGKILL)
            code = process.wait(20)
            killed += code != 0
            if code == 0:
                done.add(str(i))
            titles = {r["paper"]["metadata"]["title"] for r in self.check_corpus()}
            self.assertLessEqual(done, titles)
        self.assertGreater(killed, 0)
        # Some kills must land between the first write and the manifest.
        stored = len(list((self.root / "files").rglob("*.txt")))
        partial = len(list((self.root / ".staging").iterdir()))
        self.assertGreater(stored + partial, len(self.papers()))
        self.add("39.txt")
        self.check_corpus()


if __name__ == "__main__":
    unittest.main()
