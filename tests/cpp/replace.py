"""Replace older copies of a paper in disposable corpora. No network or user config."""

import json
import random
import signal
import subprocess
import sys
import time
import unittest
from pathlib import Path

import imports
from imports import Corpus, tree

HELPER = Path(__file__).resolve().parents[2] / "target/cpp-debug/replace-paper"
if __name__ == "__main__" and len(sys.argv) > 2 and not sys.argv[1].startswith("-"):
    imports.BINARY = Path(sys.argv.pop(1)).resolve()
    HELPER = Path(sys.argv.pop(1)).resolve()

DOI = "10.5555/River.1"


class Replacement(Corpus):
    def start(self, name, **metadata):
        return subprocess.Popen(
            [HELPER, self.root, name, json.dumps({"doi": DOI} | metadata)],
            env=self.env,
            cwd=self.home,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )

    def replace(self, name, code=0, **metadata):
        process = self.start(name, **metadata)
        out, error = process.communicate(timeout=30)
        self.assertEqual(process.returncode, code, error)
        return error.strip() if code else json.loads(out)

    def edit(self, title, change):
        path = self.root / "corpus.json"
        manifest = json.loads(path.read_text())
        for row in manifest["papers"]:
            if row["paper"]["metadata"]["title"] == title:
                change(row["paper"])
        path.write_text(json.dumps(manifest))

    def titles(self):
        return [row["paper"]["metadata"]["title"] for row in self.check_corpus()]

    def stored(self):
        return {name for name in tree(self.root) if name.startswith(("files", "text"))}

    def test_older_copies_go_and_others_stay(self):
        for name in ("old", "older", "same title", "other", "none"):
            self.add(self.file(f"{name}.txt", name))
        dois = {
            "old": DOI.upper(),
            "older": f"https://doi.org/{DOI}",
            "other": "10.5555/x",
        }
        for name, doi in dois.items():
            self.edit(name, lambda paper, doi=doi: paper["metadata"].update(doi=doi))
        ids = {
            row["paper"]["metadata"]["title"]: row["paper"]["metadata"]["id"]
            for row in self.papers()
        }
        result = self.replace(self.file("new.txt", "new"), title="same title")
        self.assertEqual(result["replaced"], [ids["old"], ids["older"]])
        self.assertEqual(result["paper"]["metadata"]["doi"], DOI)
        # A title alone does not identify a paper, so its file is never deleted.
        self.assertEqual(self.titles(), ["same title", "other", "none", "same title"])
        self.assertEqual(len(self.stored()), 2 * 4)
        self.assertEqual(self.replace("new.txt")["replaced"], [])

    def test_same_file_gains_the_doi(self):
        key = self.add(self.file("a.txt", "alpha"))["metadata"]["id"]
        self.edit("a", lambda paper: paper["metadata"].update(note="kept"))
        result = self.replace("a.txt", title="Alpha")
        self.assertEqual(result["replaced"], [])
        metadata = result["paper"]["metadata"]
        self.assertEqual((metadata["id"], metadata["doi"]), (key, DOI))
        self.assertEqual((metadata["title"], metadata["note"]), ("Alpha", "kept"))
        self.assertEqual(len(self.check_corpus()), 1)

    def test_never_deletes_outside_the_corpus(self):
        precious = self.home / "precious.txt"
        cases = {
            "path": lambda paper: paper["file"].update(path=str(precious)),
            "hash": lambda paper: paper["file"].update(hash="../../../precious"),
            "short": lambda paper: paper["file"].update(hash="ab"),
            "none": lambda paper: paper.pop("file"),
        }
        for name, change in cases.items():
            with self.subTest(name):
                precious.write_text("mine")
                key = self.add(self.file(f"{name}.txt", name))["metadata"]["id"]
                self.edit(name, lambda paper: paper["metadata"].update(doi=DOI))
                self.edit(name, change)
                result = self.replace(self.file("new.txt", "new" + name))
                self.assertIn(key, result["replaced"])
                self.assertEqual(precious.read_text(), "mine")
                self.assertEqual(self.titles(), ["new"])

    def test_linked_folder_is_left_alone(self):
        self.add(self.file("old.txt", "old"))
        self.edit("old", lambda paper: paper["metadata"].update(doi=DOI))
        shard = next((self.root / "files").iterdir())
        outside = self.home / "outside"
        shard.rename(outside)
        shard.symlink_to(outside)
        before = tree(outside)
        self.replace(self.file("new.txt", "new"))
        self.assertEqual(tree(outside), before)

    def test_file_used_by_another_record_stays(self):
        old = self.add(self.file("old.txt", "old"))
        path = self.root / "corpus.json"
        manifest = json.loads(path.read_text())
        twin = json.loads(json.dumps(manifest["papers"][0]))
        twin["paper"]["metadata"] |= {"id": "f" * 12, "title": "twin"}
        manifest["papers"][0]["paper"]["metadata"]["doi"] = DOI
        manifest["papers"].append(twin)
        path.write_text(json.dumps(manifest))
        self.replace(self.file("new.txt", "new"))
        self.assertEqual(Path(old["file"]["path"]).read_text(), "old")
        self.assertEqual(self.titles(), ["twin", "new"])

    def test_no_doi_or_failure_removes_nothing(self):
        self.add(self.file("old.txt", "old"))
        self.edit("old", lambda paper: paper["metadata"].update(doi=""))
        self.assertEqual(self.replace(self.file("a.txt", "a"), doi="")["replaced"], [])
        self.assertEqual(self.titles(), ["old", "a"])
        self.edit("old", lambda paper: paper["metadata"].update(doi=DOI))
        before = tree(self.root)
        self.assertEqual(
            self.replace(self.file("bad.pdf", "junk"), code=1), "invalid_input"
        )
        self.assertEqual(tree(self.root), before)

    def test_parallel_replacements_leave_one(self):
        names = [self.file(f"{i}.txt", f"copy {i}") for i in range(16)]
        others = [self.file(f"o{i}.txt", f"other {i}") for i in range(8)]
        running = [self.start(name) for name in names] + [self.spawn(o) for o in others]
        for process in running:
            process.communicate(timeout=60)
            self.assertEqual(process.returncode, 0)
        rows = self.check_corpus()
        self.assertEqual(len(rows), 9)
        self.assertEqual(sum(r["paper"]["metadata"]["doi"] == DOI for r in rows), 1)
        self.assertEqual(len(self.stored()), 2 * 9)

    def test_killed_replacements_keep_one_complete_copy(self):
        chance = random.Random(11)
        self.replace(self.file("first.txt", "first " * 200_000))
        started = time.monotonic()
        self.replace(self.file("timed.txt", "timed " * 200_000))
        window = 1.2 * (time.monotonic() - started)
        killed = 0
        for i in range(40):
            process = self.start(self.file(f"{i}.txt", f"{i} " * 200_000))
            time.sleep(chance.uniform(0, window))
            process.send_signal(signal.SIGKILL)
            process.communicate(timeout=20)
            killed += process.returncode != 0
            self.assertEqual(len(self.check_corpus()), 1)
        self.assertGreater(killed, 0)
        self.replace("first.txt")
        self.assertEqual(self.titles(), ["first"])


if __name__ == "__main__":
    unittest.main()
