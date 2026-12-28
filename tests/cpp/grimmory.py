"""Exercise the candidate against a disposable Grimmory-style OPDS server."""

import base64
import contextlib
import json
import os
import secrets
import select
import subprocess
import sys
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

BINARY = Path(__file__).resolve().parents[2] / "target/cpp-debug/paperbridge-cpp"
if __name__ == "__main__" and len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    BINARY = Path(sys.argv.pop(1)).resolve()

FEED = """<feed xmlns="http://www.w3.org/2005/Atom">
<title>Books</title><id>urn:catalog</id>
<link rel="next" href="https://example.invalid/never-follow"/>
<entry><id>urn:book:42</id><title>Rivers &amp; Lakes</title>
<author><name>Alex Example</name></author>
<link rel="http://opds-spec.org/acquisition" type="application/epub+zip"
 href="/api/v1/opds/42/download?private=do-not-emit"/></entry></feed>"""


class Grimmory(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.home = Path(tmp.name)
        self.config = self.home / "config.toml"
        self.cache = self.home / "metadata"
        self.password = secrets.token_hex(16)
        self.env = {
            "HOME": tmp.name,
            "PAPERBRIDGE_CONFIG": str(self.config),
            "PAPERBRIDGE_GRIMMORY_USERNAME": "reader",
            "PAPERBRIDGE_GRIMMORY_PASSWORD": self.password,
            # Only the catalog here may be contacted.
            "PAPERBRIDGE_ALLOW_PROVIDERS": "0",
        }
        self.requests = []
        self.body = FEED
        self.status = 200
        self.stall = False
        self.started = threading.Event()
        self.disconnected = threading.Event()
        self.mime = "application/atom+xml;profile=opds-catalog;kind=acquisition"
        fixture = self

        class Handler(BaseHTTPRequestHandler):
            def do_GET(self):
                url = urlsplit(self.path)
                expected = base64.b64encode(
                    f"reader:{fixture.password}".encode()
                ).decode()
                fixture.requests.append(
                    (
                        url.path,
                        parse_qs(url.query),
                        self.headers.get("Authorization") == "Basic " + expected,
                    )
                )
                if fixture.stall:
                    fixture.started.set()
                    self.connection.settimeout(3)
                    with contextlib.suppress(TimeoutError, ConnectionResetError):
                        self.connection.recv(1)
                    fixture.disconnected.set()
                    return
                if url.path == "/crossref/works":
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.end_headers()
                    row = {"title": ["River Atlas"], "DOI": "10.1234/ABC"}
                    self.wfile.write(json.dumps({"message": {"items": [row]}}).encode())
                    return
                self.send_response(fixture.status)
                if fixture.status == 302:
                    self.send_header("Location", "/unexpected")
                self.send_header("Content-Type", fixture.mime)
                self.end_headers()
                self.wfile.write(fixture.body.encode())

            def log_message(self, format, *args):
                pass

        server = HTTPServer(("127.0.0.1", 0), Handler)
        self.addCleanup(server.server_close)
        thread = threading.Thread(
            target=server.serve_forever, args=(0.02,), daemon=True
        )
        thread.start()
        self.addCleanup(thread.join, 2)
        self.addCleanup(server.shutdown)
        self.url = f"http://127.0.0.1:{server.server_port}/api/v1/opds"
        self.configure()

    def configure(self, snapshots=False):
        config = f"grimmory_opds_url = '{self.url}'\n"
        if snapshots:
            config += f"grimmory_snapshot_dir = '{self.cache}'\n"
        self.config.write_text(config)

    def cli(self, *args, error=False):
        result = subprocess.run(
            [BINARY, "--json", "papers", *args],
            cwd=self.home,
            env=self.env,
            capture_output=True,
            text=True,
            timeout=8,
            check=False,
        )
        for private in (self.password, "do-not-emit"):
            self.assertNotIn(private, result.stdout + result.stderr)
        self.assertEqual(result.returncode, int(error), result.stderr)
        self.assertEqual(result.stdout if error else result.stderr, "")
        return json.loads(result.stderr if error else result.stdout)

    def search(self, *args, error=False):
        return self.cli(
            "search",
            "river & café",
            "--sources",
            "grimmory",
            "--limit",
            "1",
            *args,
            error=error,
        )

    def test_explicit_search_and_pagination(self):
        page = self.search()
        self.assertEqual(page["diagnostics"]["sources_ok"], ["grimmory"])
        self.assertEqual(page["next_offset"], 1)
        self.assertEqual(page["count_kind"], "unknown")
        self.assertIsNone(page["total_count"])
        (hit,) = page["hits"]
        self.assertEqual(hit["source"], "grimmory")
        self.assertEqual(hit["title"], "Rivers & Lakes")
        self.assertEqual(hit["authors"], ["Alex Example"])
        self.assertRegex(hit["hit_id"], r"^grimmory:[0-9a-f]{64}$")
        self.assertNotIn("open_paper", hit["next"])
        self.assertEqual(list(self.home.iterdir()), [self.config])
        self.body = FEED.replace('rel="next"', 'rel="self"').replace(
            "urn:book:42", "urn:book:43"
        )
        last = self.search("--offset", "1")
        self.assertFalse(last["has_more"])
        self.assertNotIn("next_offset", last)
        self.assertEqual(
            self.requests,
            [
                (
                    "/api/v1/opds/catalog",
                    {"q": ["river & café"], "size": ["1"], "page": [str(i)]},
                    True,
                )
                for i in (1, 2)
            ],
        )

    def federated(self, *args, error=False):
        return self.cli(
            "search",
            "river",
            "--sources",
            "paperseed,grimmory",
            "--corpus",
            str(self.home),
            "--per-source",
            "4",
            *args,
            error=error,
        )

    def federation_fixture(self):
        rows = [
            {"paper": {"metadata": {"id": f"{i:012x}", "title": title, "doi": doi}}}
            for i, (title, doi) in enumerate(
                [("River", None), ("River Atlas", "10.1234/ABC")]
            )
        ]
        (self.home / "corpus.json").write_text(json.dumps({"papers": rows}))
        self.body = """<feed xmlns="http://www.w3.org/2005/Atom"
            xmlns:dc="http://purl.org/dc/elements/1.1/">
            <entry><id>urn:booklore:book:9</id><title>Other River</title></entry>
            <entry><id>urn:booklore:book:8</id><title>Atlas</title>
            <dc:identifier>https://doi.org/10.1234/abc</dc:identifier></entry>
            <entry><id>urn:booklore:book:9</id><title>Other River</title></entry></feed>"""

    def test_search_deadline(self):
        self.configure(snapshots=True)
        self.federation_fixture()
        self.stall = True
        result = self.search("--timeout-ms", "150", error=True)
        self.assertEqual(result["error"], "timeout")
        page = self.federated("--timeout-ms", "150")
        self.assertEqual(page["total_count"], 2)
        self.assertEqual(
            page["diagnostics"]["sources_failed"],
            [{"source": "grimmory", "reason": "timeout"}],
        )
        self.assertEqual(len(self.requests), 2)
        self.assertFalse(self.cache.exists())

    def mcp_searches(self, *arguments):
        calls = [
            (
                "initialize",
                {
                    "protocolVersion": "2025-06-18",
                    "capabilities": {},
                    "clientInfo": {"name": "test", "version": "1"},
                },
            ),
            ("notifications/initialized", {}),
        ]
        for args in arguments:
            calls.append(
                (
                    "tools/call",
                    {"name": "search_papers", "arguments": {"query": "river", **args}},
                )
            )
        frames = [
            {"jsonrpc": "2.0", "method": method, "params": params, "id": i}
            for i, (method, params) in enumerate(calls)
        ]
        del frames[1]["id"]
        output = subprocess.check_output(
            [BINARY, "serve", "--allow-grimmory", "--corpus", self.home],
            input="".join(json.dumps(frame) + "\n" for frame in frames),
            text=True,
            cwd=self.home,
            env=self.env,
            timeout=10,
        )
        self.assertNotIn(self.password, output)
        return list(map(json.loads, output.splitlines()))[1:]

    @contextlib.contextmanager
    def interactive(self, sources=None):
        self.configure(snapshots=True)
        self.stall = True
        with subprocess.Popen(
            [BINARY, "serve", "--allow-grimmory", "--corpus", self.home],
            cwd=self.home,
            env=self.env,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            bufsize=0,
        ) as proc:
            if proc.stdin is None or proc.stdout is None:
                raise RuntimeError("Missing MCP pipes")
            writer, reader = proc.stdin, proc.stdout

            def send(method, key=None, **params):
                frame = {"jsonrpc": "2.0", "method": method, "params": params}
                if key is not None:
                    frame["id"] = key
                writer.write(json.dumps(frame).encode() + b"\n")

            def receive(key):
                self.assertTrue(
                    select.select([reader], [], [], 1.5)[0], "MCP response stalled"
                )
                reply = json.loads(reader.readline())
                self.assertEqual(reply["id"], key)
                return reply

            try:
                send(
                    "initialize",
                    0,
                    protocolVersion="2025-06-18",
                    capabilities={},
                    clientInfo={"name": "cancel-test", "version": "1"},
                )
                receive(0)
                send("notifications/initialized")
                send(
                    "tools/call",
                    1,
                    name="search_papers",
                    arguments={
                        "query": "river",
                        "sources": sources or ["grimmory"],
                        "timeout_ms": 60000,
                    },
                )
                self.assertTrue(self.started.wait(2))
                yield send, receive, proc
            finally:
                if proc.poll() is None:
                    proc.kill()

    def test_all_source_families(self):
        self.federation_fixture()
        snapshot = self.home / "snapshot"
        row = {"hash": "a" * 64, "title": "River notes", "text": "River study"}
        snapshot.write_text(json.dumps({"version": 1, "papers": [row]}))
        self.env.update(
            PAPERBRIDGE_PROVIDER_FIXTURE_PORT=str(urlsplit(self.url).port),
            PAPERBRIDGE_ALLOW_PROVIDERS="1",
            PAPERBRIDGE_RESEARCH_SNAPSHOT=str(snapshot),
        )
        args = {"sources": ["crossref", "grimmory", "paperseed", "research"]}
        (reply,) = self.mcp_searches(args)
        page = reply["result"]["structuredContent"]
        self.assertEqual(page["total_count"], 4)
        self.assertEqual(page["hits"][0]["hit_id"], "paperseed:000000000001")
        self.assertEqual(
            [p["source"] for p in page["hits"][0]["provenance"]],
            ["paperseed", "grimmory", "crossref"],
        )
        self.assertEqual(
            sorted((path, auth) for path, _, auth in self.requests),
            [("/api/v1/opds/catalog", True), ("/crossref/works", False)],
        )
        self.assertFalse(self.cache.exists())

    def test_router_cancel(self):
        with self.interactive() as (send, receive, _):
            send("notifications/cancelled", requestId=1)
            send("tools/call", 2, name="backend_info", arguments={})
            stats = receive(2)["result"]["structuredContent"]["request_router"]
            self.assertEqual(stats["attempts"], 1)
            self.assertEqual(stats["in_flight"], 0)
            self.assertEqual(stats["transport_failures"], 0)
            self.assertEqual(stats["last_event"]["component"], "grimmory")
            self.assertEqual(stats["last_event"]["origin"], self.url.split("/api/")[0])
            self.assertNotIn(self.password, json.dumps(stats))

    def test_mixed_cancel(self):
        self.federation_fixture()
        with self.interactive(["research", "paperseed", "grimmory"]) as (
            send,
            receive,
            _,
        ):
            send("notifications/cancelled", requestId=1)
            send("tools/call", 2, name="search_papers", arguments={"query": "river"})
            self.assertEqual(
                receive(2)["result"]["structuredContent"]["total_count"], 2
            )
            self.assertTrue(self.disconnected.wait(1))
            self.assertFalse(self.cache.exists())

    def test_cancel_and_reuse(self):
        with self.interactive() as (send, receive, _):
            send("notifications/cancelled", requestId="1")
            send("ping", "live")
            self.assertEqual(receive("live")["result"], {})
            self.assertFalse(self.disconnected.is_set())
            for key in range(2, 9):
                send(
                    "tools/call",
                    key,
                    name="search_papers",
                    arguments={"query": "queued"},
                )
            send("tools/call", 9, name="search_papers", arguments={"query": "extra"})
            self.assertEqual(receive(9)["error"]["code"], -32000)
            for key in range(2, 9):
                send("notifications/cancelled", requestId=key)
            send("notifications/cancelled", requestId=1)
            send(
                "tools/call",
                1,
                name="search_papers",
                arguments={"query": "replacement"},
            )
            page = receive(1)["result"]["structuredContent"]
            self.assertEqual(page["query"], "replacement")
            self.assertTrue(self.disconnected.wait(1))
            send("notifications/cancelled", requestId=1)
            send("ping", 2)
            self.assertEqual(receive(2)["result"], {})
        self.assertFalse(self.cache.exists())
        self.assertEqual(len(self.requests), 1)

    def test_cancel_completion_race(self):
        with self.interactive() as (send, receive, _):
            send("notifications/cancelled", requestId=1)
            for key in range(2, 22):
                send(
                    "tools/call",
                    key,
                    name="search_papers",
                    arguments={"query": "first"},
                )
                send("notifications/cancelled", requestId=key)
                send(
                    "tools/call",
                    key,
                    name="search_papers",
                    arguments={"query": "second"},
                )
                page = receive(key)["result"]["structuredContent"]
                if page["query"] == "first":
                    page = receive(key)["result"]["structuredContent"]
                self.assertEqual(page["query"], "second")
            send("ping", "done")
            receive("done")
        self.assertFalse(self.cache.exists())

    def test_cancel_on_eof(self):
        with self.interactive() as (_, _receive, proc):
            if proc.stdin is None or proc.stdout is None:
                self.fail("Missing MCP pipes")
            proc.stdin.close()
            self.assertEqual(proc.wait(timeout=2.5), 0)
            self.assertTrue(self.disconnected.wait(1))
            self.assertEqual(proc.stdout.read(), b"")

    def test_mcp_deadline(self):
        self.stall = True
        self.federation_fixture()
        invalid, remote, queued, mixed = self.mcp_searches(
            {"sources": ["grimmory"], "timeout_ms": 0},
            {"sources": ["grimmory"], "timeout_ms": 150},
            {"sources": ["grimmory"], "timeout_ms": 1},
            {"sources": ["paperseed", "grimmory"], "timeout_ms": 500},
        )
        self.assertEqual(invalid["error"]["code"], -32602)
        self.assertTrue(remote["result"]["isError"])
        self.assertEqual(remote["result"]["structuredContent"]["error"], "timeout")
        self.assertEqual(queued["result"]["structuredContent"]["error"], "timeout")
        page = mixed["result"]["structuredContent"]
        self.assertEqual(page["total_count"], 2)
        self.assertEqual(page["diagnostics"]["sources_failed"][0]["reason"], "timeout")
        self.assertEqual(len(self.requests), 2)

    def test_mcp_explicit_read_only(self):
        self.configure(snapshots=True)
        self.federation_fixture()
        local, remote, mixed, conflict, duplicate = self.mcp_searches(
            {"sources": ["paperseed"]},
            {"sources": ["grimmory"]},
            {"sources": ["paperseed", "grimmory"]},
            {"cache": "only", "sources": ["grimmory"]},
            {"sources": ["grimmory", "grimmory"]},
        )
        self.assertEqual(
            conflict["result"]["structuredContent"]["diagnostics"],
            {"sources_ok": ["paperseed"]},
        )
        self.assertEqual(duplicate["result"]["structuredContent"]["total_count"], None)
        self.assertEqual(local["result"]["structuredContent"]["total_count"], 2)
        self.assertFalse(remote["result"]["structuredContent"]["hits"][0]["next"])
        self.assertEqual(mixed["result"]["structuredContent"]["total_count"], 3)
        self.assertEqual([r[0] for r in self.requests], ["/api/v1/opds/catalog"] * 3)
        self.assertFalse(self.cache.exists())

    def test_federation(self):
        self.federation_fixture()
        page = self.federated()
        self.assertEqual(page["count_kind"], "candidate_window")
        self.assertEqual(page["total_count"], 3)
        self.assertEqual(
            [h["title"] for h in page["hits"]], ["River Atlas", "River", "Other River"]
        )
        best = page["hits"][0]
        self.assertEqual(best["ids"]["doi"], "10.1234/abc")
        self.assertEqual(best["hit_id"], "paperseed:000000000001")
        self.assertEqual([p["rank"] for p in best["provenance"]], [2, 2])
        self.assertEqual(best["provenance"][1]["grimmory_book_id"], "8")
        self.assertAlmostEqual(best["fusion_score"], 2 / 62)
        single = [self.federated("--limit", "1", "--offset", str(i)) for i in range(3)]
        self.assertEqual([p["hits"][0] for p in single], page["hits"])
        self.assertEqual(single[0]["next_offset"], 1)
        self.assertFalse(single[-1]["has_more"])
        self.assertTrue(
            all(q["page"] == ["1"] and q["size"] == ["4"] for _, q, _ in self.requests)
        )

    def test_federation_failures(self):
        self.federation_fixture()
        self.assertEqual(
            self.federated("--cache", "only", error=True)["error"], "invalid_input"
        )
        self.assertFalse(self.requests)
        self.status = 401
        page = self.federated()
        self.assertEqual(page["diagnostics"]["sources_ok"], ["paperseed"])
        self.assertEqual(
            page["diagnostics"]["sources_failed"],
            [{"source": "grimmory", "reason": "authentication_failed"}],
        )
        (self.home / "corpus.json").write_text('{"papers":{}}')
        self.assertEqual(self.federated(error=True)["error"], "sources_failed")
        self.status = 200
        page = self.federated()
        self.assertEqual(page["diagnostics"]["sources_ok"], ["grimmory"])
        self.assertEqual(
            page["diagnostics"]["sources_failed"][0]["reason"], "invalid_corpus"
        )
        self.assertEqual(len(page["hits"]), 2)

    def test_explicit_download(self):
        self.body = "PK\x00binary"
        self.mime = "application/epub+zip"
        dest = self.home / "book.epub"
        args = ("download", "--grimmory-book-id", "42", "--output", str(dest))
        self.assertEqual(self.cli(*args)["bytes"], len(self.body))
        self.assertEqual(dest.read_bytes(), self.body.encode())
        if os.name == "posix":
            self.assertEqual(dest.stat().st_mode & 0o777, 0o600)
        self.body = "replacement"
        self.assertEqual(self.cli(*args, error=True)["error"], "output_exists")
        self.assertEqual(dest.read_bytes(), b"PK\x00binary")
        self.assertEqual(self.requests, [("/api/v1/opds/42/download", {}, True)])

    def test_download_rejections(self):
        args = ("download", "--output", "book", "--grimmory-book-id")
        for invalid in ("0", "1/other", "9223372036854775808"):
            self.assertEqual(
                self.cli(*args, invalid, error=True)["error"], "invalid_input"
            )
        self.assertFalse(self.requests)
        for status, code in [
            (302, "source_unavailable"),
            (401, "authentication_failed"),
            (404, "not_found"),
            (200, "invalid_download"),
        ]:
            self.status = status
            self.assertEqual(self.cli(*args, "1", error=True)["error"], code)
        self.mime = "application/octet-stream"
        result = self.cli(*args, "1", "--max-bytes", "8", error=True)
        self.assertEqual(result["error"], "download_too_large")
        self.assertEqual(len(self.requests), 5)
        self.assertEqual(list(self.home.iterdir()), [self.config])

    def test_snapshot_reopens_offline_and_never_downloads(self):
        self.configure(snapshots=True)
        (hit,) = self.search()["hits"]
        self.assertIn("open_paper", hit["next"])
        for path in self.cache.rglob("*"):
            if path.is_file():
                self.assertNotIn(self.password.encode(), path.read_bytes())
                self.assertNotIn(b"do-not-emit", path.read_bytes())
        del self.env["PAPERBRIDGE_GRIMMORY_PASSWORD"]
        opened = self.cli("open", "--hit-id", hit["hit_id"])
        self.assertEqual(opened["metadata"]["title"], hit["title"])
        self.assertEqual(opened["resolved"]["hit_id"], hit["hit_id"])
        denied = self.cli(
            "open", "--hit-id", hit["hit_id"], "--want", "fulltext", error=True
        )
        self.assertEqual(denied["error"], "view_unavailable")
        self.assertEqual(len(self.requests), 1)

    def test_no_implicit_network(self):
        self.assertEqual(self.cli("search", "river")["hits"], [])
        self.assertEqual(
            self.search("--cache", "only", error=True)["error"], "invalid_input"
        )
        del self.env["PAPERBRIDGE_GRIMMORY_PASSWORD"]
        self.assertEqual(self.search(error=True)["error"], "missing_configuration")
        self.assertEqual(self.requests, [])

    def test_identity_is_scoped_to_catalog_user(self):
        first = self.search()["hits"][0]["hit_id"]
        self.assertEqual(first, self.search()["hits"][0]["hit_id"])
        self.env["PAPERBRIDGE_GRIMMORY_USERNAME"] = "second-reader"
        self.assertNotEqual(first, self.search()["hits"][0]["hit_id"])

    def test_nonlocal_plain_http_rejected_before_request(self):
        self.url = "http://example.invalid/api/v1/opds"
        self.configure()
        self.assertEqual(self.search(error=True)["error"], "invalid_config")
        self.assertEqual(self.requests, [])

    def test_redirect_is_not_followed(self):
        self.status = 302
        self.assertEqual(self.search(error=True)["error"], "source_unavailable")
        self.assertEqual(len(self.requests), 1)

    def test_empty_feed_does_not_create_snapshots(self):
        self.configure(snapshots=True)
        self.body = (
            '<feed xmlns="http://www.w3.org/2005/Atom"><title>Books</title></feed>'
        )
        page = self.search()
        self.assertEqual(page["hits"], [])
        self.assertFalse(page["has_more"])
        self.assertFalse(self.cache.exists())

    def test_failures_are_not_empty_results(self):
        self.status = 401
        self.body = self.password
        self.assertEqual(self.search(error=True)["error"], "authentication_failed")
        self.status = 200
        self.body = "<html>not a catalog</html>"
        self.assertEqual(self.search(error=True)["error"], "invalid_feed")
        self.assertEqual(len(self.requests), 2)


if __name__ == "__main__":
    unittest.main()
