"""Citation lists and their store, against synthetic OpenAlex and Semantic Scholar."""

import importlib
import json
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, unquote, urlsplit

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/dev"))
ref = importlib.import_module("reference_contract")
BINARY = ROOT / "target/cpp-debug/paperbridge-cpp"
if __name__ == "__main__" and len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    BINARY = Path(sys.argv.pop(1)).resolve()
FIXTURES = ROOT / "tests/fixtures"
SEED = "doi:10.5555/seed"
ALEX = "https://openalex.org/"


def paper(letter):
    return letter * 40


def work(n, doi=None, **more):
    return {
        "id": f"{ALEX}W{n}",
        "doi": doi and "https://doi.org/" + doi,
        "display_name": f"Work {n}",
        "publication_year": 2020,
        "authorships": [{"author": {"display_name": "A. Author"}}],
        **more,
    }


def scholar(letter, title, **ids):
    return {"paperId": paper(letter), "externalIds": ids, "title": title}


class Services:
    """Small versions of both services. Tests change the tables."""

    def __init__(self):
        refs = [ALEX + "W3", ALEX + "W2"]
        seed = work(1, "10.5555/seed", referenced_works=refs)
        seed["related_works"] = [ALEX + "W9"]
        self.lookups = {"doi:10.5555/seed": seed, "W1": seed}
        self.works = {2: work(2, "10.5555/two"), 3: work(3), 9: work(9)}
        self.citing = {"W1": [work(100 + n) for n in range(5)]}
        self.page = 200  # OpenAlex rows for each request, at most.
        self.reported = {}
        self.papers, self.lists = {}, {}
        self.forced = []  # Replies to send first.
        self.requests = []

    def cursor(self, query):
        key = query["filter"][0].removeprefix("cites:")
        rows, at = self.citing.get(key, []), query["cursor"][0]
        start = 0 if at == "*" else int(at)
        end = start + min(int(query["per_page"][0]), self.page)
        meta = {"count": self.reported.get(key, len(rows))}
        meta["next_cursor"] = str(end) if end < len(rows) else None
        return 200, {"meta": meta, "results": rows[start:end]}

    def reply(self, path, query):
        if self.forced:
            return self.forced.pop(0)
        if path == "/openalex/works":
            if query["filter"][0].startswith("cites:"):
                return self.cursor(query)
            ids = query["filter"][0].removeprefix("openalex:").split("|")
            found = [self.works.get(int(key[1:])) for key in ids]
            return 200, {"results": [row for row in reversed(found) if row]}
        if path.startswith("/openalex/works/"):
            found = self.lookups.get(path.removeprefix("/openalex/works/"))
            return (200, found) if found else (404, {})
        name = path.removeprefix("/semantic_scholar/paper/")
        if name in self.papers:
            return 200, self.papers[name]
        rows = self.lists.get(name)
        if rows is None:
            return 404, {}
        start, size = int(query["offset"][0]), int(query["limit"][0])
        more = {"next": start + size} if start + size < len(rows) else {}
        return 200, {"offset": start, "data": rows[start : start + size], **more}


