"""External discovery and resolution: synthetic loopback only."""

import importlib
import json
import os
import select
import subprocess
import sys
import tempfile
import threading
import unittest
from contextlib import suppress
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, unquote, urlsplit

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/dev"))
ref = importlib.import_module("reference_contract")
BINARY = ROOT / "target/cpp-debug/paperbridge-cpp"
if __name__ == "__main__" and len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    BINARY = Path(sys.argv.pop(1)).resolve()

DOI = "10.1234/river"


def record():
    return {
        "DOI": DOI,
        "title": ["River ecology"],
        "type": "journal-article",
        "author": [{"given": "Fixture", "family": "Author"}, {"name": "Team"}],
        "container-title": ["Field Journal"],
        "published": {"date-parts": [[2020, 2, 3]]},
        "issued": {"date-parts": [[2019]]},
        "publisher": "Field Press",
        "abstract": "<jats:p>River study.</jats:p>",
        "URL": "https://doi.org/" + DOI,
        "resource": {"primary": {"URL": "https://example.org/article"}},
        "updated-by": [
            {
                "type": "expression-of-concern",
                "source": "publisher",
                "DOI": "10.1234/note",
                "updated": {"date-parts": [[2024, 2, 3]]},
            }
        ],
    }


def scholarly():
    atom = """<feed xmlns="http://www.w3.org/2005/Atom" xmlns:arxiv="http://arxiv.org/schemas/atom">
    <entry><id>http://arxiv.org/abs/2401.01234v2</id><published>2024-01-03T12:00:00Z</published>
    <title>River ecology</title><summary>Cold water.</summary>
    <author><name>Fixture Author</name></author>
    <link title="pdf" href="https://arxiv.org/pdf/2401.01234v2" type="application/pdf"/>
    <arxiv:doi>10.1234/river</arxiv:doi></entry></feed>"""
    dblp = {
        "title": "River studies",
        "authors": {"author": [{"text": "Fixture Author"}]},
        "venue": "Streams",
        "year": "2023",
        "doi": "10.1234/STUDY",
        "url": "https://dblp.org/rec/conf/test/Study",
        "key": "conf/test/Study",
    }
    note = {
        "id": "Test_123",
        "forum": "Test_123",
        "cdate": 1704067200000,
        "content": {
            k: {"value": v}
            for k, v in {
                "title": "River review",
                "authors": ["Test Author"],
                "abstract": "River summary",
                "venue": "Forum",
                "pdf": "/pdf?id=Test_123",
            }.items()
        },
    }
    paper = {
        "id": "2401.01234",
        "title": "River ecology",
        "publishedAt": "2024-01-03T12:00:00Z",
        "summary": "Cold water.",
        "authors": [{"name": "Fixture Author"}],
    }
    return {
        "arxiv": atom,
        "dblp": {"result": {"hits": {"hit": [{"info": dblp}]}}},
        "openreview": {"notes": [note]},
        "hugging_face": [{"paper": paper}],
    }


def catalogs():
    pmc = {
        "id": "12345678",
        "source": "MED",
        "pmid": "12345678",
        "pmcid": "PMC123456",
        "title": "River ecology",
        "authorString": "Author F, Writer S.",
        "pubYear": "2020",
        "journalTitle": "Field Journal",
        "doi": DOI,
        "abstractText": "River study.",
        "citedByCount": 9,
        "isOpenAccess": "Y",
    }
    summary = {
        "uid": "12345678",
        "title": "River ecology",
        "authors": [{"name": "Author F"}],
        "fulljournalname": "Field Journal",
        "source": "Field J",
        "pubdate": "2020 Mar",
        "articleids": [{"idtype": "doi", "value": DOI}],
    }
    doc = {
        "key": "/works/OL123W",
        "title": "River book",
        "author_name": ["Fixture Author"],
        "first_publish_year": 1998,
        "isbn": ["bad", "0306406152"],
        "publisher": ["Fixture Press"],
    }
    edition = {
        "key": "/books/OL456M",
        "title": "River book",
        "publish_date": "June 1998",
        "publishers": ["Fixture Press"],
        "isbn_10": ["0306406152"],
        "isbn_13": ["9780306406157"],
        "by_statement": "Fixture Author",
        "description": {"value": "River book abstract"},
    }
    return {
        "europe_pmc": {"resultList": {"result": [pmc]}, "hitCount": 100},
        "esearch.fcgi": {
            "esearchresult": {"count": "50", "idlist": ["12345678", "12345679"]}
        },
        "esummary.fcgi": {
            "result": {
                "uids": ["12345679", "12345678"],
                "12345678": summary,
                "12345679": {
                    **summary,
                    "uid": "12345679",
                    "title": "Streams",
                    "articleids": [],
                },
            }
        },
        "openlibrary": {"docs": [doc], "numFound": 100},
        "isbn": edition,
    }


def keyed():
    semantic = {
        "paperId": "abcd",
        "title": "River ecology",
        "authors": [{"name": "Example Author"}],
        "year": 2020,
        "venue": "Field",
        "abstract": "Synthetic abstract",
        "citationCount": 3,
        "externalIds": {"DOI": DOI, "ArXiv": "2401.01234v1", "PubMed": "12345678"},
        "openAccessPdf": {"url": "https://example.org/test.pdf"},
    }
    core = {
        "id": 12345,
        "title": "River plants",
        "authors": [{"name": "Plant Author"}],
        "yearPublished": 2022,
        "doi": "10.1234/plant",
        "abstract": "Plant text",
        "downloadUrl": "https://example.org/plant.pdf",
        "citationCount": 2,
    }
    ads = {
        "bibcode": "2023Test..999A",
        "title": ["River stars"],
        "author": ["Z, Star"],
        "year": "2023",
        "doi": ["10.1234/star"],
        "abstract": "Stars",
        "pub": "Stars journal",
        "citation_count": 8,
    }
    scholar = {
        "title": "River banks",
        "authors": ["Bank Author"],
        "year": 2018,
        "url": "https://example.org/bank",
        "link": "https://example.org/bank",
        "snippet": "Banks",
        "cited_by": 7,
        "doi": "10.1234/bank",
    }
    return {
        "semantic_scholar": {"data": [semantic]},
        "core": {"results": [core]},
        "ads": {"response": {"docs": [ads]}},
        "scholarapi": {"results": [scholar]},
    }


