"""Commands for stored papers, their old names, and their failures."""

import importlib
import json
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

if __name__ == "__main__" and len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    BINARY = Path(sys.argv.pop(1)).resolve()

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/dev"))
library_fixture = importlib.import_module("library_fixture")
TEXT = "River deltas and\nsediment flow.\n\fPage two: naïve  É  test. River\n"
META = {
    "title": "River {Deltas} & Co",
    "DOI": "10.1234/River",
    "creators": [{"firstName": "Ada", "lastName": "Lo"}, {"name": "Survey Group"}],
    "date": "2021-05-02",
    "publicationTitle": "J. Geo",
    "license": "cc-by",
    "isbn": "978-1-4919-0307-0",
    "arxiv_id": "2401.01234",
}
IDS = (
    "{id}",
    "paperseed:{id}",
    "{id:.6}",
    "10.1234/river",
    "https://doi.org/10.1234/RIVER",
    "arxiv:2401.01234",
    "2401.01234",
    "978-1-4919-0307-0",
    "9781491903070",
)


def pdf(pages):
    """A small text PDF with one line on each page."""
    kids = " ".join(f"{4 + 2 * i} 0 R" for i in range(len(pages)))
    objects = [
        "<< /Type /Catalog /Pages 2 0 R >>",
        f"<< /Type /Pages /Kids [{kids}] /Count {len(pages)} >>",
        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
    ]
    for i, line in enumerate(pages):
        body = f"BT /F1 12 Tf 72 720 Td ({line}) Tj ET"
        objects += [
            (
                "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources "
                f"<< /Font << /F1 3 0 R >> >> /Contents {5 + 2 * i} 0 R >>"
            ),
            f"<< /Length {len(body)} >>\nstream\n{body}\nendstream",
        ]
    data, offsets = "%PDF-1.4\n", []
    for n, content in enumerate(objects, 1):
        offsets.append(len(data))
        data += f"{n} 0 obj\n{content}\nendobj\n"
    count, table = len(objects) + 1, len(data)
    data += f"xref\n0 {count}\n0000000000 65535 f \n"
    data += "".join(f"{at:010d} 00000 n \n" for at in offsets)
    data += f"trailer << /Size {count} /Root 1 0 R >>\nstartxref\n{table}\n%%EOF"
    return data.encode()


