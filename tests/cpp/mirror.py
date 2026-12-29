"""Searches that store open-access PDFs, and stored papers that go to YAMS."""

import importlib
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import unquote, urlsplit

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/dev"))
ref = importlib.import_module("reference_contract")
BINARY = ROOT / "target/cpp-debug/paperbridge-cpp"
if __name__ == "__main__" and len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    BINARY = Path(sys.argv.pop(1)).resolve()
PDF = (ROOT / "tests/fixtures/pdf/arxiv_1408_5939_planar_subgraphs.pdf").read_bytes()
NAMES = ("direct", "unpaywall", "openalex", "closed", "page", "moved", "link")


def work(name):
    return {
        "paperId": name,
        "title": f"River {name}",
        "authors": [{"name": "Ada Moss"}],
        "year": 2020,
        "venue": "Field",
        "externalIds": {"DOI": f"10.1234/{name}"},
    }


class Mirror(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.home = Path(temp.name).resolve()
        self.env = ref.sandbox(self.home)
        self.calls = []
        rows = {name: work(name) for name in NAMES}
        for name in ("direct", "page", "moved"):
            rows[name]["openAccessPdf"] = {"url": f"https://files.test/{name}.pdf"}
        rows["link"] = {**rows["link"], "externalIds": {}}
        rows["link"]["openAccessPdf"] = {"url": "https://files.test/link.pdf"}
        self.rows = list(rows.values())
        fixture = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def do_GET(self):
                path = unquote(urlsplit(self.path).path)
                fixture.calls.append(path)
                status, body, where = fixture.answer(path)
                self.send_response(status)
                if where:
                    self.send_header("Location", where)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

        api = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=api.serve_forever, args=(0.02,), daemon=True).start()
        self.addCleanup(api.server_close)
        self.addCleanup(api.shutdown)
        self.env.update(
            PAPERBRIDGE_ALLOW_PROVIDERS="1",
            PAPERBRIDGE_PROVIDER_FIXTURE_PORT=str(api.server_port),
            PAPERBRIDGE_FIXTURE_SEMANTIC_SCHOLAR_API_KEY="fixture-key",
            PAPERBRIDGE_FIXTURE_UNPAYWALL_EMAIL="someone@example.org",
        )

    def answer(self, path):
        def reply(value):
            return 200, json.dumps(value).encode(), None

        name = path.rsplit("/", 1)[-1]
        doi = f"10.1234/{name}"
        if path.startswith("/semantic_scholar"):
            return reply({"data": self.rows})
        if path.startswith("/unpaywall"):
            place = {"url_for_pdf": "http://files.test/up.pdf", "license": "cc-by"}
            found = place if name == "unpaywall" else None
            return reply({"doi": doi, "best_oa_location": found, "oa_locations": []})
        if path.startswith("/openalex"):
            found = {"pdf_url": "https://files.test/oa.pdf", "license": None}
            return reply(
                {"doi": doi, "best_oa_location": found if name == "openalex" else None}
            )
        if path == "/open_access/files.test/page.pdf":
            return 200, b"<html>" + b"x" * 9000, None
        if path == "/open_access/files.test/moved.pdf":
            return 302, b"", "/open_access/files.test/new-moved.pdf"
        if path.startswith("/open_access/files.test/"):
            # Different bytes, so that every paper gets its own ID.
            return 200, PDF + b"\n%" + name.encode() + b"\n%%EOF\n", None
        return 404, b"{}", None

    def search(self, *args, on="1"):
        env = {**self.env, "PAPERBRIDGE_PAPERSEED_AUTO_DOWNLOAD": on}
        words = ["papers", "search", "river", "--sources", "semantic_scholar"]
        done = subprocess.run(
            [BINARY, *words, "--json", *args],
            capture_output=True,
            text=True,
            env=env,
            timeout=120,
            check=True,
        )
        return json.loads(done.stdout), done.stderr

    def stored(self):
        file = self.home / "corpus/corpus.json"
        if not file.exists():
            return {}
        rows = json.loads(file.read_text())["papers"]
        return {row["paper"]["metadata"]["title"][6:]: row for row in rows}

    def test_search_stores(self):
        page, notes = self.search(on="0")
        self.assertEqual(len(page["hits"]), len(NAMES), page["diagnostics"])
        self.assertFalse(self.stored())
        self.assertEqual(len(self.calls), 1)
        shown, notes = self.search("--audit-jsonl", str(self.home / "log.jsonl"))
        self.assertEqual(shown, page)
        self.assertNotIn("pdf_url", (self.home / "log.jsonl").read_text())
        self.assertNotIn("pdf_url", json.dumps(shown))
        rows = self.stored()
        self.assertEqual(
            set(rows), {"direct", "unpaywall", "openalex", "moved", "link"}
        )
        self.assertEqual(notes.count("Stored paperseed:"), 5)
        meta = {name: row["paper"]["metadata"] for name, row in rows.items()}
        self.assertEqual(meta["unpaywall"]["license"], "cc-by")
        self.assertEqual(meta["direct"]["license"], "unknown")
        self.assertEqual(meta["direct"]["doi"], "10.1234/direct")
        self.assertEqual(meta["direct"]["authors"], ["Ada Moss"])
        self.assertEqual(meta["direct"]["year"], 2020)
        self.assertEqual(meta["direct"]["source_url"], "https://files.test/direct.pdf")
        self.assertTrue(rows["direct"]["full_text_path"])
        # What is stored is not fetched again.
        self.calls.clear()
        page, notes = self.search()
        cached = [h for h in page["hits"] if h["access"]["cached"]]
        self.assertGreaterEqual(len(cached), 4)
        stored = ("direct", "up", "oa", "new-moved", "link")
        files = {f"/open_access/files.test/{name}.pdf" for name in stored}
        self.assertFalse(files & set(self.calls))

    def test_server_stores_afterwards(self):
        self.rows = self.rows[:3]
        self.env["PAPERBRIDGE_PAPERSEED_AUTO_DOWNLOAD"] = "1"
        with ref.server(BINARY, "core", self.home, self.env) as rpc:
            rpc(
                "initialize",
                protocolVersion="2025-06-18",
                capabilities={},
                clientInfo={"name": "test", "version": "1"},
            )
            rpc("notifications/initialized")
            args = {"query": "river", "sources": ["semantic_scholar"]}
            page = ref.tool_result(rpc, "search_papers", **args)
            self.assertEqual(len(page["hits"]), 3)
            end = time.monotonic() + 20
            # Requests go on while papers are being stored.
            while len(self.stored()) < 3 and time.monotonic() < end:
                ref.tool_result(rpc, "search_papers", query="river", cache="only")
                for row in self.stored().values():
                    hit = "paperseed:" + row["paper"]["metadata"]["id"]
                    ref.tool_result(rpc, "open_paper", hit_id=hit)
            self.assertEqual(len(self.stored()), 3)

    @unittest.skipIf(os.name == "nt", "the stand-in yams is a shell script")
    def test_yams_copy(self):
        tools = self.home / "bin"
        tools.mkdir()
        (tools / "yams").write_text(
            "#!/bin/sh\n[ -e '{0}/broken' ] && exit 1\n"
            'for a in "$@"; do echo "$a" >> \'{0}/words\'; done\n'
            'echo \'{{"hash":"{1}"}}\'\n'.format(self.home, "e" * 64)
        )
        (tools / "yams").chmod(0o755)
        env = {
            **self.env,
            "PATH": f"{tools}:{os.defpath}",
            "PAPERBRIDGE_PAPERSEED_YAMS_ENABLED": "1",
        }
        meta = {"doi": "10.1234/x", "authors": ["Moss, Ada", "Lee"], "year": 2020}
        (self.home / "m.json").write_text(json.dumps(meta))

        def add(name, text, **more):
            (self.home / name).write_text(text)
            words = ["papers", "add", str(self.home / name), "--title", "River, one"]
            done = subprocess.run(
                [BINARY, *words, "--metadata", str(self.home / "m.json"), "--json"],
                capture_output=True,
                text=True,
                env={**env, **more},
                timeout=60,
                check=True,
            )
            paper = json.loads(done.stdout)
            rows = json.loads((self.home / "corpus/corpus.json").read_text())["papers"]
            return paper, rows[-1]

        paper, row = add("a.txt", "one")
        self.assertIs(paper["yams_indexed"], True)
        self.assertEqual(row["yams_hash"], "e" * 64)
        said = (self.home / "words").read_text().splitlines()
        self.assertEqual(said[:2], ["--json", "add"])
        self.assertEqual(Path(said[2]).read_text(), "one")
        for word in (
            "--name=River, one",
            "--collection=paperbridge",
            "--metadata=paperseed_id=" + paper["metadata"]["id"],
            "--metadata=doi=10.1234/x",
            "--metadata=authors=Moss  Ada; Lee",
            "--metadata=year=2020",
            "--verify",
        ):
            self.assertIn(word, said)
        # Not twice, and the hash survives a second import.
        (self.home / "words").unlink()
        paper, row = add("a.txt", "one")
        self.assertIs(paper["yams_indexed"], True)
        self.assertEqual(row["yams_hash"], "e" * 64)
        self.assertFalse((self.home / "words").exists())
        (self.home / "broken").touch()
        paper, row = add("b.txt", "two")
        self.assertIs(paper["yams_indexed"], False)
        self.assertNotIn("yams_hash", row)
        paper, row = add("c.txt", "three", PAPERBRIDGE_PAPERSEED_YAMS_ENABLED="0")
        self.assertNotIn("yams_indexed", paper)


if __name__ == "__main__":
    unittest.main()