class Citations(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.home = Path(temp.name).resolve()
        self.services = services = Services()

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def do_GET(self):
                url = urlsplit(self.path)
                services.requests.append((unquote(url.path), parse_qs(url.query)))
                status, body = services.reply(unquote(url.path), parse_qs(url.query))
                data = json.dumps(body).encode()
                self.send_response(status)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

        server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.env = ref.sandbox(self.home) | {
            "PAPERBRIDGE_PROVIDER_FIXTURE_PORT": str(server.server_port),
            "PAPERBRIDGE_ALLOW_PROVIDERS": "1",
            "XDG_DATA_HOME": str(self.home / "data"),
        }
        self.file = self.home / "data/paperbridge/citegraph.sqlite"

    def key(self):
        self.env["PAPERBRIDGE_FIXTURE_SEMANTIC_SCHOLAR_API_KEY"] = "synthetic-key"

    def ask(self, hit_id=SEED, command="refs", *more, requests=None):
        """One command, which is one process."""
        self.services.requests.clear()
        result = subprocess.run(
            [BINARY, "papers", command, hit_id, *map(str, more), "--json"],
            check=False,
            env=self.env,
            capture_output=True,
            text=True,
            timeout=40,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        if requests is not None:
            self.assertEqual(len(self.services.requests), requests)
        return json.loads(result.stdout)

    def store(self, *sql):
        """Runs statements on the store and returns the rows of the last."""
        db = sqlite3.connect(self.file)
        try:
            with db:
                rows = [db.execute(one).fetchall() for one in sql]
            return rows[-1]
        finally:
            db.close()

    def fill(self, name):
        self.file.parent.mkdir(parents=True)
        db = sqlite3.connect(self.file)
        db.executescript((FIXTURES / name).read_text())
        db.close()

    def ids(self, page):
        return [hit["hit_id"] for hit in page["hits"]]

    def notes(self, page):
        return page["diagnostics"].get("notes", [])

    def test_refs_are_read_once(self):
        page = self.ask(requests=2)
        self.assertEqual(page["hit_id"], SEED)
        self.assertEqual((page["count_kind"], page["total_count"]), ("exact", 2))
        self.assertFalse(page["truncated"] or page["has_more"])
        self.assertEqual(self.ids(page), [f"url:{ALEX}W3", "doi:10.5555/two"])
        hit = page["hits"][1]
        self.assertEqual((hit["title"], hit["why"]), ("Work 2", ["cited by subject"]))
        self.assertEqual(hit["edge_sources"], [{"source": "openalex"}])
        self.assertNotIn("doi", hit)
        self.assertEqual(page["diagnostics"]["budget"][0]["used"], 2)
        for name in ("10.5555/SEED", ALEX + "W1"):
            again = self.ask(name, "refs", "--limit", 1, "--offset", 1, requests=0)
            self.assertEqual(again["hits"], [hit])
            self.assertNotIn("budget", again["diagnostics"])
        self.assertEqual(self.ask(SEED, "refs", "--offset", 2, requests=0)["hits"], [])
        related = self.ask(SEED, "related")
        self.assertEqual(related["hits"][0]["why"], ["related to subject"])

    def test_cited_by_goes_on_in_another_process(self):
        self.services.page = 2
        first = self.ask(SEED, "cited-by", "--limit", 2, requests=2)
        self.assertTrue(first["has_more"] and first["truncated"])
        self.assertEqual((first["count_kind"], first["total_count"]), ("estimate", 5))
        self.assertEqual(first["hits"][0]["why"], ["cites subject"])
        second = self.ask(SEED, "cited-by", "--limit", 2, "--offset", 2, requests=1)
        self.assertEqual(second["hits"][0]["title"], "Work 102")
        third = self.ask(SEED, "cited-by", "--limit", 2, "--offset", 4, requests=1)
        self.assertEqual([hit["title"] for hit in third["hits"]], ["Work 104"])
        self.assertFalse(third["has_more"] or third["truncated"])
        self.assertEqual((third["count_kind"], third["total_count"]), ("exact", 5))
        self.assertTrue(third["coverage"][0]["complete"])
        self.assertEqual(
            self.ask(SEED, "cited-by", "--limit", 2, requests=0)["total_count"], 5
        )
        # A large offset asks for larger pages.
        self.services.page, self.services.citing["W1"] = (
            200,
            [work(n) for n in range(10, 1200)],
        )
        page = self.ask(SEED, "cited-by", "--offset", 900, "--refresh")
        self.assertEqual(page["hits"][0]["title"], "Work 910")
        self.assertLess(len(self.services.requests), 7)

    def test_one_call_has_a_budget(self):
        self.services.page = 1
        self.services.citing["W1"] = [work(100 + n) for n in range(40)]
        page = self.ask(SEED, "cited-by", "--limit", 20, requests=12)
        self.assertEqual(len(page["hits"]), 11)
        self.assertTrue(page["truncated"] and all(h["truncated"] for h in page["hits"]))
        (budget,) = page["diagnostics"]["budget"]
        self.assertEqual((budget["used"], budget["exhausted"]), (12, True))
        self.assertEqual(self.notes(page), ["openalex_budget_exhausted"])
        self.assertNotIn("sources_failed", page["diagnostics"])
        self.assertEqual(page["next_offset"], 11)

    def test_contexts_and_the_cap(self):
        rows = [
            {
                "intents": ["methodology"],
                "isInfluential": True,
                "contexts": ["we follow [4]"],
                "citingPaper": scholar(
                    "b", "Citer", DOI="10.5555/citer", ArXiv="2401.00001"
                ),
            },
            {"citingPaper": {"paperId": None, "title": "Unindexed"}},
        ]
        more = ("cited-by", "--include", "contexts", "--limit", 10)
        page = self.ask(SEED, *more)
        skipped = [{"source": "semantic_scholar", "reason": "missing_api_key"}]
        self.assertEqual(page["diagnostics"]["sources_skipped"], skipped)
        self.assertEqual(page["coverage"][0]["source"], "openalex")
        self.key()
        self.services.papers["DOI:10.5555/seed"] = scholar(
            "a", "Seed", DOI="10.5555/seed"
        )
        listed = f"/semantic_scholar/paper/{paper('a')}/citations"
        real = self.services.reply
        self.services.reply = lambda path, query: (
            (200, {"offset": 0, "next": 10000, "data": rows})
            if path == listed
            else real(path, query)
        )
        for requests in (2, 0):  # The second call must not page beyond the cap.
            page = self.ask(SEED, *more, requests=requests)
            (hit,) = page["hits"]
            self.assertEqual(hit["hit_id"], "doi:10.5555/citer")
            self.assertEqual(hit["versions"], ["arxiv:2401.00001"])
            text = {"source": "semantic_scholar", "text": "we follow [4]"}
            self.assertEqual(hit["contexts"], [text])
            self.assertEqual(hit["edge_sources"][0]["intents"], ["methodology"])
            self.assertIn("influential (semantic_scholar)", hit["why"])
            coverage = page["coverage"][0]
            self.assertTrue(coverage["capped"] and not coverage["complete"])
            self.assertTrue(page["truncated"] and not page["has_more"])
            self.assertEqual(self.notes(page), ["semantic_scholar_offset_cap"])
        self.assertIn("Unindexed", self.store("SELECT raw FROM unresolved_refs")[0][0])

    def test_an_expired_cursor_starts_again(self):
        self.services.page = 1
        self.ask(SEED, "cited-by", "--limit", 1)
        self.services.forced = [(400, {})]
        page = self.ask(SEED, "cited-by", "--limit", 1, "--offset", 1, requests=3)
        self.assertEqual(self.notes(page), ["openalex_cursor_restarted"])
        self.assertEqual(page["coverage"][0]["generation"], 2)
        self.assertEqual(page["hits"][0]["title"], "Work 101")

    def test_versions(self):
        """Semantic Scholar has one entry for the preprint and the published paper."""
        self.key()
        self.services.papers["ARXIV:1706.03762"] = scholar(
            "c", "Attention", DOI="10.5555/pub", ArXiv="1706.03762"
        )
        cited = {
            "contexts": ["as in [1]"],
            "citedPaper": scholar("d", "R", DOI="10.5555/r"),
        }
        self.services.lists[paper("c") + "/references"] = [cited]
        for requests in (3, 0):
            page = self.ask(
                "1706.03762", "refs", "--include", "contexts", requests=None
            )
            self.assertLessEqual(len(self.services.requests), requests)
            self.assertEqual(page["hit_id"], "arxiv:1706.03762")
            self.assertEqual(page["hits"][0]["contexts"][0]["text"], "as in [1]")
            self.assertTrue(page["coverage"][0]["complete"])
        self.assertEqual(
            self.ids(self.ask("10.5555/pub", requests=0)), ["doi:10.5555/r"]
        )

    def test_versions_that_were_one_are_split(self):
        self.key()
        known = scholar("c", "P", ArXiv="2002.00001")
        self.services.papers["ARXIV:2002.00001"] = known
        self.services.lists[paper("c") + "/references"] = [{"citedPaper": known}]
        self.ask("2002.00001")
        self.services.papers["DOI:10.5555/x"] = scholar("e", "X", DOI="10.5555/x")
        now = scholar("c", "P", ArXiv="2002.00001", DOI="10.5555/p")
        self.services.lists[paper("e") + "/references"] = [{"citedPaper": now}]
        (hit,) = self.ask("10.5555/x")["hits"]
        self.assertEqual(hit["hit_id"], "doi:10.5555/p")
        self.assertEqual(hit["versions"], ["arxiv:2002.00001"])
        undone = "SELECT undo_reason FROM merge_log WHERE undone_at IS NOT NULL"
        self.assertEqual(self.store(undone), [("version_split",)])

    def test_a_throttled_request_is_sent_once_more(self):
        self.services.forced = [(429, {})]
        page = self.ask(requests=3)
        self.assertEqual(len(page["hits"]), 2)
        self.assertEqual(page["diagnostics"]["budget"][0]["used"], 3)
        self.assertEqual(self.notes(page), ["openalex_throttled_retry"])

    def test_the_day_has_a_budget(self):
        self.ask()
        self.store("UPDATE source_usage SET requests=19999")
        self.ask(SEED, "cited-by", requests=1)
        page = self.ask("10.5555/other", requests=0)
        self.assertEqual(self.notes(page), ["openalex_daily_budget_exhausted"])
        self.assertNotIn("sources_failed", page["diagnostics"])
        self.assertEqual(self.store("SELECT requests FROM source_usage"), [(20000,)])
        # Stored lists still answer.
        self.assertEqual(len(self.ask(requests=0)["hits"]), 2)

    def test_the_rate_is_shared(self):
        self.ask()
        started = time.monotonic()
        ahead = int(time.time() * 1000)
        self.store(f"UPDATE source_rate SET tokens=-4, updated_ms={ahead}")
        self.ask(SEED, "cited-by", requests=1)
        self.assertGreater(time.monotonic() - started, 0.35)

    def test_empty_refs_are_not_final(self):
        self.services.lookups["doi:10.5555/seed"] = work(1, "10.5555/seed")
        page = self.ask()
        self.assertEqual(self.notes(page), ["openalex_refs_empty"])
        self.assertEqual((page["count_kind"], page["truncated"]), ("unknown", True))
        self.key()
        self.services.papers["DOI:10.5555/seed"] = scholar(
            "a", "Seed", DOI="10.5555/seed"
        )
        listed = paper("a") + "/references"
        self.services.lookups["W1"] = work(1, "10.5555/seed")
        self.services.lists[listed] = []
        page = self.ask()
        self.assertEqual(
            self.notes(page), ["openalex_refs_empty", "semantic_scholar_refs_empty"]
        )
        self.assertEqual((page["count_kind"], page["coverage"]), ("unknown", []))
        self.services.lists[listed] = [
            {"citedPaper": scholar("d", "R", DOI="10.5555/r")}
        ]
        page = self.ask()
        self.assertEqual(self.ids(page), ["doi:10.5555/r"])
        (coverage,) = page["coverage"]
        self.assertEqual(
            (coverage["source"], coverage["complete"]), ("semantic_scholar", True)
        )

    def test_a_doi_that_ends_in_a_stop(self):
        found = self.services.lookups.pop("doi:10.5555/seed")
        found["doi"] += "."
        self.services.lookups["doi:10.5555/seed."] = found
        page = self.ask(SEED + ".", requests=2)
        self.assertEqual((page["hit_id"], len(page["hits"])), (SEED, 2))
        # More often the stop belongs to the sentence that it was copied from.
        seed = {**found, "doi": "https://doi.org/10.5555/other", "id": ALEX + "W5"}
        self.services.lookups["doi:10.5555/other"] = seed
        self.assertEqual(len(self.ask("10.5555/other.", requests=2)["hits"]), 2)

    def test_pages_count_distinct_papers(self):
        same = [work(10, "10.5555/same"), work(11, "10.5555/same")]
        self.services.citing["W1"] = [*same, work(12), work(13), work(14)]
        self.services.page = 2
        page = self.ask(SEED, "cited-by", "--limit", 2, requests=3)
        self.assertEqual(self.ids(page), ["doi:10.5555/same", f"url:{ALEX}W12"])
        self.assertEqual(page["next_offset"], 2)

    def test_a_reported_total_is_an_estimate(self):
        self.services.page, self.services.reported["W1"] = 2, 106581
        page = self.ask(SEED, "cited-by", "--limit", 2)
        self.assertEqual(
            (page["count_kind"], page["total_count"]), ("estimate", 106581)
        )
        self.assertEqual(page["coverage"][0]["total_reported"], 106581)

    def test_keys_are_sent_and_not_shown(self):
        self.env["PAPERBRIDGE_FIXTURE_OPENALEX_API_KEY"] = "synthetic-secret"
        self.services.forced = [(200, self.services.lookups["W1"]), (500, {})]
        page = self.ask(requests=2)
        self.assertEqual(self.services.requests[0][1]["api_key"], ["synthetic-secret"])
        self.assertEqual(len(page["hits"]), 2)
        self.assertEqual(page["hits"][0]["title"], "Untitled work W3")
        self.assertEqual(self.notes(page), ["metadata_incomplete"])
        self.assertNotIn("synthetic-secret", str(page))
        self.assertNotIn(b"synthetic-secret", self.file.read_bytes())
        self.assertEqual(self.ask(requests=1)["hits"][0]["title"], "Work 3")

    def test_works_without_a_description_keep_their_place(self):
        refs = [ALEX + key for key in ("W2", "W7", "W3")]
        self.services.lookups["doi:10.5555/seed"]["referenced_works"] = refs
        page = self.ask(SEED, "refs", "--limit", 2, requests=2)
        self.assertEqual(self.ids(page), ["doi:10.5555/two", f"url:{ALEX}W7"])
        self.assertEqual(self.notes(page), ["openalex_works_undescribed"])
        self.assertEqual(page["next_offset"], 2)
        self.ask(SEED, "refs", "--limit", 2, requests=0)  # It is asked for once.

    def test_refresh(self):
        self.ask()
        self.services.lookups["W1"]["referenced_works"] = [ALEX + "W2"]
        self.assertEqual(len(self.ask(requests=0)["hits"]), 2)
        page = self.ask(SEED, "refs", "--refresh", requests=1)
        self.assertEqual(self.ids(page), ["doi:10.5555/two"])
        self.assertEqual(page["coverage"][0]["generation"], 2)
        self.assertEqual(self.ids(self.ask(requests=0)), ["doi:10.5555/two"])
        # A refresh that fails leaves what was stored.
        self.services.forced = [(503, {"private": "upstream detail"})]
        page = self.ask(SEED, "refs", "--refresh")
        self.assertEqual(self.ids(page), ["doi:10.5555/two"])
        failed = [{"source": "openalex", "reason": "provider_unavailable"}]
        self.assertEqual(page["diagnostics"]["sources_failed"], failed)
        self.assertNotIn("private", str(page))

    def test_failures(self):
        self.services.forced = [(200, {"id": f"{ALEX}W1", "referenced_works": 5})]
        page = self.ask()
        failed = [{"source": "openalex", "reason": "invalid_response"}]
        self.assertEqual(page["diagnostics"]["sources_failed"], failed)
        self.assertEqual((page["hits"], page["has_more"]), ([], False))
        self.services.page = 2
        self.ask(SEED, "cited-by", "--limit", 2)
        self.services.forced = [(500, {})]
        page = self.ask(SEED, "cited-by", "--limit", 5)
        self.assertEqual(len(page["hits"]), 2)  # Stored pages remain.
        self.assertTrue(page["truncated"] and page["has_more"])
        page = self.ask(SEED, "cited-by", "--limit", 5, requests=2)
        self.assertEqual(len(page["hits"]), 5)

    def test_time_runs_out_between_pages(self):
        """The tool has 8 seconds. What it stored by then is the answer."""
        self.services.page = 1
        real, asked = self.services.reply, []

        def slow(path, query):
            asked.append(path)
            time.sleep(9 if len(asked) == 4 else 0)
            return real(path, query)

        self.services.reply = slow
        args = {"hit_id": SEED, "direction": "cited_by", "limit": 5}
        with ref.server(BINARY, "full", self.home, self.env) as rpc:
            start = {"protocolVersion": "2025-06-18", "capabilities": {}}
            rpc("initialize", **start, clientInfo={"name": "test", "version": "1"})
            rpc("notifications/initialized")
            page = ref.tool_result(rpc, "get_citations", **args)
        self.assertEqual((len(page["hits"]), page["next_offset"]), (2, 2))
        failed = [{"source": "openalex", "reason": "timeout"}]
        self.assertEqual(page["diagnostics"]["sources_failed"], failed)
        page = self.ask(SEED, "cited-by", "--limit", 5, requests=3)
        self.assertEqual(len(page["hits"]), 5)

    def test_conflicting_ids(self):
        refs = [ALEX + "W2"]
        for name in ("a", "b"):
            doi = "10.5555/" + name
            self.services.lookups["doi:" + doi] = work(300, doi, referenced_works=refs)
        self.ask("10.5555/a")
        page = self.ask("10.5555/b")
        self.assertEqual(self.ids(page), ["doi:10.5555/two"])
        self.assertEqual(self.notes(page), ["identity_conflict"])
        self.assertEqual(self.ask("10.5555/a", requests=0)["hits"], page["hits"])

    def test_what_a_person_separated_stays_apart(self):
        self.ask()
        self.store(
            "UPDATE merge_log SET undone_at='now',undone_seq=99,undo_reason='user' "
            "WHERE evidence LIKE '%10.5555/two%'"
        )
        apart = self.ask(requests=0)
        self.assertEqual(self.ids(apart), [f"url:{ALEX}W3", f"url:{ALEX}W2"])
        self.ask(SEED, "refs", "--refresh")
        self.services.citing["W1"] = [work(2, "10.5555/two")]
        self.ask(SEED, "cited-by")
        self.assertEqual(self.ids(self.ask(requests=0)), self.ids(apart))

    def test_a_store_of_the_last_version(self):
        self.fill("citegraph-2.5.sql")
        schema = "SELECT type,name,sql FROM sqlite_master ORDER BY name"
        before = self.store(schema)
        self.key()
        for name, command, count in (
            (SEED, "refs", 3),
            (SEED, "related", 1),
            ("10.5555/empty", "refs", 1),
            ("10.5555/s2", "cited-by", 1),
            ("1706.03762", "refs", 1),
            ("10.5555/same", "cited-by", 3),
        ):
            page = self.ask(
                name, command, "--limit", 2 if count == 3 else 5, requests=0
            )
            self.assertEqual(
                (page["total_count"], page["count_kind"]), (count, "exact")
            )
        self.services.citing["W1"] = [work(100 + n) for n in range(5)]
        page = self.ask(SEED, "cited-by", "--limit", 2, "--offset", 4, requests=1)
        self.assertEqual(page["hits"][0]["title"], "Work 104")
        self.assertEqual(self.store(schema), before)
        self.assertEqual(self.store("PRAGMA user_version"), [(1,)])

    def test_a_new_store_has_the_same_format(self):
        self.ask()
        schema = "SELECT type,name,sql FROM sqlite_master ORDER BY name"
        made = self.store(schema)
        mode = self.store("PRAGMA journal_mode")
        self.file = self.home / "other/citegraph.sqlite"
        self.fill("citegraph-v1.sql")
        self.assertEqual(made, self.store(schema))
        self.assertEqual(mode, [("wal",)])

    def test_other_files_are_left_alone(self):
        self.fill("citegraph-v1.sql")
        self.store("PRAGMA user_version=2")
        before = self.file.read_bytes()
        for text in (before, b"not a database" * 99):
            self.file.write_bytes(text)
            page = self.ask(requests=2)
            self.assertEqual(len(page["hits"]), 2)
            self.assertEqual(self.notes(page), ["citation_store_unavailable"])
            self.assertEqual(self.file.read_bytes(), text)

    def test_processes_share_one_list(self):
        self.services.page = 3
        rows = [work(100 + n, f"10.5555/n{n}") for n in range(30)]
        self.services.citing["W1"] = rows
        command = [BINARY, "papers", "cited-by", SEED, "--limit", "25", "--json"]
        running = [
            subprocess.Popen(command, env=self.env, stdout=subprocess.PIPE, text=True)
            for _ in range(6)
        ]
        for one in running:
            page = json.loads(one.communicate(timeout=60)[0])
            self.assertEqual(one.returncode, 0)
            self.assertNotIn("sources_failed", page["diagnostics"])
        page = self.ask(SEED, "cited-by", "--limit", 25)
        seen = self.ids(page)
        seen += self.ids(self.ask(SEED, "cited-by", "--limit", 25, "--offset", 25))
        self.assertEqual(seen, [f"doi:10.5555/n{n}" for n in range(30)])
        self.assertEqual(self.store("PRAGMA integrity_check"), [("ok",)])
        self.assertEqual(self.store("SELECT count(*) FROM work_ids"), [(62,)])

    def test_arguments(self):
        with ref.server(BINARY, "full", self.home, self.env) as rpc:
            start = {"protocolVersion": "2025-06-18", "capabilities": {}}
            rpc("initialize", **start, clientInfo={"name": "test", "version": "1"})
            rpc("notifications/initialized")
            for args, reason in (
                ({"hit_id": ""}, "the id is empty"),
                ({"hit_id": "paperseed:0123456789ab"}, "citation lookup needs"),
                ({"hit_id": "zotero:ABCD1234"}, "citation lookup needs"),
                ({"hit_id": "url:https://example.org/W1"}, "citation lookup needs"),
                ({"hit_id": "https://openalex.org/W1/../A2"}, "citation lookup needs"),
                ({"limit": 0}, "between 1 and 25"),
                ({"limit": 26}, "between 1 and 25"),
                ({"offset": 100001}, "at most 100000"),
                ({"direction": "both"}, "Invalid tool arguments"),
            ):
                with self.subTest(args=args):
                    asked = {"hit_id": SEED, "direction": "refs", **args}
                    reply = rpc("tools/call", name="get_citations", arguments=asked)
                    self.assertIn(reason, reply["error"]["message"])
        self.assertFalse(self.file.exists())
        self.env["PAPERBRIDGE_ALLOW_PROVIDERS"] = "0"
        refused = subprocess.run(
            [BINARY, "papers", "refs", SEED, "--json"],
            check=False,
            env=self.env,
            capture_output=True,
            timeout=30,
        )
        self.assertEqual(json.loads(refused.stderr)["error"], "provider_disabled")
        self.assertFalse(self.file.exists())
        self.assertFalse(self.services.requests)


if __name__ == "__main__":
    ref.run_tests(6)  # They mostly wait for the shared request rate.