class Papers(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.home = Path(scratch.name).resolve()
        self.root = self.home / ".local/share/paperbridge/paperseed"

    def run_cli(self, *args, code=0, stdin=None, **env):
        result = subprocess.run(
            [BINARY, *args],
            check=False,
            input=stdin,
            capture_output=True,
            text=True,
            cwd=self.home,
            env={
                "HOME": str(self.home),
                "PATH": "/usr/bin:/bin",
                "PAPERBRIDGE_ALLOW_PROVIDERS": "0",
                "PAPERBRIDGE_ALLOW_ZOTERO": "0",
            }
            | env,
            timeout=60,
        )
        self.assertEqual(result.returncode, code, result.stdout + result.stderr)
        return result

    def call(self, *args, code=0, **env):
        result = self.run_cli(*args, "--json", code=code, **env)
        self.assertEqual(result.stdout if code else result.stderr, "")
        return json.loads(result.stderr if code else result.stdout)

    def add(self, name="a.txt", text=TEXT, meta=META):
        (self.home / name).write_text(text)
        (self.home / "m.json").write_text(json.dumps(meta))
        paper = self.call("papers", "add", name, "--metadata", "m.json")
        return paper["metadata"]["id"]

    def test_from_empty_home(self):
        self.assertEqual(self.call("papers", "list")["hits"], [])
        self.assertIn("papers add FILE", self.run_cli("papers", "list").stdout)
        self.assertEqual(self.call("papers", "export")["papers"], [])
        self.assertFalse(self.root.exists())
        key = self.add()
        (hit,) = self.call("papers", "search", "sediment", "--cache", "only")["hits"]
        self.assertEqual(hit["hit_id"], f"paperseed:{key}")

    def test_search_log(self):
        key = self.add()
        log = self.home / "searches.jsonl"
        words = ["papers", "search", "sediment", "--sources", "paperseed"]
        page = self.call(*words, "--audit-jsonl", str(log), "--limit", "1")
        self.call("papers", "search", "zebra", "--cache", "only", "--audit-jsonl", log)
        first, second = map(json.loads, log.read_text().splitlines())
        self.assertGreater(first.pop("timestamp_unix_ms"), 1_700_000_000_000)
        self.assertEqual(first["hits"][0]["hit_id"], f"paperseed:{key}")
        self.assertEqual(
            first,
            {
                "schema_version": 1,
                "query": "sediment",
                "sources_requested": ["paperseed"],
                "cache_mode": "auto",
                "limit_per_source": 10,
                "offset": 0,
                "limit": 1,
                "total_count": 1,
                "returned_count": 1,
                "has_more": False,
                "diagnostics": page["diagnostics"],
                "hits": page["hits"],
            },
        )
        self.assertEqual((second["cache_mode"], second["hits"]), ("only", []))
        for bad in ("notes.txt", "none/searches.jsonl"):
            error = self.call(*words, "--audit-jsonl", bad, code=1)
            self.assertEqual(error["error"], "audit_failed")
        self.call(*words, "--log-yams", code=1)

    def test_search_log_in_yams(self):
        self.add()
        tools = self.home / "bin"
        tools.mkdir()
        script = """#!/bin/sh
            cp "$2" "$HOME/record"; echo "$2" > "$HOME/source"; shift 2
            printf "%s\\n" "$@" > "$HOME/words"
            [ -z "$PAPERBRIDGE_CORE_API_KEY" ] && [ ! -e "$HOME/broken" ]"""
        (tools / "yams").write_text(script)
        (tools / "yams").chmod(0o755)
        path = f"{tools}:/usr/bin:/bin"
        query = "sediment, 'and' $(x)"
        words = ["papers", "search", query, "--cache", "only", "--log-yams"]
        self.call(*words, PATH=path, PAPERBRIDGE_CORE_API_KEY="k")
        record = json.loads((self.home / "record").read_text())
        self.assertEqual(record["query"], query)
        said = (self.home / "words").read_text().splitlines()
        name = f"paperbridge/search-audit/{record['timestamp_unix_ms']}"
        self.assertEqual(said[:2], ["--name", name + "-sediment-and-x.jsonl"])
        self.assertIn("query=sediment 'and' $(x)", said)
        self.assertIn("paperbridge,search-audit", said)
        self.assertIn("application/x-ndjson", said)
        # The copy for yams is not left behind.
        self.assertFalse(Path((self.home / "source").read_text().strip()).exists())
        (self.home / "broken").touch()
        error = self.call(*words, PATH=path, code=1)
        self.assertEqual(error["error"], "yams_unavailable")
        self.assertEqual(error["try"], ["yams doctor"])

    def test_search_describes_each_paper(self):
        abstract = "<h4>Aim</h4>Mean flow\n  was p < 0.05\u00e9 in   spring."
        extra = {
            "abstract_note": abstract,
            "venue": "J" * 130,
            "url": "https://x.org/a",
        }
        names = {"authors": ["Ada Lo", "Bo Li", "Cy Po", "Di Ru"]}
        self.add(meta=META | extra | names | {"creators": []})
        self.add(
            "b.txt", "Other sediment text.", {"title": "Bare sediment \x1b[31mnote"}
        )
        stored = ("papers", "search", "sediment", "--cache", "only")
        for words in (stored, (*stored[:3], "--sources", "paperseed")):
            rich, bare = sorted(self.call(*words)["hits"], key=len, reverse=True)
            self.assertEqual(rich["venue"], "J" * 119 + "\u2026")
            self.assertEqual(rich["truncation"], {"title": False, "authors": True})
            self.assertEqual(rich["authors"], names["authors"][:3])
            self.assertFalse({"abstract", "url"} & rich.keys())
            self.assertFalse({"abstract", "venue", "year", "truncation"} & bare.keys())
            page = self.call(*words, "--detail", "full")
            self.assertEqual(page["detail"], "full")
            full = next(hit for hit in page["hits"] if hit["hit_id"] == rich["hit_id"])
            self.assertEqual(
                full["abstract"], "Aim Mean flow was p < 0.05\u00e9 in spring."
            )
            self.assertEqual(
                (full["venue"], full["url"]), ("J" * 130, "https://x.org/a")
            )
            self.assertEqual(full["authors"], names["authors"])
        for limit, shown in (
            ("26", "Aim Mean flow was p < 0.05"),
            ("27", "Aim Mean flow was p < 0.05\u00e9"),
        ):
            page = self.call(*stored, "--detail", "full", "--abstract-max-chars", limit)
            self.assertIn(shown, [hit.get("abstract") for hit in page["hits"]])
        lines = self.run_cli(*stored).stdout.splitlines()
        self.assertIn(
            "    Ada Lo; Bo Li; Cy Po et al. | 2021 | " + "J" * 119 + "\u2026", lines
        )
        self.assertEqual(len(lines), 3)
        self.assertNotIn("\x1b", "".join(lines))
        self.assertIn(
            "    Aim Mean flow", self.run_cli(*stored, "--detail", "full").stdout
        )

    def test_metadata_and_every_id(self):
        key = self.add()
        (hit,) = self.call("papers", "list")["hits"]
        self.assertEqual(hit["authors"], ["Ada Lo", "Survey Group"])
        self.assertEqual((hit["year"], hit["venue"]), (2021, "J. Geo"))
        self.assertTrue(Path(hit["path"]).is_file())
        for form in IDS:
            one = form.format(id=key)
            with self.subTest(one):
                opened = self.call("papers", "open", one)
                by_hit = one.startswith("paperseed:")
                self.assertEqual(
                    opened["resolved"],
                    {"paper_id": key} | ({"hit_id": one} if by_hit else {}),
                )
                self.assertEqual(
                    self.call("papers", "quote", one, "sediment")["total_matches"], 1
                )
                shared = self.call("papers", "share", one, "--check")
                self.assertEqual(shared["paper_id"], key)
                self.assertEqual(len(self.call("papers", "export", one)["papers"]), 1)
        self.assertEqual(self.call("papers", "remove", "9781491903070")["removed"], key)

    def test_short_ids_must_be_unique(self):
        self.root.mkdir(parents=True)
        rows = [
            {"paper": {"metadata": {"id": f"abcd0000000{i}", "title": f"T{i}"}}}
            for i in (1, 2)
        ]
        (self.root / "corpus.json").write_text(json.dumps({"papers": rows}))
        error = self.call("papers", "open", "abcd", code=1)
        self.assertEqual(error["error"], "ambiguous_id")
        self.assertEqual(self.call("papers", "remove", "abcd", code=1), error)
        self.assertEqual(self.call("papers", "list")["total_count"], 2)

    def test_quotes(self):
        self.add()

        def quote(*args, code=0):
            return self.call("papers", "quote", "10.1234/river", *args, code=code)

        found = quote("RIVER")
        self.assertEqual([s["page"] for s in found["snippets"]], [1, 2])
        self.assertEqual(found["page_anchor_kind"], "fulltext_form_feed")
        (wrapped,) = quote("deltas and sediment")["snippets"]
        self.assertEqual(wrapped["matched_text"], "deltas and\nsediment")
        self.assertEqual(wrapped["page_char_offset"], 6)
        (accent,) = quote("NAÏVE é test", "--context-chars", "0")["snippets"]
        self.assertEqual(accent["snippet"], "naïve  É  test")
        self.assertEqual(quote("river", "--case-sensitive")["total_matches"], 0)
        limited = quote("river", "--max-snippets", "1")
        self.assertEqual(
            (limited["total_matches"], limited["returned_matches"]), (2, 1)
        )
        self.assertEqual(quote("river", "--page", "2")["total_matches"], 1)
        (page,) = quote("--page", "2")["snippets"]
        self.assertTrue(page["snippet"].startswith("Page two"))
        self.assertEqual(quote("absent")["snippets"], [])
        for page in ("0", "3"):
            self.assertEqual(quote("--page", page, code=1)["error"], "page_not_found")
        self.assertEqual(quote(code=2)["error"], "usage")

    def test_long_text_is_quoted_in_full(self):
        self.add(text="word " * 20000 + "\fé needle", meta={"title": "Long"})
        (hit,) = self.call("papers", "list")["hits"]
        (found,) = self.call("papers", "quote", hit["hit_id"], "needle")["snippets"]
        self.assertEqual(found["page"], 2)

    def test_pdf_pages(self):
        (self.home / "a.pdf").write_bytes(pdf(["Alpha river.", "", "Beta River."]))
        poppler = shutil.which("pdftotext")
        for tool in ({}, {"PAPERBRIDGE_PDFTOTEXT": poppler} if poppler else {}):
            with self.subTest(tool=tool):
                key = self.call("papers", "add", "a.pdf", **tool)["metadata"]["id"]
                found = self.call("papers", "quote", key, "river")
                self.assertEqual([s["page"] for s in found["snippets"]], [1, 3])
                self.assertEqual(found["total_pages"], 3)
                (page,) = self.call("papers", "quote", key, "--page", "3")["snippets"]
                self.assertEqual(page["snippet"], "Beta River.")
                (chunk,) = self.call("library", "read", key)["vox"]["chunks"]
                self.assertEqual(chunk, "Alpha river. Beta River.")
                self.call("papers", "remove", key)

    def test_status(self):
        status = self.call("status")
        self.assertEqual(status["network"], "local_only")
        off = {name for name, p in status["permissions"].items() if not p["allowed"]}
        self.assertEqual(off, {"providers", "library", "changes", "browser"})
        self.assertNotIn("damaged_records", status["paperseed"])
        on = self.call("status", PAPERBRIDGE_ALLOW_PROVIDERS="1")
        self.assertEqual(on["network"], "allowed")
        self.assertTrue(on["permissions"]["providers"]["allowed"])
        text = self.run_cli("status").stdout
        self.assertIn("External sources: off. Set allow_providers = true", text)

    def test_damaged_records_are_skipped_and_kept(self):
        key = self.add()
        path = self.root / "corpus.json"
        (good,) = json.loads(path.read_text())["papers"]
        other = {"id": "a" * 12, "title": "Bad"}
        damaged = [
            3,
            {},
            {"paper": {}},
            {"paper": {"metadata": {**other, "id": 5}}},
            {"paper": {"metadata": {**other, "id": "short"}}},
            {"paper": {"metadata": {"id": other["id"]}}},
            {"paper": {"metadata": {**other, "title": 7}}},
            {"paper": {"metadata": {**other, "doi": 7}}},
            {"paper": {"metadata": other, "file": 3}},
            {"paper": {"metadata": other, "file": {"hash": 7}}},
        ]
        text = json.dumps({"papers": [*damaged, good]})
        path.write_text(text)
        count = len(damaged)
        page = self.call("papers", "list")
        self.assertEqual((page["damaged_records"], page["total_count"]), (count, 1))
        paperseed = self.call("papers", "status")
        self.assertEqual(
            (paperseed["damaged_records"], paperseed["papers"]), (count, 1)
        )
        self.assertIn(
            "Skipped 10 damaged records", self.run_cli("papers", "list").stderr
        )
        self.assertEqual(self.call("papers", "export")["papers"], [good])
        found = self.call("papers", "search", "River", "--cache", "only")
        self.assertEqual(found["total_count"], 1)
        for name in (key, key[:6], "10.1234/river"):
            self.assertEqual(
                self.call("papers", "open", name)["metadata"]["paper_id"], key
            )
            self.assertTrue(self.call("papers", "quote", name, "river")["snippets"])
        self.call("papers", "reindex")
        self.assertEqual(path.read_text(), text)
        # Changes to other papers keep every damaged record as it was.
        self.add("b.txt", "Dunes.", {"title": "Dunes"})
        self.assertEqual(json.loads(path.read_text())["papers"][:count], damaged)
        # A damaged record can still name a file, so removing its twin keeps the file.
        twin = {
            "paper": {
                "metadata": {**good["paper"]["metadata"], "title": 7},
                "file": good["paper"]["file"],
            }
        }
        path.write_text(json.dumps({"papers": [*damaged, twin, good]}))
        self.call("papers", "remove", key)
        self.assertEqual(json.loads(path.read_text())["papers"], [*damaged, twin])
        self.assertTrue(Path(good["paper"]["file"]["path"]).exists())

    def test_export(self):
        self.add()
        self.add("b.txt", "Dunes.", {"title": "Dunes"})
        one = self.run_cli("papers", "export", "10.1234/river").stdout
        self.assertTrue(one.startswith("@article{101234"), one)
        for line in (
            r"  title = {{River \{Deltas\} \& Co}},",
            "  author = {Ada Lo and Survey Group},",
            "  journal = {J. Geo},",
        ):
            self.assertIn(line, one.splitlines())
        self.assertEqual(self.run_cli("papers", "export").stdout.count("@article"), 2)
        self.assertEqual(len(self.call("papers", "export")["papers"]), 2)
        error = self.call("papers", "export", "10.9/unknown", code=1)
        self.assertEqual(error["error"], "not_found")

    def test_share(self):
        key = self.add()
        private = self.add("b.txt", "Dunes.", {"title": "Dunes"})
        manifest = self.root / f"seeds/{key}.json"
        self.assertTrue(self.call("papers", "share", key, "--check")["allowed"])
        self.assertFalse(manifest.exists())
        shared = self.call("papers", "share", key)
        self.assertEqual(json.loads(manifest.read_text()), shared)
        self.assertEqual(shared["license"], "cc-by")
        for flags in ([], ["--check"]):
            error = self.call("papers", "share", private, *flags, code=1)
            self.assertEqual(error["error"], "not_shareable")
        Path(shared["path"]).write_text("changed")
        self.assertEqual(
            self.call("papers", "share", key, code=1)["error"], "invalid_corpus"
        )

    def test_remove_deletes_only_its_own_files(self):
        key = self.add()
        kept = self.add("b.txt", "Dunes.", {"title": "Dunes"})
        self.call("papers", "share", key)
        # A copied corpus still names the files of the original.
        outside = self.home / "original.txt"
        outside.write_text(TEXT)
        manifest = self.root / "corpus.json"
        data = json.loads(manifest.read_text())
        data["papers"][0]["paper"]["file"]["path"] = str(outside)
        manifest.write_text(json.dumps(data))
        self.assertEqual(self.call("papers", "remove", "10.1234/river")["removed"], key)
        self.assertEqual(outside.read_text(), TEXT)
        self.assertEqual((self.home / "a.txt").read_text(), TEXT)
        left = [p for p in self.root.rglob("*") if p.is_file() and key in p.name]
        self.assertEqual(left, [])
        (hit,) = self.call("papers", "list")["hits"]
        self.assertEqual(hit["hit_id"], f"paperseed:{kept}")
        self.assertEqual(
            self.call("papers", "search", "sediment", "--cache", "only")["hits"], []
        )
        self.assertEqual(
            self.call("papers", "remove", key, code=1)["error"], "not_found"
        )

    def test_linked_seed_folder_is_left_alone(self):
        key = self.add()
        elsewhere = self.home / "elsewhere"
        elsewhere.mkdir()
        victim = elsewhere / f"{key}.json"
        victim.write_text("keep")
        (self.root / "seeds").symlink_to(elsewhere)
        self.call("papers", "share", key, code=1)
        self.call("papers", "remove", key)
        self.assertEqual(victim.read_text(), "keep")

    def test_damaged_index_does_not_fail_an_import(self):
        self.root.mkdir(parents=True)
        (self.root / "paperbridge-fts.sqlite3").write_bytes(b"not a database" * 100)
        (self.home / "a.txt").write_text(TEXT)
        paper = self.call("papers", "add", "a.txt")
        self.assertIs(paper["indexed"], False)
        self.assertEqual(self.call("papers", "list")["total_count"], 1)

    def test_old_names(self):
        key = self.add()
        same = [
            (["paperseed", "corpus", "list"], ["papers", "list"]),
            (["paperseed", "corpus", "show", key], ["papers", "open", key]),
            (["paperseed", "corpus", "export"], ["papers", "export"]),
            (["paperseed", "seed", "create", key], ["papers", "share", key]),
            (
                ["paperseed", "seed", "check", key],
                ["papers", "share", key, "--check"],
            ),
            (
                ["paperseed", "corpus", "query", "-q", "river"],
                ["papers", "search", "river", "--cache", "only"],
            ),
            (
                ["papers", "query", "--key", key, "--snippet", "river"],
                ["papers", "quote", key, "river"],
            ),
            (
                ["papers", "query", "--key", key, "--selector", "metadata.title"],
                ["papers", "open", key, "--selector", "metadata.title"],
            ),
            (
                ["papers", "structure", "--key", key],
                ["papers", "open", key, "--want", "structure"],
            ),
        ]
        for old, new in same:
            with self.subTest(old):
                self.assertEqual(self.call(*old), self.call(*new))
                self.assertIn(f"is now {new[0]} {new[1]}", self.run_cli(*old).stderr)
                # --json can come first or between the words.
                early = self.run_cli("--json", *old).stdout
                between = self.run_cli(old[0], "--json", *old[1:]).stdout
                self.assertEqual(early, between)
        self.assertEqual(
            self.call("paperseed", "corpus", "remove", key)["removed"], key
        )

    def test_usage_errors_name_the_help(self):
        for args, hint in (
            (["paperz"], "paperbridge --help"),
            (["papers", "opne", "x"], "paperbridge papers --help"),
            (["papers", "open"], "paperbridge papers open --help"),
            (["papers", "open", "nonsense"], "paperbridge papers open --help"),
            (
                ["papers", "search", "x", "--sources", "bad"],
                "paperbridge papers search --help",
            ),
            (["library", "read"], "paperbridge library read --help"),
        ):
            with self.subTest(args):
                error = self.call(*args, code=2)
                self.assertEqual((error["error"], error["try"]), ("usage", [hint]))
                self.assertIn(hint, self.run_cli(*args, code=2).stderr)
                self.run_cli(*hint.split()[1:])

    def test_network_needs_permission(self):
        library = ("item", "delete", "ABCD2345", "--version", "1")
        for args, code in (
            (["papers", "refs", "10.1234/river"], "provider_disabled"),
            (["library", "search", "river"], "library_disabled"),
            (["library", "collections"], "library_disabled"),
            (["library", "read", "ABCD2345"], "library_disabled"),
            (library, "library_disabled"),
            (["item", "update", "ABCD2345", "--title", "T"], "library_disabled"),
            (["collection", "create", "River"], "library_disabled"),
            (["papers", "fetch", "10.1234/river"], None),
        ):
            with self.subTest(args):
                error = self.call(*args, code=1) if code else None
                if code:
                    self.assertEqual(error["error"], code)
                else:
                    self.run_cli(*args, code=1)

    def test_access_opens_the_link(self):
        program = self.home / "browser"
        program.write_text(f'#!/bin/sh\nprintf "%s\\n" "$@" > "{self.home}/opened"\n')
        program.chmod(0o755)
        url = "https://example.org/a?b='c'&d=$(x)"
        self.call("papers", "access", url)
        self.assertFalse((self.home / "opened").exists())
        result = self.call("papers", "access", url, "--browser", str(program))
        self.assertTrue(result["opened"])
        opened = (self.home / "opened").read_text()
        self.assertEqual(opened, result["selected_url"] + "\n")
        for bad in ("/nonexistent", "/usr/bin/false"):
            self.call("papers", "access", url, "--browser", bad, code=1)
        self.call("papers", "access", "file:///etc/hosts", "--open", code=1)

    def test_library(self):
        with library_fixture.library() as api:
            env = {
                "PAPERBRIDGE_ALLOW_ZOTERO": "1",
                "PAPERBRIDGE_USER_ID": "123",
                "PAPERBRIDGE_LOOPBACK_FIXTURE_KEY": "fixture",
                "PAPERBRIDGE_CLOUD_API_BASE": api.base,
            }
            self.call("status", **env)
            self.assertEqual(api.calls, [])
            library = self.call("status", "--online", **env)["permissions"]["library"]
            self.assertEqual(
                library, {"allowed": True, "mode": "cloud", "answers": True}
            )
            closed = env | {"PAPERBRIDGE_CLOUD_API_BASE": "http://127.0.0.1:1"}
            library = self.call("status", "--online", **closed)["permissions"][
                "library"
            ]
            self.assertFalse(library["answers"])
            self.assertIn(
                "Zotero library: on, but: " + library["problem"],
                self.run_cli("status", "--online", **closed).stdout,
            )
            page = self.call("library", "search", "river", "--limit", "1", **env)
            self.assertEqual([h["key"] for h in page["hits"]], ["ABCD2345"])
            self.assertEqual(page["next_offset"], 1)
            old = self.call("library", "query", "-q", "river", "--limit", "1", **env)
            self.assertEqual(old, page)
            self.assertEqual(
                self.call("library", "collections", **env)["hits"][0]["key"], "COLL2345"
            )
            one = self.call("library", "read", "ABCD2345", **env)
            found = self.call("library", "read", "--query", "river", **env)
            self.assertEqual(found["prepared"], one)
            old = self.call("library", "read-search", "-q", "river", **env)
            self.assertEqual(old, found)
            text = self.call("papers", "open", "ABCD2345", "--want", "fulltext", **env)[
                "fulltext"
            ]["content"]
            quoted = self.call("papers", "quote", "ABCD2345", text[:4], **env)
            self.assertEqual(quoted["snippets"][0]["matched_text"], text[:4])

    def test_validate_item(self):
        good = ("item", "validate", "--type", "journalArticle", "--title", "River")
        self.assertTrue(self.call(*good)["valid"])
        (self.home / "i.json").write_text('{"item_type":"book","title":"File"}')
        self.assertTrue(self.call("item", "validate", "--file", "i.json")["valid"])
        self.run_cli("item", "validate", "--file", "missing.json", code=1)
        self.run_cli("item", "validate", "--title", "No type", code=1)
        self.run_cli(
            "item", "validate", "--file", "-", stdin='{"item_type":"book","title":"T"}'
        )

    def test_guide(self):
        guide = self.run_cli("skill").stdout
        self.assertEqual(guide, (ROOT / "docs/skill.md").read_text())
        lines = [ln for ln in guide.splitlines() if ln.startswith("paperbridge ")]
        self.assertGreater(len(lines), 30)
        for line in lines:
            with self.subTest(line):
                words = shlex.split(line)[1:]
                path = words[: 1 if words[0] in ("serve", "status") else 2]
                known = self.run_cli(*path, "--help").stdout
                for word in words:
                    if word.startswith("--"):
                        self.assertIn(word + " ", known)


if __name__ == "__main__":
    unittest.main(verbosity=2 if os.environ.get("VERBOSE") else 1)
