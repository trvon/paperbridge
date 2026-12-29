"""Offline search through the public CLI, with no user config or network providers."""

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BINARY = Path(__file__).resolve().parents[2] / "target/cpp-debug/paperbridge-cpp"
if __name__ == "__main__" and len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    BINARY = Path(sys.argv.pop(1)).resolve()
FIXTURE = Path(__file__).resolve().parents[1] / "fixtures/research-contract.json"


def record(key, title, doi=None):
    metadata = {"id": key, "title": title, "doi": doi, "authors": []}
    return {"paper": {"metadata": metadata, "file": {"mime": "text/plain"}}}


class Discovery(unittest.TestCase):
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
        self.root = self.home / "cache"

    def store(self, rows):
        self.root.mkdir(exist_ok=True)
        (self.root / "corpus.json").write_text(json.dumps({"papers": rows}))

    def run_cli(self, *args):
        return subprocess.run(
            [BINARY, "--json", "papers", *args],
            env=self.env,
            cwd=self.home,
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )

    def search(self, query, *args):
        result = self.run_cli(
            "search", query, "--cache", "only", "--corpus", self.root, *args
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, "")
        return json.loads(result.stdout)

    def text_record(self, key, title, body):
        row = record(key, title)
        digest = key.ljust(64, "a")
        path = self.root / "text" / key[:2] / f"{digest}.txt"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(body, encoding="utf-8")
        row["paper"]["file"]["hash"] = digest
        return {**row, "full_text_path": str(path)}

    def rebuild(self, code=0):
        result = subprocess.run(
            [BINARY, "--json", "paperseed", "corpus", "reindex", "--corpus", self.root],
            cwd=self.home,
            env=self.env,
            check=False,
            capture_output=True,
            text=True,
            timeout=10,
        )
        self.assertEqual(result.returncode, code, result.stderr)
        self.assertEqual(result.stdout if code else result.stderr, "")
        return json.loads(result.stderr if code else result.stdout)

    def test_explicit_index_body_hit_and_open(self):
        row = self.text_record("000000000001", "Wetlands", "Café kingfisher nesting.")
        self.store([row, record("000000000002", "Kingfisher")])
        rust = self.root / "corpus.idx.bin"
        rust.write_bytes(b"original")
        before = set(self.root.iterdir())
        self.assertEqual(self.search("kingfisher")["total_count"], 1)
        self.assertEqual(set(self.root.iterdir()), before)
        self.assertEqual(self.rebuild()["index_docs"], 1)
        self.assertEqual(rust.read_bytes(), b"original")
        title, body = self.search("kingfisher")["hits"]
        self.assertEqual(title["title"], "Kingfisher")
        self.assertEqual(body["match"], {"kind": "weak", "score": 0.20000000298023224})
        opened = self.run_cli(
            "open",
            "--hit-id",
            body["hit_id"],
            "--corpus",
            self.root,
            "--want",
            "fulltext",
        )
        self.assertEqual(opened.returncode, 0, opened.stderr)
        self.assertEqual(
            json.loads(opened.stdout)["fulltext"]["content"], "Café kingfisher nesting."
        )
        self.assertEqual(self.search('"kingfisher"')["total_count"], 2)

    def test_phrase_inside_a_paper_beats_part_of_a_title(self):
        text = "We saw a kingfisher in the reeds."
        self.store(
            [
                record("000000000002", "The kingfisher"),
                self.text_record("000000000001", "Wetlands", text),
                record("000000000003", "In the reeds: a kingfisher"),
            ]
        )
        self.rebuild()
        titles = [h["title"] for h in self.search("kingfisher in the reeds")["hits"]]
        self.assertEqual(
            titles, ["In the reeds: a kingfisher", "Wetlands", "The kingfisher"]
        )

    def test_compact_hits_bound_metadata(self):
        row = record("000000000001", "River " + "é" * 300)
        row["paper"]["metadata"].update(
            authors=["Ana", "é" * 90, "Bo", "Cy"], year=2021
        )
        plain = record("000000000002", "River")
        plain["paper"]["metadata"].update(authors="unexpected", year=None)
        self.store([row, plain])
        short, hit = self.search("river")["hits"]
        self.assertEqual((len(hit["title"]), hit["title"][-1]), (240, "…"))
        self.assertEqual([len(a) for a in hit["authors"]], [3, 80, 2])
        self.assertEqual(hit["truncation"], {"title": True, "authors": True})
        self.assertEqual(hit["year"], "2021")
        self.assertFalse({"authors", "year", "truncation"} & short.keys())

    def test_failed_rebuild_preserves_previous_index(self):
        row = self.text_record("000000000001", "Wetlands", "Kingfisher nesting.")
        self.store([row])
        self.rebuild()
        missing = self.text_record("000000000002", "Coast", "Seabird colony.")
        missing["full_text_path"] = str(self.root / "missing.txt")
        missing["paper"]["file"]["hash"] = "000000000002" + "b" * 52
        replacement = self.text_record("000000000003", "Forest", "Woodpecker nesting.")
        self.store([replacement, missing])
        self.rebuild(code=1)
        self.store([row])
        self.assertEqual(self.search("kingfisher")["total_count"], 1)

    def test_old_index_cannot_resurrect_removed_or_changed_records(self):
        row = self.text_record("000000000001", "Wetlands", "Kingfisher nesting.")
        self.store([row])
        self.rebuild()
        self.store([])
        self.assertEqual(self.search("kingfisher")["hits"], [])
        row["paper"]["file"]["hash"] = "000000000001" + "b" * 52
        self.store([row])
        self.assertEqual(self.search("kingfisher")["hits"], [])
        self.store([])
        self.assertEqual(self.rebuild()["index_docs"], 0)

    def test_empty_home_reports_successful_empty_source_without_writes(self):
        result = self.run_cli("search", "ecology", "--cache", "only")
        self.assertEqual(result.returncode, 0, result.stderr)
        page = json.loads(result.stdout)
        self.assertEqual(page["hits"], [])
        self.assertEqual(page["total_count"], 0)
        self.assertEqual(page["limit"], 10)
        self.assertFalse(page["has_more"])
        self.assertEqual(page["diagnostics"]["sources_ok"], ["paperseed"])
        self.assertEqual(list(self.home.iterdir()), [])

    def test_reference_identity_opens_in_a_new_process(self):
        expected = json.loads(FIXTURE.read_text())["cli"]["search"]["hits"][0]
        self.store([record(expected["ids"]["paper_id"], expected["title"])])
        page = self.search("ecology", "--limit", "1")
        self.assertEqual(len(page["hits"]), 1)
        hit = page["hits"][0]
        for field in ("hit_id", "ids", "title", "source"):
            self.assertEqual(hit[field], expected[field])
        self.assertTrue(hit["access"]["cached"])
        self.assertFalse(hit["access"]["full_text"])
        self.assertIn("open_paper", hit["next"])
        opened = self.run_cli("open", "--hit-id", hit["hit_id"], "--corpus", self.root)
        self.assertEqual(opened.returncode, 0, opened.stderr)
        self.assertEqual(json.loads(opened.stdout)["metadata"]["title"], hit["title"])

    def test_rank_and_deduplicate_before_paging(self):
        rows = [
            record("000000000003", "River ecology surveys", "10.5555/RIVER"),
            record("000000000001", "River ecology", "10.5555/river"),
            record("000000000004", "Analysis of river ecology"),
            record("000000000002", "Geology"),
        ]
        self.store(rows)
        first = self.search("RIVER ecology", "--limit", "1")
        self.assertEqual(first["total_count"], 2)
        self.assertTrue(first["has_more"])
        self.assertEqual(first["next_offset"], 1)
        self.assertEqual(first["hits"][0]["hit_id"], "paperseed:000000000001")
        self.store(rows[::-1])
        self.assertEqual(first, self.search("RIVER ecology", "--limit", "1"))
        last = self.search("RIVER ecology", "--limit", "1", "--offset", "1")
        self.assertEqual(last["hits"][0]["hit_id"], "paperseed:000000000004")
        self.assertFalse(last["has_more"])
        self.assertNotIn("next_offset", last)
        self.assertEqual(self.search("unrelated")["hits"], [])

    def test_page_bounds_and_scope(self):
        self.store([record(f"{i:012x}", "Ecology") for i in range(55)])
        page = self.search("ecology", "--limit", "50", "--per-source", "55")
        self.assertEqual(len(page["hits"]), 50)
        self.assertEqual(len({hit["hit_id"] for hit in page["hits"]}), 50)
        for option, value in [
            ("--limit", "0"),
            ("--limit", "51"),
            ("--sources", "openalex"),
        ]:
            result = self.run_cli("search", "ecology", "--cache", "only", option, value)
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(result.stdout, "")

    def test_malformed_id_is_not_a_cache_miss(self):
        result = self.run_cli("open", "--hit-id", "paperseed:sample")
        self.assertEqual(result.returncode, 1)
        self.assertEqual(json.loads(result.stderr)["error"], "invalid_input")

    def test_unicode_and_doi_lookup(self):
        self.store([record("000000000005", "Café ecology", "10.5555/CAFE")])
        for query in ["CAFE\u0301", "https://doi.org/10.5555/cafe"]:
            hit = self.search(query)["hits"][0]
            self.assertEqual(hit["hit_id"], "paperseed:000000000005")
            self.assertEqual(hit["ids"]["doi"], "10.5555/cafe")

    def test_corrupt_source_is_not_an_empty_success(self):
        self.root.mkdir()
        (self.root / "corpus.json").write_text("not json")
        result = self.run_cli(
            "search", "ecology", "--cache", "only", "--corpus", self.root
        )
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(result.stdout, "")
        self.assertEqual(json.loads(result.stderr)["error"], "invalid_corpus")


if __name__ == "__main__":
    unittest.main()