class Replay(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.home = Path(tmp.name)
        self.env = ref.sandbox(self.home)
        self.calls = []
        self.work = record()
        self.scholarly = scholarly()
        self.catalogs = catalogs()
        self.keyed = keyed()
        self.posts = []
        self.redirect = False
        self.crossref = [
            dict(
                record(),
                title=["River ecology overview"],
                DOI="10.1234/overview",
                **{"is-referenced-by-count": 100},
            ),
            record(),
            dict(record(), DOI="10.1234/beyond"),
        ]
        self.openalex = [
            {
                "id": "https://openalex.org/W123",
                "doi": "https://doi.org/10.1234/RIVER",
                "display_name": "River ecology",
                "title": "River ecology",
                "publication_year": 2019,
                "cited_by_count": 5,
                "relevance_score": 9.0,
                "authorships": [{"author": {"display_name": "Fixture Author"}}],
                "abstract_inverted_index": {"ecology": [1], "Café": [0, 2]},
                "primary_location": {
                    "source": {"display_name": "Field Journal"},
                    "pdf_url": "https://example.org/doc.pdf",
                },
            },
            {
                "id": "https://openalex.org/W124",
                "title": "River studies",
                "display_name": "River studies",
                "cited_by_count": 10,
                "relevance_score": 8.0,
                "authorships": [],
            },
        ]
        self.pdf = importlib.import_module("pdf_fixture").river_pdf()
        self.mime = "application/pdf"
        self.started = threading.Event()
        self.secondary: dict = {"is_retracted": True}
        self.status = 200
        self.primary = 200
        self.wait = threading.Event()
        self.stall = ""
        self.barrier = None
        self.graph = None
        self.answers = {}  # By source: status, body and, for a redirect, the address.
        fixture = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def do_POST(self):
                self_payload = self.rfile.read(int(self.headers["Content-Length"]))
                fixture.posts.append(json.loads(self_payload))
                self.do_GET()

            def do_GET(self):
                fixture.calls.append((self.path, self.headers))
                if fixture.barrier is not None:
                    if len(fixture.calls) <= 4:
                        fixture.barrier.wait(timeout=2)
                        fixture.wait.wait(0.15)
                    else:
                        fixture.wait.set()
                source = urlsplit(self.path).path.split("/")[1]
                if source == "works":
                    source = "crossref"
                pdf = self.path.startswith("/arxiv/pdf/")
                if pdf:
                    fixture.started.set()
                if fixture.stall == ("pdf" if pdf else source):
                    fixture.started.set()
                    fixture.wait.wait(3)
                if source in fixture.answers:
                    status, body, *where = fixture.answers[source]
                    self.send_response(status)
                    for address in where:
                        self.send_header("Location", address)
                    self.send_header("Content-Length", str(len(body.encode())))
                    self.end_headers()
                    self.wfile.write(body.encode())
                    return
                data = (
                    {"message": fixture.work}
                    if source == "crossref"
                    else fixture.secondary
                )
                if urlsplit(self.path).path.endswith("/works"):
                    if source == "crossref":
                        data = {
                            "message": {"items": fixture.crossref, "total-results": 500}
                        }
                    else:
                        params = parse_qs(urlsplit(self.path).query)
                        rows = fixture.openalex
                        if params.get("page") == ["2"]:
                            rows = rows[100:]
                        data = {"results": rows, "meta": {"count": 600}}
                data = fixture.scholarly.get(source, data)
                data = fixture.keyed.get(source, data)
                path = urlsplit(self.path).path
                if source == "pubmed":
                    data = fixture.catalogs.get(path.split("/")[-1], {})
                if source in ("openlibrary", "europe_pmc"):
                    data = fixture.catalogs["isbn" if "/isbn/" in path else source]
                body = (
                    data.encode()
                    if isinstance(data, str)
                    else json.dumps(data).encode()
                )
                if pdf:
                    body = fixture.pdf
                if fixture.graph:
                    parts = urlsplit(self.path)
                    status, data = fixture.graph(
                        unquote(parts.path), parse_qs(parts.query)
                    )
                    body = json.dumps(data).encode()
                    fixture.primary = fixture.status = status
                if fixture.redirect or (pdf and fixture.mime == "redirect"):
                    self.send_response(307)
                    self.send_header("Location", "/unexpected")
                else:
                    self.send_response(
                        fixture.primary if source == "crossref" else fixture.status
                    )
                if pdf:
                    self.send_header("Content-Type", fixture.mime)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                with suppress(ConnectionError):
                    self.wfile.write(body)

        api = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        worker = threading.Thread(target=api.serve_forever, args=(0.02,))
        worker.start()
        self.addCleanup(api.server_close)
        self.addCleanup(worker.join)
        self.addCleanup(api.shutdown)
        self.addCleanup(self.wait.set)
        self.env.update(
            PAPERBRIDGE_PROVIDER_FIXTURE_PORT=str(api.server_port),
            PAPERBRIDGE_OPENALEX_API_KEY="unused-fixture",
            PAPERBRIDGE_API_KEY="unused-fixture",
        )

    def server(self, enabled=True, profile="core"):
        env = dict(self.env)
        if enabled:
            env["PAPERBRIDGE_ALLOW_PROVIDERS"] = "1"
        rpc = self.enterContext(ref.server(BINARY, profile, self.home, env))
        rpc(
            "initialize",
            protocolVersion="2025-06-18",
            capabilities={},
            clientInfo={"name": "fixture", "version": "1"},
        )
        rpc("notifications/initialized")
        return rpc

    def mixed_fixture(self):
        corpus = self.home / "corpus"
        corpus.mkdir()
        metadata = {
            "id": "0123456789ab",
            "title": "River ecology",
            "doi": "10.1234/RIVER",
        }
        (corpus / "corpus.json").write_text(
            json.dumps({"papers": [{"paper": {"metadata": metadata}}]})
        )
        snapshot = self.home / "snapshot"
        snapshot.write_text(
            json.dumps(
                {
                    "version": 1,
                    "papers": [
                        {
                            "hash": "a" * 64,
                            "title": "River ecology",
                            "text": "River notes",
                        }
                    ],
                }
            )
        )
        self.env["PAPERBRIDGE_RESEARCH_SNAPSHOT"] = str(snapshot)

    def test_external_metadata(self):
        rpc = self.server()
        for arg in [{"doi": DOI}, {"hit_id": "url:https://doi.org/" + DOI}]:
            out = ref.tool_result(rpc, "open_paper", **arg, max_chars=4)
            self.assertEqual(out["metadata_page"]["returned_chars"], 4)
            self.assertEqual(
                out["metadata"]["notices"][0]["type"], "expression_of_concern"
            )
            self.assertTrue(out["metadata"]["openalex_only_retracted"])
            self.assertEqual(out["resolved"]["source"], "crossref")
        self.work["updated-by"][0]["type"] = "retraction"
        self.calls.clear()
        self.assertEqual(
            ref.tool_result(rpc, "open_paper", doi=DOI)["metadata"]["notices_checked"],
            ["crossref"],
        )
        self.assertEqual(len(self.calls), 1)
        for args, key, val in [
            ({"isbn": "0306406152"}, "isbn", "9780306406157"),
            ({"hit_id": "arxiv:2401.01234v2"}, "arxiv_id", "2401.01234"),
        ]:
            out = ref.tool_result(rpc, "open_paper", **args)
            self.assertEqual(out["metadata"][key], val)
            self.assertEqual(out["metadata_status"], "retrieved")
        self.calls.clear()
        for url in [
            "https://example.org/private",
            "http://127.0.0.1:1/pdf/2401.01234",
            "https://arxiv.org.example.org/pdf/2401.01234",
        ]:
            self.assertEqual(
                ref.tool_result(rpc, "open_paper", url=url)["metadata_status"],
                "identifier_only",
            )
        self.assertFalse(self.calls)

    def external_pdf(self):
        self.secondary = {
            "is_retracted": False,
            "doi": DOI,
            "best_oa_location": {"pdf_url": "https://arxiv.org/pdf/2401.01234v2"},
        }
        return self.server()

    def test_external_document(self):
        rpc = self.external_pdf()
        for args in [
            {"url": "https://arxiv.org/abs/2401.01234v2"},
            {"hit_id": "doi:" + DOI},
            {"arxiv_id": "2401.01234"},
        ]:
            out = ref.tool_result(
                rpc, "open_paper", **args, want=["metadata", "fulltext"], max_chars=4
            )
            self.assertEqual(out["fulltext"]["content"], "Café")
            self.assertEqual(out["fulltext"]["next_offset"], 5)
            self.assertEqual(out["content_provenance"]["retrieval"], "arxiv")
            self.assertEqual(self.calls[-1][0], "/arxiv/pdf/2401.01234")
        self.assertTrue(
            all(
                not {"authorization", "x-api-key", "zotero-api-key"}.intersection(
                    k.lower() for k in h
                )
                for _, h in self.calls
            )
        )

    def test_external_after_library(self):
        api = self.enterContext(importlib.import_module("library_fixture").library())
        self.env.update(
            PAPERBRIDGE_ALLOW_ZOTERO="1",
            PAPERBRIDGE_BACKEND_MODE="cloud",
            PAPERBRIDGE_LOOPBACK_FIXTURE_KEY="fixture-only",
            PAPERBRIDGE_CLOUD_API_BASE=api.base,
        )
        rpc = self.server()
        local = ref.tool_result(rpc, "open_paper", doi="10.1234/example")
        self.assertEqual(local["resolved"]["source"], "zotero")
        self.assertFalse(self.calls)
        remote = ref.tool_result(rpc, "open_paper", doi=DOI)
        self.assertEqual(remote["resolved"]["source"], "crossref")
        self.assertTrue(all("Zotero-API-Key" not in h for _, h in self.calls))
        self.calls.clear()
        api.status = 403
        reply = rpc("tools/call", name="open_paper", arguments={"doi": DOI})
        self.assertTrue(reply["result"]["isError"])
        self.assertFalse(self.calls)

    def test_external_denied(self):
        rpc = self.external_pdf()

        def error(**args):
            return rpc(
                "tools/call",
                name="open_paper",
                arguments={**args, "want": ["fulltext"]},
            )["result"]["structuredContent"]["error"]

        self.secondary.update(
            best_oa_location={"pdf_url": "https://example.org/doc.pdf"}
        )
        self.assertEqual(error(doi=DOI), "view_unavailable")
        self.assertEqual(len(self.calls), 2)
        self.assertEqual(error(isbn="0306406152"), "view_unavailable")
        self.assertFalse(self.started.is_set())
        self.secondary.update(
            best_oa_location={"pdf_url": "https://arxiv.org/pdf/2401.01234"}
        )
        self.scholarly["arxiv"] = self.scholarly["arxiv"].replace(DOI, "10.1234/other")
        self.assertEqual(error(doi=DOI), "invalid_response")
        self.assertFalse(self.started.is_set())
        for mime in ["text/html", "redirect", "application/pdf"]:
            self.mime = mime
            self.pdf = b"not pdf"
            self.assertIn(
                error(arxiv_id="2401.01234"),
                ("invalid_response", "provider_unavailable"),
            )
            self.assertEqual(self.calls[-1][0], "/arxiv/pdf/2401.01234")
        self.stall = "pdf"
        self.assertEqual(error(arxiv_id="2401.01234", timeout_ms=120), "timeout")

    def test_external_cancel(self):
        self.env.update(
            PAPERBRIDGE_ALLOW_PROVIDERS="1", PAPERBRIDGE_PDFTOTEXT="/missing"
        )
        self.stall = "pdf"
        with subprocess.Popen(
            [BINARY, "serve"],
            env=self.env,
            cwd=self.home,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            bufsize=0,
        ) as proc:
            if proc.stdin is None or proc.stdout is None:
                raise RuntimeError("Missing MCP pipes")
            writer, reader = proc.stdin, proc.stdout

            def send(method, key=None, **params):
                request = {"jsonrpc": "2.0", "method": method, "params": params}
                if key is not None:
                    request["id"] = key
                writer.write(json.dumps(request).encode() + b"\n")

            def receive():
                self.assertTrue(select.select([reader], [], [], 1.5)[0])
                return json.loads(reader.readline())["id"]

            try:
                send(
                    "initialize",
                    0,
                    protocolVersion="2025-06-18",
                    capabilities={},
                    clientInfo={"name": "fixture", "version": "1"},
                )
                self.assertEqual(receive(), 0)
                send("notifications/initialized")
                send(
                    "tools/call",
                    1,
                    name="open_paper",
                    arguments={"hit_id": "arxiv:2401.01234", "want": ["fulltext"]},
                )
                self.assertTrue(self.started.wait(2))
                send("notifications/cancelled", requestId=1)
                send("tools/call", 2, name="backend_info", arguments={})
                self.assertEqual(receive(), 2)
                for key, self.stall in ((3, "crossref"), (5, "openalex")):
                    self.started.clear()
                    send("tools/call", key, name="resolve_doi", arguments={"doi": DOI})
                    self.assertTrue(self.started.wait(2))
                    send("notifications/cancelled", requestId=key)
                    send("tools/call", key + 1, name="backend_info", arguments={})
                    self.assertTrue(select.select([reader], [], [], 1.5)[0])
                    reply = json.loads(reader.readline())
                    self.assertEqual(reply["id"], key + 1)
                    stats = reply["result"]["structuredContent"]["request_router"]
                    self.assertEqual(stats["in_flight"], 0)
                    self.assertEqual(stats["transport_failures"], 0)
            finally:
                self.wait.set()
                proc.kill()

    def test_identifier_cache(self):
        self.mixed_fixture()
        root = self.home / "corpus"
        manifest = root / "corpus.json"
        data = json.loads(manifest.read_text())
        row = data["papers"][0]
        key = "0123456789ab"
        digest = key + "c" * 52
        row["paper"]["metadata"].update(
            arxiv_id="2401.01234v3",
            isbn="9780306406157",
            source_url="https://example.org/Water?q=A",
        )
        row["paper"]["file"] = {"hash": digest, "mime": "text/plain"}
        row["full_text_path"] = "ignored"
        path = root / "text" / key[:2] / (digest + ".txt")
        path.parent.mkdir(parents=True)
        path.write_text("Café water")
        manifest.write_text(json.dumps(data))
        for profile in ("core", "full"):
            rpc = self.server(profile=profile)
            for field, value, canonical in [
                ("doi", "https://doi.org/10.1234/RIVER", "10.1234/river"),
                (
                    "url",
                    "https://doi.org/10.1234/river",
                    "https://doi.org/10.1234/river",
                ),
                (
                    "url",
                    "https://arxiv.org/abs/2401.01234",
                    "https://arxiv.org/abs/2401.01234",
                ),
                ("arxiv_id", "arXiv:2401.01234v2", "2401.01234"),
                ("isbn", "0-306-40615-2", "9780306406157"),
                (
                    "url",
                    "https://EXAMPLE.org:443/Water?q=A#fragment",
                    "https://example.org/Water?q=A",
                ),
            ]:
                first = ref.tool_result(
                    rpc, "open_paper", **{field: value}, want=["fulltext"], max_chars=4
                )
                self.assertEqual(first["resolved"][field], canonical)
                self.assertEqual(first["resolved"]["paper_id"], key)
                self.assertEqual(first["fulltext"]["next_offset"], 5)
                hit = ("arxiv" if field == "arxiv_id" else field) + ":" + canonical
                rest = ref.tool_result(
                    self.server(enabled=False),
                    "open_paper",
                    hit_id=hit,
                    want=["fulltext"],
                    offset=5,
                )
                self.assertEqual(rest["resolved"]["hit_id"], hit)
                self.assertEqual(rest["fulltext"]["content"], " water")
        self.assertFalse(self.calls)

    def test_identifier_exactness(self):
        self.mixed_fixture()
        manifest = self.home / "corpus" / "corpus.json"
        data = json.loads(manifest.read_text())
        metadata = data["papers"][0]["paper"]["metadata"]
        metadata.update(source_url="https://example.org/Water?q=A")
        data["papers"].append(
            {"paper": {"metadata": {**metadata, "id": "000000000001"}}}
        )
        manifest.write_text(json.dumps(data))
        rpc = self.server(enabled=False)
        self.assertEqual(
            ref.tool_result(rpc, "open_paper", doi=DOI)["resolved"]["paper_id"],
            "000000000001",
        )
        for url in ("https://example.org/water?q=A", "https://example.org/Water?q=B"):
            self.assertEqual(
                ref.tool_result(rpc, "open_paper", url=url)["metadata_status"],
                "identifier_only",
            )
        data["papers"].append(data["papers"][-1])
        manifest.write_text(json.dumps(data))
        reply = rpc("tools/call", name="open_paper", arguments={"doi": DOI})
        self.assertEqual(
            reply["result"]["structuredContent"]["error"], "invalid_corpus"
        )
        self.assertFalse(self.calls)

    def test_identifier_rejections(self):
        rpc = self.server(enabled=False)
        for args in [
            {"doi": "not a doi"},
            {"arxiv_id": "wat"},
            {"isbn": "1234567890"},
            {"url": "file:///tmp/doc"},
            {"url": "https://user@example.org/"},
            {"hit_id": "pmid:42"},
            {"hit_id": "doi:10.1234/x", "doi": "10.1234/x"},
            {"url": "https://example.org", "item_key": "ABCD2345"},
        ]:
            reply = rpc("tools/call", name="open_paper", arguments=args)
            self.assertEqual(reply["error"]["code"], -32602)
        missing = ref.tool_result(rpc, "open_paper", doi="10.1234/absent")
        self.assertEqual(missing["metadata_status"], "identifier_only")
        self.assertEqual(missing["resolved"]["doi"], "10.1234/absent")
        self.assertFalse(self.calls)

    def test_mixed_windows(self):
        self.mixed_fixture()
        rpc = self.server()
        schema = next(
            t
            for t in rpc("tools/list")["result"]["tools"]
            if t["name"] == "search_papers"
        )["inputSchema"]
        names = [
            name
            for choice in schema["$defs"]["PaperSource"]["oneOf"]
            for name in choice.get("enum", [choice.get("const")])
        ]
        self.assertEqual(len(set(names)), 15)
        sources = ["oa", "research", "crossref", "paperseed"]
        args = {"query": "River ecology", "limit_per_source": 2, "detail": "full"}
        page = ref.tool_result(rpc, "search_papers", sources=sources, **args)
        winner = page["hits"][0]
        self.assertEqual(winner["hit_id"], "paperseed:0123456789ab")
        self.assertEqual(
            [row["source"] for row in winner["provenance"]],
            ["paperseed", "crossref", "openalex"],
        )
        self.assertAlmostEqual(winner["fusion_score"], 3 / 61)
        self.assertIn("open_paper", winner["next"])
        self.assertEqual(winner["pdf_url"], "https://example.org/doc.pdf")
        self.assertIn("research:" + "a" * 64, [hit["hit_id"] for hit in page["hits"]])
        self.assertNotIn("10.1234/beyond", str(page))
        for i, hit in enumerate(page["hits"]):
            part = ref.tool_result(
                rpc, "search_papers", sources=sources[::-1], offset=i, limit=1, **args
            )
            self.assertEqual(part["hits"], [hit])
            self.assertEqual(part["total_count"], page["total_count"])

    def test_mixed_policy(self):
        self.mixed_fixture()
        rpc = self.server(enabled=False)
        args = {"query": "River", "sources": ["paperseed", "yams"], "cache": "only"}
        page = ref.tool_result(rpc, "search_papers", **args)
        self.assertEqual(page["total_count"], 2)
        self.assertEqual(
            ref.tool_result(rpc, "search_papers", query="River", cache="only"), page
        )
        self.assertEqual(page["hits"][0]["source"], "research")
        args["sources"].append("crossref")
        self.assertEqual(ref.tool_result(rpc, "search_papers", **args), page)
        reply = rpc(
            "tools/call",
            name="search_papers",
            arguments={"query": "River", "limit_per_source": 201},
        )
        self.assertIn("between 1 and 200", reply["error"]["message"])
        del args["cache"]
        mixed_offline = ref.tool_result(rpc, "search_papers", **args)
        self.assertEqual(mixed_offline["hits"], page["hits"])
        self.assertEqual(
            mixed_offline["diagnostics"]["sources_skipped"],
            [{"source": "crossref", "reason": "provider_disabled"}],
        )
        self.assertEqual(
            rpc(
                "tools/call",
                name="search_papers",
                arguments={"query": "River", "sources": ["crossref"]},
            )["result"]["structuredContent"]["error"],
            "provider_disabled",
        )
        self.assertFalse(self.calls)

    def test_cache_modes(self):
        self.mixed_fixture()
        rpc = self.server()

        def search(**args):
            args = {"query": "River ecology", "sources": ["crossref"], **args}
            page = ref.tool_result(rpc, "search_papers", **args)
            return page, {h["ids"].get("doi"): h for h in page["hits"]}

        cached = "0123456789ab"
        # Named external sources only: mark held papers, never add cache-only hits.
        page, hits = search()
        self.assertEqual(page["diagnostics"], {"sources_ok": ["crossref"]})
        self.assertEqual({h["source"] for h in page["hits"]}, {"crossref"})
        marked = [h for h in page["hits"] if h["access"]["cached"]]
        self.assertEqual([h["ids"]["paper_id"] for h in marked], [cached])
        self.assertEqual(marked[0]["next"][0], "open_paper")
        self.assertNotIn("cache", marked[0])
        doi = marked[0]["ids"]["doi"]
        full, hits = search(cache="auto", detail="full")
        self.assertEqual(full["detail"], "full")
        self.assertEqual(hits[doi]["cache"]["paper_id"], cached)
        self.assertEqual(hits[doi]["doi"], doi)
        page, hits = search(cache="include")
        self.assertEqual(page["diagnostics"]["sources_ok"], ["paperseed", "crossref"])
        self.assertEqual(hits[doi]["hit_id"], "paperseed:" + cached)
        page, hits = search(cache="off")
        self.assertFalse(any(h["access"]["cached"] for h in page["hits"]))
        # An unreadable cache must not hide external results.
        corpus = self.home / "corpus" / "corpus.json"
        saved = corpus.read_text()
        corpus.write_text("{")
        page, _ = search()
        self.assertTrue(page["hits"])
        self.assertEqual(
            page["diagnostics"]["sources_failed"],
            [{"source": "paperseed", "reason": "invalid_corpus"}],
        )
        corpus.write_text(saved)

    def test_default_sources(self):
        self.mixed_fixture()
        rpc = self.server(enabled=False)
        page = ref.tool_result(rpc, "search_papers", query="River")
        self.assertEqual(page["diagnostics"]["sources_ok"], ["paperseed", "research"])
        self.assertEqual(
            page["diagnostics"]["sources_skipped"],
            [{"source": "external", "reason": "provider_disabled"}],
        )
        self.assertFalse(self.calls)
        rpc = self.server()
        page = ref.tool_result(rpc, "search_papers", query="River")
        listed = page["diagnostics"]
        names = listed["sources_ok"] + [
            row["source"]
            for key in ("sources_failed", "sources_skipped")
            for row in listed.get(key, [])
        ]
        self.assertEqual(len(names), len(set(names)))
        self.assertEqual(len(names), 15)
        self.assertEqual(names[:2], ["paperseed", "research"])

    def test_check_asks_again_for_a_stored_paper(self):
        env = dict(self.env, PAPERBRIDGE_ALLOW_PROVIDERS="1")
        self.work["updated-by"] = [{"type": "retraction", "source": "publisher"}]

        def cli(*args):
            out = subprocess.run(
                [BINARY, "papers", *args],
                check=False,
                env=env,
                cwd=self.home,
                capture_output=True,
                text=True,
                timeout=30,
            )
            self.assertEqual(out.returncode, 0, out.stderr)
            return out

        (self.home / "kept.txt").write_text("Kept text.")
        (self.home / "kept.json").write_text(json.dumps({"title": "Kept", "doi": DOI}))
        added = cli("add", "kept.txt", "--metadata", "kept.json", "--json")
        key = json.loads(added.stdout)["metadata"]["id"]
        for args in (("check", DOI), ("check", key), ("resolve-doi", "--doi", DOI)):
            with self.subTest(args):
                record = json.loads(cli(*args, "--json").stdout)
                self.assertEqual(record["notices"][0]["type"], "retraction")
        entry = cli("check", DOI, "--bibtex")
        self.assertTrue(entry.stdout.startswith("@"))
        self.assertIn("Notice: retraction", entry.stderr)

    def test_validate_online(self):
        rpc = self.server(profile="full")

        def check(title, doi=DOI, online=True):
            item = {"item_type": "journalArticle", "title": title, "doi": doi}
            out = ref.tool_result(rpc, "validate_item", item=item, online=online)
            self.assertTrue(out["valid"])
            return [(i["level"], i["field"]) for i in out["issues"]]

        self.assertEqual(check("River ecology", online=False), [])
        self.assertFalse(self.calls)
        # Case and punctuation do not matter.
        self.assertEqual(check("RIVER: Ecology."), [])
        self.assertTrue(self.calls)
        self.assertEqual(check("Forest ecology"), [("Warning", "title")])
        self.primary = 404
        self.assertEqual(check("River ecology"), [("Warning", "doi")])

    def test_mixed_no_success(self):
        rpc = self.server()
        reply = rpc(
            "tools/call",
            name="search_papers",
            arguments={"sources": ["research", "ads"], "query": "River"},
        )
        result = reply["result"]["structuredContent"]
        self.assertEqual(result["error"], "sources_failed")
        self.assertEqual(
            result["diagnostics"]["sources_skipped"],
            [
                {"source": "ads", "reason": "missing_api_key"},
                {"source": "research", "reason": "yams_not_ready"},
            ],
        )
        self.assertFalse(self.calls)

    def test_router_permits(self):
        self.barrier = threading.Barrier(4)
        rpc = self.server()
        ref.tool_result(
            rpc,
            "search_papers",
            query="River",
            sources=["oa", "crossref", "arxiv", "dblp", "openreview"],
        )
        stats = ref.tool_result(rpc, "backend_info")["request_router"]
        self.assertEqual(len(self.calls), 5)
        self.assertEqual(stats["attempts"], 5)
        self.assertGreaterEqual(
            max(c["max_queue_ms"] for c in stats["components"]), 100
        )
        self.assertGreaterEqual(max(c["max_ttfb_ms"] for c in stats["components"]), 100)
        self.assertEqual(stats["in_flight"], 0)

    def test_mixed_deadline(self):
        self.mixed_fixture()
        self.stall = "openalex"
        rpc = self.server()
        page = ref.tool_result(
            rpc,
            "search_papers",
            query="River",
            sources=["paperseed", "crossref", "ads", "oa"],
            timeout_ms=400,
        )
        self.assertEqual(
            page["diagnostics"],
            {
                "sources_ok": ["paperseed", "crossref"],
                "sources_failed": [{"source": "openalex", "reason": "timeout"}],
                "sources_skipped": [{"source": "ads", "reason": "missing_api_key"}],
            },
        )
        self.assertTrue(page["hits"])
        stats = ref.tool_result(rpc, "backend_info")["request_router"]
        self.assertEqual(
            [row["component"] for row in stats["components"]], ["crossref", "openalex"]
        )
        self.assertEqual(stats["attempts"], 2)
        self.assertEqual(stats["transport_failures"], 1)
        self.assertEqual(stats["in_flight"], 0)
        self.assertEqual(stats["last_event"]["component"], "openalex")

    def test_workspace_disabled(self):
        rpc = self.server(enabled=False)
        result = rpc(
            "tools/call",
            name="search_papers",
            arguments={"sources": ["research"], "query": "River"},
        )["result"]["structuredContent"]
        self.assertEqual(result["error"], "yams_not_ready")
        self.assertFalse(self.calls)

    def test_workspace_invalid(self):
        file = self.home / "invalid.json"
        self.env["PAPERBRIDGE_RESEARCH_SNAPSHOT"] = str(file)
        rpc = self.server(enabled=False)
        row = {"hash": "a" * 64, "title": "River", "text": "unused"}
        for data in ("x", "[" * 1000, json.dumps({"version": 1, "papers": [row, row]})):
            file.write_text(data)
            result = rpc(
                "tools/call",
                name="search_papers",
                arguments={"query": "River", "sources": ["research"]},
            )["result"]["structuredContent"]
            self.assertEqual(result["error"], "invalid_workspace")
        self.assertFalse(self.calls)

    @unittest.skipIf(os.name == "nt", "the stand-in yams is a shell script")
    def test_live_workspace(self):
        bin, blobs = self.home / "bin", self.home / "blobs"
        bin.mkdir()
        blobs.mkdir()
        papers = "/u/research/paper-2/"
        parts = {
            "0": ("sections/results.tex", "The results."),
            "1": ("sections/evaluation.tex", "The evaluation."),
            "2": (
                "main.tex",
                (
                    "\\documentclass{x}\n\\title{The {Big} River\\\\ Paper}\n"
                    "\\begin{document}\nOpening words."
                ),
            ),
            "3": ("sections/abstract.tex", "The abstract."),
            "4": ("old/main.tex", "An old copy."),
            "5": ("refs.bib", "@article{x}"),
        }
        rows = [
            {"hash": c * 64, "path": papers + name} for c, (name, _) in parts.items()
        ]
        rows += [
            {"hash": "a" * 64, "path": "/u/research/x/paper.pdf"},
            {"hash": "b" * 64, "path": "/u/diary/private.txt"},
            {"hash": "c" * 64, "path": "/u/research/paper-lost/main.tex"},
        ]
        texts = {c * 64: text for c, (_, text) in parts.items()}
        texts["a" * 64] = "arXiv:2401.01234v1\nBig Rivers of the North\nBody."
        texts["b" * 64] = "Big river secrets"
        for name, text in texts.items():
            (blobs / name).write_text(text)
        for row in rows:
            (blobs / (row["hash"] + ".json")).write_text(json.dumps({"results": [row]}))
        (blobs / "search.json").write_text(json.dumps({"results": rows}))
        (blobs / "list.json").write_text(json.dumps({"documents": rows}))
        yams = bin / "yams"
        yams.write_text(f"""#!/bin/sh
cd '{blobs}' || exit 9
env | grep -q PAPERBRIDGE_ && exit 8
/bin/cat >/dev/null
echo "$*" >> log
case "$1" in
 search) q=${{2#--query=}}; [ -f "$q.json" ] || q=search; exec /bin/cat "$q.json";;
 list) exec /bin/cat list.json;;
 cat) exec /bin/cat "$3";;
esac
""")
        yams.chmod(0o700)
        self.env["PATH"] = f"{bin}:{self.env['PATH']}"
        rpc = self.server(enabled=False)

        def search(**more):
            return ref.tool_result(
                rpc, "search_papers", query="--big river", sources=["research"], **more
            )

        hits = {hit["hit_id"][9]: hit for hit in search()["hits"]}
        self.assertEqual(set(hits), {"2", "a", "c"})
        self.assertEqual(hits["2"]["title"], "The Big River Paper")
        self.assertEqual(hits["a"]["title"], "Big Rivers of the North")
        self.assertTrue(hits["a"]["access"]["pdf"])
        self.assertEqual(hits["c"]["title"], "paper-lost")
        self.assertEqual(hits["c"]["access"]["content_state"], "stale")
        self.assertIn("--query=--big river", (blobs / "log").read_text())

        def text(letter):
            out = ref.tool_result(
                rpc,
                "open_paper",
                hit_id="research:" + letter * 64,
                want=["fulltext"],
                max_chars=4000,
            )
            self.assertEqual(out["content_provenance"]["retrieval"], "yams")
            return out["fulltext"]["content"]

        whole = (
            "# The Big River Paper\n\n\nOpening words.\n\nThe abstract.\n\n"
            "The evaluation.\n\nThe results."
        )
        self.assertEqual(text("2"), whole)
        self.assertEqual(text("0"), whole)
        self.assertTrue(text("a").endswith("Body."))

        def refused(tool, **args):
            return rpc("tools/call", name=tool, arguments=args)["result"][
                "structuredContent"
            ]["error"]

        read = {"want": ["fulltext"]}
        self.assertEqual(
            refused("open_paper", hit_id="research:" + "b" * 64, **read), "not_found"
        )
        self.assertEqual(
            refused("open_paper", hit_id="research:" + "d" * 64, **read), "not_found"
        )
        self.assertEqual(
            refused("open_paper", hit_id="research:" + "c" * 64, **read),
            "view_unavailable",
        )
        bad = {"query": "river", "sources": ["research"]}
        for script in ("exit 3", "echo nonsense", "echo '{}'"):
            yams.write_text("#!/bin/sh\n" + script + "\n")
            self.assertEqual(refused("search_papers", **bad), "yams_not_ready")
        yams.write_text("#!/bin/sh\nsleep 30\n")
        self.assertEqual(refused("search_papers", timeout_ms=300, **bad), "timeout")
        self.assertFalse(self.calls)

    def test_workspace(self):
        import subprocess

        root = self.home / "research"
        yams = self.home / "yams"
        yams.write_text("""#!/bin/sh
case "$3" in
 a*) printf 'Café river';;
 b*) printf 'Evaluation';;
 c*) exit 1;;
 *) exit 2;;
esac
""")
        yams.chmod(0o700)
        rows = [
            {"path": str(root / p), "hash": c * 64, "title": title}
            for p, c, title in [
                ("paper-2/results.tex", "b", "Results"),
                ("paper-2/main.tex", "a", "River ecology"),
                ("paper-3/main.tex", "c", "River ecology notes"),
                ("../elsewhere/main.tex", "d", "River outside"),
            ]
        ]
        snapshot = self.home / "snapshot"
        subprocess.run(
            [
                sys.executable,
                str(
                    Path(__file__).resolve().parents[2]
                    / "scripts/dev/workspace_snapshot.py"
                ),
                str(root),
                str(snapshot),
                "--yams",
                str(yams),
            ],
            input=json.dumps(rows),
            text=True,
            check=True,
            env=self.env,
        )
        self.env["PAPERBRIDGE_RESEARCH_SNAPSHOT"] = str(snapshot)
        rpc = self.server(enabled=False)
        args = {"query": "River", "sources": ["yams"], "cache": "only", "limit": 1}
        page = ref.tool_result(rpc, "search_papers", **args)
        self.assertEqual(page["total_count"], 2)
        hit = page["hits"][0]
        self.assertEqual(hit["hit_id"], "research:" + "a" * 64)
        self.assertEqual(hit["access"]["content_state"], "ready")
        stale = ref.tool_result(
            rpc, "search_papers", offset=page["next_offset"], **args
        )["hits"][0]
        self.assertEqual(stale["access"]["content_state"], "stale")
        self.assertFalse(stale.get("next"))
        if os.name == "posix":
            self.assertEqual(snapshot.stat().st_mode & 0o777, 0o600)
        self.assertEqual(
            ref.tool_result(
                rpc, "search_papers", query="Evaluation", sources=["research"]
            )["hits"][0]["hit_id"],
            hit["hit_id"],
        )
        self.assertEqual(
            ref.tool_result(rpc, "open_paper", hit_id=hit["hit_id"])["metadata"][
                "title"
            ],
            "River ecology",
        )
        self.assertEqual(
            ref.tool_result(rpc, "search_papers", limit_per_source=1, **args)[
                "total_count"
            ],
            1,
        )
        selected = ref.tool_result(
            rpc,
            "open_paper",
            hit_id=hit["hit_id"],
            want=["structure"],
            selector="sections[0].text",
            max_chars=4,
        )
        self.assertEqual(selected["structure"], "Café")
        self.assertEqual(
            selected["structure_provenance"]["origin"], "research_fulltext"
        )
        read = {"hit_id": hit["hit_id"], "want": ["fulltext"]}
        first = ref.tool_result(rpc, "open_paper", max_chars=4, **read)["fulltext"]
        self.assertEqual(first["next_offset"], 5)
        self.assertEqual(
            ref.tool_result(rpc, "open_paper", offset=5, **read)["fulltext"]["content"],
            " river\n\nEvaluation",
        )
        self.assertFalse(self.calls)

    def enable_keys(self):
        for field in (
            "SEMANTIC_SCHOLAR_API_KEY",
            "CORE_API_KEY",
            "ADS_API_TOKEN",
            "SCHOLARAPI_KEY",
        ):
            self.env["PAPERBRIDGE_FIXTURE_" + field] = "synthetic-" + field.lower()

    def test_keyed_isolation(self):
        self.enable_keys()
        rpc = self.server()
        args = {
            "query": "River & water",
            "sources": ["semantic_scholar", "core", "ads", "scholar_api", "crossref"],
            "limit_per_source": 1,
            "detail": "full",
        }
        result = ref.tool_result(rpc, "search_papers", **args)
        self.assertNotIn("synthetic-", str(result))
        rows = {row["source"]: row for row in result["hits"]}
        self.assertEqual(set(rows), set(self.keyed) | {"crossref"})
        self.assertEqual(rows["semantic_scholar"]["ids"]["arxiv"], "2401.01234")
        self.assertEqual(rows["semantic_scholar"]["ids"]["pmid"], "12345678")
        self.assertEqual(rows["core"]["authors"], ["Plant Author"])
        self.assertEqual(rows["ads"]["citation_count"], 8)
        self.assertEqual(rows["scholarapi"]["hit_id"], "doi:10.1234/bank")
        self.assertEqual(self.posts, [{"q": "River & water", "limit": 1}])
        self.assertEqual(len(self.calls), 5)
        for path, h in self.calls:
            source = urlsplit(path).path.split("/")[1]
            self.assertNotIn("synthetic-", path)
            if source == "core":
                self.assertEqual(h["Content-Type"], "application/json")
            elif source != "crossref":
                params = parse_qs(urlsplit(path).query)
                self.assertEqual(params["rows" if source == "ads" else "limit"], ["1"])
                self.assertEqual(
                    params["query" if source == "semantic_scholar" else "q"],
                    ["River & water"],
                )
            expected = {
                "semantic_scholar": ("x-api-key", "synthetic-semantic_scholar_api_key"),
                "scholarapi": ("x-api-key", "synthetic-scholarapi_key"),
                "core": ("authorization", "Bearer synthetic-core_api_key"),
                "ads": ("authorization", "Bearer synthetic-ads_api_token"),
            }
            sent = [
                (key.lower(), value)
                for key, value in h.items()
                if "synthetic-" in value
            ]
            self.assertEqual(sent, [expected[source]] if source in expected else [])

    def test_keyed_disabled(self):
        for suffix in (
            "CORE_API_KEY",
            "SEMANTIC_SCHOLAR_API_KEY",
            "ADS_API_TOKEN",
            "SCHOLARAPI_KEY",
        ):
            self.env["PAPERBRIDGE_" + suffix] = "unused-production"
        rpc = self.server()
        args = {"query": "River", "sources": list(self.keyed)}
        result = rpc("tools/call", name="search_papers", arguments=args)["result"][
            "structuredContent"
        ]
        self.assertEqual(result["error"], "sources_failed")
        skipped = result["diagnostics"]["sources_skipped"]
        self.assertEqual({row["source"] for row in skipped}, set(self.keyed))
        self.assertEqual({row["reason"] for row in skipped}, {"missing_api_key"})
        self.assertFalse(self.calls)
        self.enable_keys()
        rpc = self.server(False)
        self.assertEqual(
            rpc("tools/call", name="search_papers", arguments=args)["result"][
                "structuredContent"
            ]["error"],
            "provider_disabled",
        )
        self.assertFalse(self.calls)

    def test_keyed_echo_and_timeout(self):
        self.enable_keys()
        rpc = self.server(profile="full")
        self.keyed["core"]["results"][0]["title"] = self.env[
            "PAPERBRIDGE_FIXTURE_CORE_API_KEY"
        ]
        self.stall = "ads"
        page = ref.tool_result(
            rpc,
            "search_papers",
            query="River",
            sources=["core", "ads", "s2", "scholar"],
            timeout_ms=350,
        )
        self.assertEqual(
            page["diagnostics"]["sources_ok"], ["semantic_scholar", "scholarapi"]
        )
        self.assertEqual(
            {
                row["source"]: row["reason"]
                for row in page["diagnostics"]["sources_failed"]
            },
            {"core": "invalid_response", "ads": "timeout"},
        )
        self.assertNotIn("synthetic-", str(page))

    def test_keyed_failures(self):
        self.enable_keys()
        del self.env["PAPERBRIDGE_FIXTURE_SCHOLARAPI_KEY"]
        self.env["PAPERBRIDGE_FIXTURE_CORE_API_KEY"] = (
            "synthetic-bad" + chr(13) + chr(10)
        )
        rpc = self.server()
        args = {"query": "River", "sources": ["core", "ads", "scholar"]}
        self.redirect = True
        result = rpc("tools/call", name="search_papers", arguments=args)["result"][
            "structuredContent"
        ]
        self.assertNotIn("synthetic-", str(result))
        self.assertEqual(len(self.calls), 1)
        self.assertEqual(
            result["diagnostics"]["sources_failed"],
            [{"source": "ads", "reason": "provider_unavailable"}],
        )
        self.assertEqual(
            {s["reason"] for s in result["diagnostics"]["sources_skipped"]},
            {"missing_api_key", "invalid_api_key"},
        )
        self.redirect = False
        self.status = 401
        page = ref.tool_result(
            rpc, "search_papers", query="River", sources=["ads", "crossref"]
        )
        self.assertEqual(
            page["diagnostics"]["sources_failed"],
            [{"source": "ads", "reason": "authorization_failed"}],
        )
        self.assertNotIn("synthetic-", str(page))

    def test_catalogs(self):
        rpc = self.server()
        args = {
            "query": "River ecology",
            "sources": ["europepmc", "pubmed", "ol"],
            "limit_per_source": 1,
            "limit": 1,
            "detail": "full",
        }
        page = ref.tool_result(rpc, "search_papers", **args)
        self.assertEqual(page["total_count"], 2)
        self.assertEqual(
            set(page["diagnostics"]["sources_ok"]),
            {"europe_pmc", "pubmed", "openlibrary"},
        )
        (best,) = page["hits"]
        self.assertEqual(best["ids"]["pmid"], "12345678")
        self.assertEqual(best["hit_id"], "doi:" + DOI)
        self.assertEqual(best["year"], "2020")
        self.assertEqual(best["venue"], "Field Journal")
        self.assertEqual(best["abstract"], "River study.")
        (book,) = ref.tool_result(
            rpc, "search_papers", offset=page["next_offset"], **args
        )["hits"]
        self.assertEqual(book["hit_id"], "isbn:9780306406157")
        self.assertEqual(book["authors"], ["Fixture Author"])
        self.assertEqual(book["year"], "1998")
        for path, headers in self.calls:
            params = parse_qs(urlsplit(path).query)
            if "esummary" in path:
                self.assertEqual(params["id"], ["12345678"])
            elif "esearch" in path:
                self.assertEqual(params["retmax"], ["1"])
            elif "europe_pmc" in path:
                self.assertEqual(params["pageSize"], ["1"])
            else:
                self.assertEqual(params["limit"], ["1"])
            self.assertNotIn("unused-fixture", path + str(headers))

    def test_identifiers(self):
        rpc = self.server()
        for query in ("ISBN: 0-306-40615-2", "9780306406157"):
            page = ref.tool_result(
                rpc,
                "search_papers",
                query=query,
                sources=["open_library"],
                detail="full",
            )
            (book,) = page["hits"]
            self.assertEqual(book["match"]["kind"], "exact_id")
            self.assertEqual(book["ids"]["isbn"], "9780306406157")
            self.assertEqual(book["year"], "1998")
            self.assertEqual(
                urlsplit(self.calls[-1][0]).path, "/openlibrary/isbn/9780306406157.json"
            )
        ref.tool_result(rpc, "search_papers", query="9780306406158", sources=["ol"])
        self.assertIn("/search.json?", self.calls[-1][0])
        page = ref.tool_result(
            rpc, "search_papers", query="12345679", sources=["pubmed"]
        )
        (row,) = page["hits"]
        self.assertEqual(row["ids"]["pmid"], "12345679")
        self.assertEqual(row["match"]["kind"], "exact_id")
        self.assertEqual(row["next"], [])
        self.assertEqual(row["hit_id"], "url:https://pubmed.ncbi.nlm.nih.gov/12345679/")
        self.assertEqual(len(self.calls), 4)

    def test_pubmed_batches(self):
        ids = [str(20000000 + i) for i in range(108)]
        self.catalogs["esearch.fcgi"]["esearchresult"]["idlist"] = ids
        self.catalogs["esummary.fcgi"]["result"] = {
            key: {"uid": key, "title": "River book"} for key in reversed(ids)
        }
        rpc = self.server()
        result = ref.tool_result(
            rpc,
            "search_papers",
            query="River",
            sources=["pub_med"],
            limit_per_source=101,
            offset=100,
        )
        self.assertEqual(result["total_count"], 101)
        self.assertEqual(result["hits"][0]["ids"]["pmid"], ids[100])
        batches = [
            parse_qs(urlsplit(path).query)["id"][0].split(",")
            for path, _ in self.calls
            if "esummary" in path
        ]
        self.assertEqual(batches, [ids[:100], ids[100:101]])
        self.catalogs["esearch.fcgi"]["esearchresult"]["idlist"] = []
        self.assertEqual(
            ref.tool_result(rpc, "search_papers", query="none", sources=["pubmed"])[
                "hits"
            ],
            [],
        )
        self.assertEqual(len(self.calls), 4)

    def test_isbn_validation(self):
        rpc = self.server()
        self.catalogs["isbn"]["isbn_10"] = ["080442957X"]
        self.catalogs["isbn"]["isbn_13"] = ["9780804429573"]
        (book,) = ref.tool_result(
            rpc, "search_papers", query="0-8044-2957-X", sources=["ol"]
        )["hits"]
        self.assertEqual(book["hit_id"], "isbn:9780804429573")
        result = rpc(
            "tools/call",
            name="search_papers",
            arguments={"query": "9780306406157", "sources": ["openlibrary"]},
        )["result"]
        self.assertTrue(result["isError"])
        self.assertEqual(
            result["structuredContent"]["diagnostics"]["sources_failed"][0]["reason"],
            "invalid_response",
        )

    def test_catalog_errors(self):
        rpc = self.server(False)
        args = {"query": "River", "sources": ["europe_pmc", "pubmed", "openlibrary"]}
        self.assertTrue(
            rpc("tools/call", name="search_papers", arguments=args)["result"]["isError"]
        )
        self.assertFalse(self.calls)
        self.catalogs["esearch.fcgi"] = {"esearchresult": {"idlist": ["invalid"]}}
        self.stall = "europe_pmc"
        result = ref.tool_result(self.server(), "search_papers", timeout_ms=350, **args)
        self.assertEqual(result["diagnostics"]["sources_ok"], ["openlibrary"])
        self.assertEqual(
            {f["reason"] for f in result["diagnostics"]["sources_failed"]},
            {"timeout", "invalid_response"},
        )
        self.assertFalse(any("esummary" in path for path, _ in self.calls))

    def test_scholarly(self):
        rpc = self.server()
        args = {
            "query": "River ecology",
            "sources": ["arxiv", "dblp", "or", "hugging_face"],
            "limit_per_source": 3,
            "limit": 1,
            "detail": "full",
        }
        page = ref.tool_result(rpc, "search_papers", **args)
        self.assertEqual(page["total_count"], 3)
        self.assertEqual(set(page["diagnostics"]["sources_ok"]), set(self.scholarly))
        (best,) = page["hits"]
        self.assertEqual(best["hit_id"], "arxiv:2401.01234")
        self.assertEqual(best["ids"], {"arxiv": "2401.01234", "doi": DOI})
        self.assertEqual(best["authors"], ["Fixture Author"])
        self.assertEqual(best["year"], "2024")
        self.assertTrue(best["access"]["pdf"])
        args.update(offset=page["next_offset"], limit=2)
        rest = ref.tool_result(rpc, "search_papers", **args)
        self.assertFalse(rest["has_more"])
        rows = {row["source"]: row for row in rest["hits"]}
        self.assertEqual(rows["dblp"]["hit_id"], "doi:10.1234/study")
        self.assertEqual(rows["dblp"]["authors"], ["Fixture Author"])
        self.assertEqual(rows["openreview"]["abstract"], "River summary")
        self.assertEqual(
            rows["openreview"]["url"], "https://openreview.net/forum?id=Test_123"
        )
        self.assertEqual(rows["openreview"]["next"], [])
        self.assertEqual(len(self.calls), 8)
        for path, headers in self.calls:
            self.assertNotIn("unused-fixture", path + str(headers))
            self.assertNotIn("Authorization", headers)

    def test_scholarly_prefix(self):
        rpc = self.server()
        self.scholarly["hugging_face"].append(
            {"id": "2401.09999", "title": "Beyond window"}
        )
        for name in ("arxiv", "dblp", "openreview", "hugging_face"):
            page = ref.tool_result(
                rpc,
                "search_papers",
                query="River ecology",
                sources=[name],
                limit_per_source=1,
                detail="full",
            )
            self.assertEqual(page["total_count"], 1)
            (hit,) = page["hits"]
            self.assertEqual(hit["source"], name)
            params = parse_qs(urlsplit(self.calls[-1][0]).query)
            if name == "arxiv":
                self.assertEqual(params["search_query"], ['ti:"River ecology"'])
                self.assertEqual(params["max_results"], ["1"])
            elif name == "dblp":
                self.assertEqual(params["h"], ["1"])
            elif name == "openreview":
                self.assertEqual(params["limit"], ["1"])
            else:
                self.assertEqual(hit["ids"]["arxiv"], "2401.01234")
                self.assertEqual(hit["venue"], "HuggingFace Papers")
            if name in ("arxiv", "openreview"):
                self.assertEqual(hit["oa_pdf_url"], hit["pdf_url"])
        combined = ref.tool_result(
            rpc,
            "search_papers",
            query="River ecology",
            sources=["arxiv", "crossref", "hf"],
            limit_per_source=2,
        )
        self.assertEqual(combined["total_count"], 3)
        self.assertEqual(combined["hits"][0]["hit_id"], "arxiv:2401.01234")

    def test_arxiv_identifier(self):
        rpc = self.server()
        for query in [
            "2401.01234v2",
            "arxiv:2401.01234",
            "https://arxiv.org/abs/2401.01234",
        ]:
            page = ref.tool_result(rpc, "search_papers", query=query, sources=["arxiv"])
            self.assertEqual(page["hits"][0]["match"]["kind"], "exact_id")
            self.assertEqual(
                parse_qs(urlsplit(self.calls[-1][0]).query)["id_list"], ["2401.01234"]
            )
        self.scholarly["arxiv"] = "<feed><entry>"
        self.stall = "openreview"
        page = ref.tool_result(
            rpc,
            "search_papers",
            query="River",
            sources=["arxiv", "open_review", "dblp"],
            timeout_ms=350,
        )
        self.assertEqual(page["diagnostics"]["sources_ok"], ["dblp"])
        self.assertEqual(
            {f["reason"] for f in page["diagnostics"]["sources_failed"]},
            {"timeout", "invalid_response"},
        )

    def test_windows(self):
        rpc = self.server()
        args = {
            "query": "River ecology",
            "sources": ["open_alex", "crossref"],
            "limit_per_source": 2,
            "limit": 1,
        }
        page = ref.tool_result(rpc, "search_papers", **args)
        self.assertEqual(page["total_count"], 3)
        self.assertEqual(page["count_kind"], "candidate_window")
        self.assertEqual(page["diagnostics"]["sources_ok"], ["crossref", "openalex"])
        (best,) = page["hits"]
        self.assertEqual(best["hit_id"], "doi:" + DOI)
        self.assertEqual(best["match"]["kind"], "exact_title")
        self.assertEqual(best["next"], ["resolve_doi"])
        self.assertNotIn("abstract", best)
        self.assertTrue(best["access"]["pdf"])
        args.update(offset=page["next_offset"], sources=["crossref", "oa"], limit=2)
        rest = ref.tool_result(rpc, "search_papers", **args)
        self.assertEqual(
            [h["title"] for h in rest["hits"]],
            ["River ecology overview", "River studies"],
        )
        self.assertFalse(rest["has_more"])
        self.assertEqual(len(self.calls), 4)
        for path, headers in self.calls:
            q = parse_qs(urlsplit(path).query)
            if path.startswith("/crossref/"):
                self.assertEqual(q["query.bibliographic"], ["River ecology"])
                self.assertEqual(q["rows"], ["2"])
            else:
                self.assertEqual(q["search"], ["River ecology"])
                self.assertEqual(q["per_page"], ["2"])
            self.assertNotIn("unused-fixture", path + str(headers))

    def test_full(self):
        rpc = self.server(profile="full")
        page = ref.tool_result(
            rpc,
            "search_papers",
            q="River ecology",
            sources=["oa"],
            detail="full",
            abstract_max_chars=4,
        )
        first = page["hits"][0]
        self.assertEqual(first["abstract"], "Café")
        self.assertEqual(first["source"], "openalex")
        self.assertEqual(first["citation_count"], 5)
        self.assertEqual(first["venue"], "Field Journal")
        self.assertEqual(first["relevance_score"], 9)
        self.assertEqual(first["authors"], ["Fixture Author"])
        self.assertNotIn("notices", first)
        self.assertEqual(len(self.calls), 1)
        query = ref.tool_result(
            rpc, "search_papers", query=DOI, sources=["crossref"], detail="full"
        )
        self.assertEqual(query["hits"][0]["match"]["kind"], "exact_id")
        self.assertEqual(query["hits"][0]["abstract"], "River study.")
        self.assertEqual(unquote(self.calls[-1][0]), "/crossref/works/" + DOI)

    def test_second_window(self):
        rpc = self.server()
        self.openalex = [
            {"id": f"https://openalex.org/W{1000 + i}", "title": f"River {i}"}
            for i in range(140)
        ]
        page = ref.tool_result(
            rpc,
            "search_papers",
            query="River",
            sources=["openalex"],
            limit_per_source=101,
            offset=100,
        )
        self.assertEqual(page["total_count"], 101)
        self.assertEqual(page["hits"][0]["title"], "River 100")
        self.assertEqual(page["hits"][0]["next"], [])
        self.assertFalse(page["has_more"])
        self.assertEqual(len(self.calls), 2)

    def test_partial_deadline(self):
        rpc = self.server()
        self.stall = "crossref"
        result = ref.tool_result(
            rpc,
            "search_papers",
            query="River",
            sources=["openalex", "crossref"],
            timeout_ms=300,
        )
        self.assertEqual(result["diagnostics"]["sources_ok"], ["openalex"])
        self.assertEqual(
            result["diagnostics"]["sources_failed"],
            [{"source": "crossref", "reason": "timeout"}],
        )
        self.assertEqual(len(result["hits"]), 2)

    def test_scope(self):
        rpc = self.server()
        for args in [
            {"sources": []},
            {"sources": ["crossref"], "cache": "only"},
            {"sources": ["paperseed"], "cache": "off"},
        ]:
            page = ref.tool_result(rpc, "search_papers", query="river", **args)
            self.assertEqual(page["hits"], [])
        self.assertFalse(self.calls)
        ref.tool_result(rpc, "search_papers", query="river", sources=["oa", "openalex"])
        self.assertEqual(len(self.calls), 1)
        self.status = 503
        result = ref.tool_result(
            rpc, "search_papers", query="river", sources=["oa", "crossref"]
        )
        self.assertEqual(result["diagnostics"]["sources_ok"], ["crossref"])
        self.assertEqual(
            result["diagnostics"]["sources_failed"],
            [{"source": "openalex", "reason": "provider_unavailable"}],
        )
        self.assertTrue(result["hits"])
        failed = rpc(
            "tools/call",
            name="search_papers",
            arguments={"query": "River", "sources": ["openalex"]},
        )["result"]
        self.assertTrue(failed["isError"])
        self.assertEqual(failed["structuredContent"]["error"], "sources_failed")

    def test_offline(self):
        rpc = self.server(False)
        result = rpc(
            "tools/call",
            name="search_papers",
            arguments={"query": "River", "sources": ["crossref", "oa"]},
        )["result"]
        self.assertEqual(result["structuredContent"]["error"], "provider_disabled")
        result = rpc("tools/call", name="resolve_doi", arguments={"doi": DOI})["result"]
        self.assertTrue(result["isError"])
        self.assertEqual(result["structuredContent"]["error"], "provider_disabled")
        for doi in ("bad", "10.1234/", "10.1234/a b"):
            self.assertEqual(
                rpc("tools/call", name="resolve_doi", arguments={"doi": doi})["error"][
                    "code"
                ],
                -32602,
            )
        self.assertFalse(self.calls)

    def test_resolver_arguments(self):
        rpc = self.server(False)

        def reply(**args):
            return rpc("tools/call", name="resolve_doi", arguments=args)

        self.assertEqual(
            reply()["error"]["message"],
            "failed to deserialize parameters: missing field `doi`",
        )
        for args in (
            {},
            {"doi": None},
            {"doi": 5},
            {"doi": ""},
            {"doi": "private"},
            {"doi": "private", "extra": 1},
            {"doi": DOI, "timeout_ms": 0},
            {"doi": DOI, "timeout_ms": 60001},
            {"doi": DOI, "timeout_ms": "100"},
            {"doi": DOI, "timeout_ms": 2**63},
        ):
            with self.subTest(args=args):
                err = reply(**args)["error"]
                self.assertEqual(err["code"], -32602)
                self.assertEqual(err["data"]["reason"], err["message"])
                self.assertNotIn("private", str(err))
                self.assertTrue(err["data"]["try"])
                (action,) = err["data"]["recovery"]
                ref.tool_result(rpc, action["tool"], **action["arguments"])
        disabled = reply(doi=DOI)["result"]["structuredContent"]
        self.assertFalse(disabled["retryable"])
        self.assertIn("allow_providers = true", disabled["reason"])
        self.assertFalse(self.calls)
        # Unknown arguments are ignored, as in Rust.
        work = ref.tool_result(self.server(), "resolve_doi", doi=DOI, extra=None)
        self.assertEqual(work["doi"], DOI)

    def test_notice(self):
        rpc = self.server()
        work = ref.tool_result(rpc, "resolve_doi", doi="https://doi.org/10.1234/RIVER")
        self.assertEqual(work["authors"], ["Author, Fixture", "Team"])
        self.assertEqual(work["year"], "2019")
        self.assertEqual(work["abstract_note"], "River study.")
        self.assertEqual(work["journal"], "Field Journal")
        self.assertEqual(work["notices_checked"], ["crossref", "openalex"])
        self.assertTrue(work["openalex_only_retracted"])
        self.assertEqual(
            work["notices"],
            [
                {
                    "type": "expression_of_concern",
                    "source": "publisher",
                    "notice_doi": "10.1234/note",
                    "date": "2024-02-03",
                }
            ],
        )
        self.assertEqual(
            [unquote(path) for path, _ in self.calls],
            ["/crossref/works/" + DOI, "/openalex/works/https://doi.org/" + DOI],
        )
        for path, headers in self.calls:
            self.assertNotIn("unused-fixture", path + str(headers))
            self.assertNotIn("Authorization", headers)

    def test_open_access_copy(self):
        pdf = "https://repository.example.edu/river.pdf"
        record = {"doi": DOI, "best_oa_location": {"url_for_pdf": pdf}}
        self.answers["unpaywall"] = 200, json.dumps(record)
        # Without an address of the user nothing is asked.
        self.assertNotIn(
            "oa_pdf_url", ref.tool_result(self.server(), "resolve_doi", doi=DOI)
        )
        self.assertEqual(len(self.calls), 2)
        self.env["PAPERBRIDGE_FIXTURE_UNPAYWALL_EMAIL"] = "reader+1@example.org"
        self.env["PAPERBRIDGE_FIXTURE_OPENALEX_API_KEY"] = "synthetic-openalex"
        rpc = self.server()
        self.calls.clear()
        work = ref.tool_result(rpc, "resolve_doi", doi=DOI)
        self.assertEqual(work["oa_pdf_url"], pdf)
        self.assertNotIn("reader", str(work))
        asked = {urlsplit(path).path.split("/")[1]: path for path, _ in self.calls}
        self.assertEqual(
            asked["unpaywall"],
            "/unpaywall/10.1234%2Friver?email=reader%2B1%40example.org",
        )
        self.assertEqual(
            parse_qs(urlsplit(asked["openalex"]).query),
            {"api_key": ["synthetic-openalex"], "mailto": ["reader+1@example.org"]},
        )
        self.assertNotIn("reader", asked["crossref"])
        second = {"url_for_pdf": pdf}
        for status, body, expected in (
            (200, record | {"best_oa_location": None}, None),
            (200, {"doi": DOI, "oa_locations": [{"url_for_pdf": None}, second]}, pdf),
            (200, record | {"doi": "10.1234/other"}, None),
            (200, {"doi": DOI, "best_oa_location": {"url_for_pdf": "file:///x"}}, None),
            (200, {"doi": DOI, "oa_locations": 5}, None),
            (422, {}, None),
            (404, {}, None),
        ):
            with self.subTest(body):
                self.answers["unpaywall"] = status, json.dumps(body)
                work = ref.tool_result(rpc, "resolve_doi", doi=DOI)
                self.assertEqual(work.get("oa_pdf_url"), expected)
                self.assertEqual(work["notices_checked"], ["crossref", "openalex"])
        self.answers["unpaywall"] = 200, "junk"
        self.assertNotIn("oa_pdf_url", ref.tool_result(rpc, "resolve_doi", doi=DOI))

    def access(self, mode="prefer", gateway=True, **more):
        base = "PAPERBRIDGE_INSTITUTION_"
        self.env[base + "ACCESS_MODE"] = mode
        self.env[base + "RESOLVER_URL"] = "https://find.example.edu/openurl?inst=1"
        self.env.pop(base + "GATEWAY_URL", None)
        if gateway:
            self.env[base + "GATEWAY_URL"] = "https://login.proxy.example.edu/login"
        rpc = self.server(profile="full")
        self.calls.clear()
        args = {k: v for k, v in ({"doi": DOI} | more).items() if v}
        return ref.tool_result(rpc, "resolve_source_access", **args)

    def test_holdings(self):
        proxy = "https://login.proxy.example.edu/login?url="
        science = "https://science.example.com/river"
        menu = f"""<a href="/request?x=1">Request this article</a>
            <a href="/go?id=2">Journal in <b>Archive One</b></a>
            <a href="{science}?a=1&amp;b=2">Full text  at
            Science</a><a href="{science}?a=1&amp;b=2">Full text</a>"""
        self.answers["resolver"] = 200, menu
        out = self.access()
        self.assertEqual(len(self.calls), 1)
        self.assertEqual(
            parse_qs(urlsplit(self.calls[0][0]).query)["rft_id"], ["info:doi/" + DOI]
        )
        self.assertEqual(out["holdings_status"], "available")
        first, second, direct = out["access_options"]
        self.assertEqual(
            first,
            {
                "provider": "Full text at Science",
                "url": f"{proxy}{science}?a=1&b=2",
                "destination_url": f"{science}?a=1&b=2",
                "authentication_required": True,
                "auto_open": True,
            },
        )
        self.assertEqual(second["provider"], "Journal in Archive One")
        self.assertEqual(second["url"], "https://find.example.edu/go?id=2")
        self.assertFalse(second["authentication_required"])
        self.assertEqual(direct["provider"], "EZproxy")
        self.assertEqual(out["selected_url"], first["url"])
        self.assertTrue(out["browser_open_allowed"])
        # Without a gateway a link to another host is shown, not opened.
        out = self.access(gateway=False)
        self.assertFalse(out["access_options"][0]["auto_open"])
        self.assertEqual(out["selected_url"], "https://find.example.edu/go?id=2")
        self.answers["resolver"] = 200, f'<a href="{science}">Full text</a>'
        out = self.access(gateway=False)
        self.assertEqual(out["selected_url"], science)
        self.assertFalse(out["browser_open_allowed"])
        # The resolver can lead to the text by itself, over its own pages.
        self.answers["resolver"] = 302, "", science
        out = self.access()
        self.assertEqual(len(self.calls), 1)
        self.assertEqual(out["access_options"][0]["provider"], "science.example.com")
        self.assertEqual(out["selected_url"], proxy + science)
        self.answers["resolver"] = 302, "", "https://sso.example.edu/login"
        self.assertEqual(self.access()["holdings_status"], "unparsed")

    def test_holdings_in_xml(self):
        alma = """<uresolver_content xmlns="http://com/exlibris/urm/uresolver/xmlbeans/u">
          <context_services>
          <context_service service_type="getHolding"><resolution_url>https://a.example/h
          </resolution_url></context_service>
          <context_service service_type="getFullTxt"><keys>
            <key id="Filtered">true</key></keys>
            <resolution_url>https://a.example/hidden</resolution_url></context_service>
          <context_service service_type="getFullTxt"><keys>
            <key id="package_public_name">River &amp; Lake Package</key></keys>
            <resolution_url>https://a.example/1</resolution_url></context_service>
          </context_services></uresolver_content>"""
        sfx = """<?xml version="1.0"?><ctx_obj_set><ctx_obj><ctx_obj_targets>
          <target><target_public_name>Get by loan</target_public_name>
            <service_type>getDocumentDelivery</service_type>
            <target_url>https://a.example/loan</target_url></target>
          <target><target_public_name>River &amp; Lake Package</target_public_name>
            <service_type>getFullTxt</service_type>
            <target_url>https://a.example/1</target_url></target>
          </ctx_obj_targets></ctx_obj></ctx_obj_set>"""
        for body in (alma, sfx):
            self.answers["resolver"] = 200, body
            out = self.access(gateway=False)
            self.assertEqual(out["holdings_status"], "available")
            [found] = out["access_options"]
            self.assertEqual(found["provider"], "River & Lake Package")
            self.assertEqual(found["destination_url"], "https://a.example/1")
        for body, status in (
            (
                "<uresolver_content><context_services/></uresolver_content>",
                "unavailable",
            ),
            ("<uresolver_content><context", "unparsed"),
        ):
            self.answers["resolver"] = 200, body
            self.assertEqual(self.access()["holdings_status"], status)

    def test_nothing_held_or_known(self):
        page = """No full text available. <a href="/ill">Request the article</a>
            <a href="/journal">Journal page</a>"""
        self.answers["resolver"] = 200, page
        out = self.access(gateway=False)
        self.assertEqual(out["holdings_status"], "unavailable")
        self.assertEqual(out["access_options"], [])
        self.assertEqual(out["selected_url"], "https://doi.org/" + DOI)
        out = self.access()
        self.assertEqual([o["provider"] for o in out["access_options"]], ["EZproxy"])
        self.assertTrue(out["authentication_required"])
        # A page that builds its menu with a script says nothing.
        self.answers["resolver"] = 200, "<div id=app></div><script src=x></script>"
        out = self.access()
        self.assertEqual(out["holdings_status"], "unparsed")
        self.assertIn("find.example.edu", out["selected_url"])
        self.assertTrue(out["browser_open_allowed"])
        for answer in (
            (500, "secret text"),
            (302, "", "http://find.example.edu/plain"),
            (302, "", "https://find.example.edu/again"),
            (200, "x" * (2 << 20) + "x"),
        ):
            self.answers["resolver"] = answer
            out = self.access()
            self.assertEqual(out["holdings_status"], "error", answer[0])
            self.assertFalse(out["browser_open_allowed"])
            self.assertIn("find.example.edu", out["selected_url"])
            self.assertNotIn("secret", str(out))

    def test_an_open_copy_comes_first_in_fallback(self):
        pdf = "https://repository.example.edu/river.pdf"
        record = {"doi": DOI, "best_oa_location": {"url_for_pdf": pdf}}
        self.env["PAPERBRIDGE_FIXTURE_UNPAYWALL_EMAIL"] = "reader@example.org"
        self.answers["unpaywall"] = 200, json.dumps(record)
        self.answers["resolver"] = 200, '<a href="/go">Full text</a>'
        out = self.access("fallback")
        self.assertEqual(out["selected_url"], pdf)
        self.assertEqual(out["holdings_status"], "not_checked")
        self.assertFalse(out["authentication_required"])
        self.assertEqual(len(self.calls), 1)
        self.answers["unpaywall"] = 404, "{}"
        out = self.access("fallback")
        self.assertEqual(out["selected_url"], "https://find.example.edu/go")
        self.answers["unpaywall"] = 200, json.dumps(record)
        self.assertNotEqual(self.access("prefer")["selected_url"], pdf)
        self.assertEqual(len(self.calls), 1)
        # Only a DOI is looked up, and nothing in mode off.
        self.assertEqual(self.access("off")["holdings_status"], "not_checked")
        self.assertEqual(self.calls, [])
        out = self.access(doi=None, url="https://example.org/a")
        self.assertEqual(out["holdings_status"], "not_checked")
        self.assertEqual(self.calls, [])

    def test_retraction(self):
        self.work["updated-by"] = [
            {"type": "correction", "source": str(i)} for i in range(35)
        ] + [{"type": "Partial Retraction", "source": "é" * 300}]
        work = ref.tool_result(self.server(profile="full"), "resolve_doi", doi=DOI)
        self.assertEqual(work["notices_checked"], ["crossref"])
        self.assertEqual(len(work["notices"]), 32)
        self.assertEqual(
            [n["source"] for n in work["notices"][1:]], list(map(str, range(31)))
        )
        self.assertEqual(
            work["notices"][0], {"type": "partial_retraction", "source": "é" * 256}
        )
        self.assertEqual(len(self.calls), 1)

    def test_deadline(self):
        rpc = self.server()
        self.stall = "openalex"
        result = ref.tool_result(rpc, "resolve_doi", doi=DOI, timeout_ms=250)
        self.assertEqual(result["notices_failed"], ["openalex"])
        self.stall = "crossref"
        result = rpc(
            "tools/call", name="resolve_doi", arguments={"doi": DOI, "timeout_ms": 100}
        )["result"]
        failure = result["structuredContent"]
        self.assertEqual(failure["error"], "timeout")
        self.assertTrue(failure["retryable"])
        (action,) = failure["recovery"]
        info = ref.tool_result(rpc, action["tool"], **action["arguments"])
        self.assertEqual(info["request_router"]["in_flight"], 0)

    def test_primary_failures(self):
        rpc = self.server()
        for self.primary, code, retryable in (
            (403, "authorization_failed", False),
            (404, "not_found", False),
            (429, "rate_limited", True),
            (500, "provider_unavailable", True),
            (503, "provider_unavailable", True),
        ):
            with self.subTest(status=self.primary):
                self.calls.clear()
                result = rpc("tools/call", name="resolve_doi", arguments={"doi": DOI})[
                    "result"
                ]
                self.assertTrue(result["isError"])
                body = result["structuredContent"]
                self.assertEqual(ref.decode(result["content"][0]["text"]), body)
                self.assertEqual((body["error"], body["retryable"]), (code, retryable))
                self.assertEqual(
                    set(body), {"error", "reason", "retryable", "try", "recovery"}
                )
                self.assertNotIn("River", str(body))
                # No secondary lookup without a primary record.
                self.assertTrue(self.calls)
                for path, _ in self.calls:
                    self.assertTrue(path.startswith("/crossref/"))
                (action,) = body["recovery"]
                ref.tool_result(rpc, action["tool"], **action["arguments"])

    def test_failures(self):
        rpc = self.server()
        self.status = 404
        work = ref.tool_result(rpc, "resolve_doi", doi=DOI)
        self.assertNotIn("notices_failed", work)
        self.assertEqual(work["notices_checked"], ["crossref"])
        self.status = 503
        self.assertEqual(
            ref.tool_result(rpc, "resolve_doi", doi=DOI)["notices_failed"], ["openalex"]
        )
        self.work["DOI"] = "10.1234/other"
        result = rpc("tools/call", name="resolve_doi", arguments={"doi": DOI})["result"]
        self.assertTrue(result["isError"])
        self.assertEqual(len(self.calls), 5)


if __name__ == "__main__":
    unittest.main()
