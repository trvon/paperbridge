"""Real process checks for the C++ MCP server."""

import importlib
import json
import select
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from contextlib import contextmanager
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/dev"))
ref = importlib.import_module("reference_contract")
BINARY = ROOT / "target/cpp-debug/paperbridge-cpp"
if __name__ == "__main__" and len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    BINARY = Path(sys.argv.pop(1)).resolve()


def start(rpc):
    response = rpc(
        "initialize",
        protocolVersion="2025-06-18",
        capabilities={},
        clientInfo={"name": "test", "version": "1"},
    )
    rpc("notifications/initialized")
    return response["result"]


class Library(unittest.TestCase):
    @contextmanager
    def session(self, mode):
        with (
            importlib.import_module("library_fixture").library() as api,
            tempfile.TemporaryDirectory() as d,
        ):
            home = Path(d)
            env = ref.sandbox(home)
            env.update(
                PAPERBRIDGE_ALLOW_ZOTERO="1",
                PAPERBRIDGE_LOOPBACK_FIXTURE_KEY="fixture",
                PAPERBRIDGE_BACKEND_MODE=mode,
                PAPERBRIDGE_LOCAL_API_BASE=api.base + "/api",
                PAPERBRIDGE_CLOUD_API_BASE=api.base,
            )
            env["PAPERBRIDGE_PDFTOTEXT"] = shutil.which("pdftotext") or "/missing"
            with ref.server(BINARY, "full", home, env) as rpc:
                start(rpc)

                def search(**args):
                    return rpc("tools/call", name="search_items", arguments=args)[
                        "result"
                    ]["structuredContent"]

                yield api, search, rpc, home

    def test_items_arguments(self):
        with self.session("cloud") as (api, search, rpc, _home):

            def rejected(**args):
                return rpc("tools/call", name="search_items", arguments=args)["error"]

            everything = search()
            self.assertEqual(everything["count_kind"], "exact")
            self.assertEqual(everything["total_count"], 2)
            empty = dict.fromkeys(
                ("query", "q", "qmode", "item_type", "tag", "limit", "offset", "start")
            )
            self.assertEqual(search(**empty), everything)
            self.assertEqual(search(tag="", item_type=""), everything)
            self.assertEqual(search(query=""), {**everything, "query": ""})
            self.assertEqual(search(query=None, q="River")["query"], "River")
            page = search(offset=None, start=1, limit=1)
            self.assertEqual(page["hits"][0]["key"], "TEST2345")
            self.assertEqual(
                (page["count_kind"], page["total_count"]), ("unknown", None)
            )
            first = search(limit=1)
            self.assertEqual(
                (first["count_kind"], first["next_offset"]), ("unknown", 1)
            )
            for args in api.calls:
                self.assertFalse({"tag", "itemType", "qmode"} & args[1].keys())
            sent = len(api.calls)
            for limit in (0, 101):
                self.assertEqual(
                    rejected(limit=limit)["message"], "limit must be between 1 and 100."
                )
            for args in (
                {"limit": -1},
                {"limit": 1.0},
                {"offset": 2**32},
                {"start": "1"},
                {"query": 5},
                {"extra": 1},
                {"timeout_ms": 0},
                {"timeout_ms": 60001},
                {"timeout_ms": None},
                {"tag": "x" * 2049},
            ):
                with self.subTest(args=args):
                    err = rejected(**args)
                    self.assertEqual(err["code"], -32602)
                    self.assertEqual(err["data"]["reason"], err["message"])
                    self.assertFalse(err["data"]["retryable"])
                    self.assertLess(len(str(err)), 1000)
                    (action,) = err["data"]["recovery"]
                    ref.tool_result(rpc, action["tool"], **action["arguments"])
            self.assertEqual(len(api.calls), sent)

    def test_items_credentials(self):
        with (
            importlib.import_module("library_fixture").library() as api,
            tempfile.TemporaryDirectory() as d,
        ):
            home = Path(d)
            env = ref.sandbox(home)
            # A loopback cloud endpoint cannot inherit the configured key.
            env.update(
                PAPERBRIDGE_ALLOW_ZOTERO="1", PAPERBRIDGE_CLOUD_API_BASE=api.base
            )
            for profile in ("core", "full"):
                with ref.server(BINARY, profile, home, env) as rpc:
                    start(rpc)
                    result = rpc("tools/call", name="search_items", arguments={})[
                        "result"
                    ]
                    self.assertTrue(result["isError"])
                    body = result["structuredContent"]
                    self.assertEqual(body["error"], "library_disabled")
                    self.assertFalse(body["retryable"])
                    (action,) = body["recovery"]
                    info = ref.tool_result(rpc, action["tool"], **action["arguments"])
                    self.assertFalse(info["read_library"])
            self.assertFalse(api.calls)

    def test_items_failures(self):
        with self.session("cloud") as (api, _, rpc, _home):

            def failed(**args):
                result = rpc("tools/call", name="search_items", arguments=args)[
                    "result"
                ]
                self.assertTrue(result["isError"])
                body = result["structuredContent"]
                self.assertEqual(ref.decode(result["content"][0]["text"]), body)
                self.assertEqual(
                    set(body), {"error", "reason", "retryable", "try", "recovery"}
                )
                self.assertNotIn("River", str(body))
                return body

            for status, code, retryable in (
                (403, "library_unavailable", False),
                (404, "not_found", False),
                (500, "library_unavailable", False),
                (429, "rate_limited", True),
            ):
                api.status = status
                body = failed(query="private")
                self.assertEqual((body["error"], body["retryable"]), (code, retryable))
                self.assertNotIn("private", str(body))
            api.status = 200
            body = failed(q="slow", timeout_ms=80)
            self.assertEqual((body["error"], body["retryable"]), ("timeout", True))
            (action,) = body["recovery"]
            info = ref.tool_result(rpc, action["tool"], **action["arguments"])
            self.assertTrue(info["read_library"])
            self.assertFalse(info["write_basic"])

    def test_read_aloud(self):
        with self.session("cloud") as (api, _, rpc, home):
            direct = ref.tool_result(rpc, "prepare_vox_text", attachment_key="FILE2345")
            self.assertEqual(direct["source"], "attachment:FILE2345")
            self.assertEqual(direct["chunks"], ["Café ecology 🐟"])
            item = ref.tool_result(
                rpc, "prepare_item_for_vox", item_key="ABCD2345", max_chars_per_chunk=5
            )
            self.assertEqual(item["vox"]["chunks"], ["Café", "ecolo", "gy 🐟"])
            self.assertEqual(item["vox"]["source"], "item:ABCD2345/attachment:FILE2345")
            self.assertEqual(item["attachment"]["title"], "River PDF")
            self.assertEqual((item["indexed_pages"], item["total_pages"]), (1, 2))
            # Complete documents are chunked past the 32000-character page limit.
            long = "Water. " * 6000
            key = "0123456789ab"
            corpus = home / "corpus"
            text = corpus / "text" / key[:2] / f"{key.ljust(64, 'a')}.txt"
            text.parent.mkdir(parents=True)
            text.write_text(long)
            row = {
                "paper": {
                    "metadata": {"id": key, "title": "River notes"},
                    "file": {"hash": key.ljust(64, "a")},
                },
                "full_text_path": str(text),
            }
            (corpus / "corpus.json").write_text(json.dumps({"papers": [row]}))
            whole = ref.tool_result(rpc, "prepare_item_for_vox", item_key=key)
            self.assertEqual(" ".join(whole["vox"]["chunks"]), long.strip())
            self.assertEqual(whole["total_chars"], len(long))
            calls = len(api.calls)
            picked = ref.tool_result(rpc, "prepare_search_result_for_vox", q="River")
            self.assertEqual(picked["selected_item"]["item_type"], "cached_paper")
            self.assertEqual(picked["prepared"]["item_key"], key)
            self.assertEqual(len(api.calls), calls)
            fallback = ref.tool_result(
                rpc,
                "prepare_search_result_for_vox",
                q="zebra",
                tag="a+b",
                search_limit=1,
            )
            self.assertEqual(fallback["selected_item"]["key"], "ABCD2345")
            self.assertEqual(fallback["result_count"], 1)
            self.assertEqual(api.calls[calls][1]["tag"], ["a+b"])
            for name, args in (
                ("prepare_vox_text", {}),
                ("prepare_search_result_for_vox", {"q": " "}),
                ("prepare_search_result_for_vox", {"q": "River", "result_index": 9}),
                ("prepare_item_for_vox", {"item_key": key, "attachment_key": "X"}),
                (
                    "prepare_item_for_vox",
                    {"item_key": "ABCD2345", "attachment_key": "XXXX2345"},
                ),
            ):
                with self.subTest(name=name, args=args):
                    err = rpc("tools/call", name=name, arguments=args)["error"]
                    self.assertEqual(err["code"], -32602)
                    self.assertTrue(err["data"]["recovery"])
            late = rpc(
                "tools/call",
                name="prepare_search_result_for_vox",
                arguments={"q": "slow", "timeout_ms": 80},
            )["result"]["structuredContent"]
            self.assertEqual(late["error"], "timeout")

    def test_library_tree(self):
        with self.session("cloud") as (api, _, rpc, _home):
            for bad in ("sections[-2]", "metadata.unknown", "sections[1].text.foo"):
                self.assertEqual(
                    rpc(
                        "tools/call",
                        name="query_paper",
                        arguments={"item_key": "ABCD2345", "selector": bad},
                    )["error"]["code"],
                    -32602,
                )
            self.assertFalse(api.calls)
            tree = ref.tool_result(
                rpc,
                "get_paper_structure",
                item_key="ABCD2345",
                attachment_key="FILE2345",
            )
            self.assertEqual(tree["metadata"]["authors"], ["Fixture Author"])
            self.assertEqual(tree["source"]["kind"], "zotero_fulltext")
            self.assertEqual(tree["sections"][0]["text"], "A study.")
            self.assertEqual(tree["sections"][1]["text"], "Café ecology 🐟")

    def test_attachment_open(self):
        with self.session("cloud") as (api, _, rpc, _home):
            api.leading_notes = 100
            page = ref.tool_result(
                rpc,
                "open_paper",
                item_key="ABCD2345",
                want=["metadata", "fulltext"],
                max_chars=4,
            )
            self.assertEqual(
                page["resolved"], {"item_key": "ABCD2345", "attachment_key": "FILE2345"}
            )
            self.assertEqual(page["metadata"]["abstract_note"], "A st")
            self.assertEqual(page["fulltext"]["next_offset"], 5)
            self.assertEqual(page["fulltext"]["total_pages"], 2)
            self.assertEqual(len(api.calls), 4)
            self.assertEqual(
                ref.tool_result(
                    rpc, "get_pdf_text", attachment_key="FILE2345", offset=5
                )["content"],
                " ecology 🐟",
            )
            self.assertFalse(any(path.endswith("/file") for path, _, _ in api.calls))
            for args in (
                {"attachment_key": "BAD"},
                {
                    "item_key": "ABCD2345",
                    "attachment_key": "XXXX1234",
                    "want": ["fulltext"],
                },
                {"attachment_key": "FILE2345", "paper_id": "0123456789ab"},
            ):
                self.assertEqual(
                    rpc("tools/call", name="open_paper", arguments=args)["error"][
                        "code"
                    ],
                    -32602,
                )

    @unittest.skipUnless(shutil.which("pdftotext"), "requires pdftotext")
    def test_attachment_file(self):
        for mode in ("local", "cloud"):
            with self.session(mode) as (api, _, rpc, _home):
                api.no_index = True
                args = {"attachment_key": "FILE2345", "max_chars": 4}
                first = ref.tool_result(rpc, "get_pdf_text", **args)
                self.assertEqual(first["content"], "Café")
                result = ref.tool_result(
                    rpc,
                    "open_paper",
                    attachment_key="FILE2345",
                    want=["fulltext"],
                    offset=5,
                )
                self.assertEqual(result["fulltext"]["content"], " river ecology.")
                self.assertEqual(
                    result["content_provenance"]["origin"], "direct_pdf_text"
                )
                files = [h for path, _, h in api.calls if path.endswith("/file")]
                self.assertEqual(len(files), 2)
                for h in files:
                    self.assertNotIn("If-Modified-Since-Version", h)
                    self.assertEqual(
                        h.get("Zotero-API-Key"), "fixture" if mode == "cloud" else None
                    )
                api.file_mime = "text/html"
                failed = rpc("tools/call", name="get_pdf_text", arguments=args)[
                    "result"
                ]["structuredContent"]
                self.assertEqual(failed["error"], "invalid_response")
                api.stall_file = True
                timeout = rpc(
                    "tools/call",
                    name="get_pdf_text",
                    arguments={**args, "timeout_ms": 150},
                )["result"]["structuredContent"]
                self.assertEqual(timeout["error"], "timeout")

    def test_attachment_policy(self):
        with self.session("cloud") as (api, _, rpc, _home):
            api.no_index = True
            args = {"attachment_key": "FILE2345"}

            def failure(name):
                return rpc("tools/call", name=name, arguments=args)["result"][
                    "structuredContent"
                ]["error"]

            self.assertEqual(failure("get_item_fulltext"), "not_found")
            self.assertEqual(len(api.calls), 1)
            api.responses = [(403, {})]
            self.assertEqual(failure("get_pdf_text"), "library_unavailable")
            self.assertEqual(len(api.calls), 2)
            api.responses = [(404, {}), (307, {"Location": api.base + "/unexpected"})]
            self.assertEqual(failure("get_pdf_text"), "library_unavailable")
            self.assertEqual(len(api.calls), 4)
            api.file_body = b"Not a PDF"
            self.assertEqual(failure("get_pdf_text"), "invalid_response")
            data = ref.tool_result(rpc, "open_paper", attachment_key="FILE2345")
            self.assertEqual(data["metadata"]["parent_item"], "ABCD2345")
            self.assertEqual(data["resolved"], args)

    def test_versions(self):
        for mode in ("cloud", "local"):
            with (
                self.subTest(mode=mode),
                self.session(mode) as (api, search, rpc, home),
            ):
                conditional = "If-Modified-Since-Version"
                api.responses = [
                    (200, {"Last-Modified-Version": "9"}),
                    (304, {}),
                    (200, {"Last-Modified-Version": "12"}),
                    (304, {"Last-Modified-Version": "12"}),
                ]
                first = search(q="river")
                self.assertEqual(search(q="river"), first)
                search(q="river")
                self.assertEqual(search(q="river"), first)
                self.assertEqual(
                    [h.get(conditional) for _, _, h in api.calls],
                    [None, "9", "9", "12"],
                )
                api.responses = [(304, {"Last-Modified-Version": "13"})]
                self.assertEqual(search(q="river")["error"], "invalid_response")
                search(q="river")
                self.assertNotIn(conditional, api.calls[-1][2])
                api.responses = [(304, {})]
                self.assertEqual(
                    search(q="river", offset=1)["error"], "invalid_response"
                )
                self.assertNotIn(conditional, api.calls[-1][2])
                search()
                config = home / "config.toml"
                config.write_text(
                    config.read_text().replace("user_id=123", "user_id=456")
                )
                search()
                self.assertIn("/users/456/", api.calls[-1][0])
                self.assertNotIn(conditional, api.calls[-1][2])
                api.responses = [(200, {"Last-Modified-Version": "bad"}), (200, {})]
                search()
                search()
                self.assertNotIn(conditional, api.calls[-1][2])
                api.responses = [(200, {"Last-Modified-Version": "8"}), (304, {})]
                ref.tool_result(
                    rpc, "get_item_fulltext", attachment_key="FILE2345", max_chars=4
                )
                self.assertEqual(
                    ref.tool_result(
                        rpc, "get_item_fulltext", attachment_key="FILE2345", offset=5
                    )["content"],
                    " ecology 🐟",
                )
                self.assertEqual(api.calls[-1][2].get(conditional), "8")

    def test_cache_admission(self):
        with self.session("cloud") as (api, search, rpc, _):
            header = "If-Modified-Since-Version"
            self.assertIn("hits", search())
            api.responses = [(403, {})]
            self.assertEqual(search()["error"], "library_unavailable")
            self.assertEqual(api.calls[-1][2].get(header), "7")
            search()
            self.assertNotIn(header, api.calls[-1][2])
            # Parent succeeds, child fetch fails. Neither page may survive.
            api.responses = [
                (200, {"Last-Modified-Version": "21"}),
                (503, {"Retry-After": "2"}),
            ]
            rejected = rpc(
                "tools/call",
                name="get_item",
                arguments={"key": "ABCD2345", "timeout_ms": 600},
            )
            self.assertEqual(
                rejected["result"]["structuredContent"]["error"], "timeout"
            )
            ref.tool_result(rpc, "get_item", key="ABCD2345")
            self.assertNotIn(header, api.calls[-2][2])
            self.assertNotIn(header, api.calls[-1][2])
            for query in ("one", "two", "three", "four", "five", "one"):
                search(q=query)
            self.assertNotIn(header, api.calls[-1][2])

    def test_router(self):
        with self.session("cloud") as (api, search, rpc, _home):

            def snapshot():
                return ref.tool_result(rpc, "backend_info")["request_router"]

            initial = snapshot()
            self.assertIsNone(initial["last_event"])
            self.assertEqual(initial["components"], [])
            self.assertEqual(initial["requests"], 0)
            api.responses = [
                (429, {"Retry-After": "0"}),
                (503, {"Retry-After": "0"}),
                (200, {}),
            ]
            self.assertIn("hits", search(q="hidden-query"))
            stats = snapshot()
            self.assertEqual(stats, snapshot())
            self.assertEqual(stats["requests"], 1)
            self.assertEqual(stats["attempts"], len(api.calls))
            self.assertEqual(stats["retries"], 2)
            self.assertEqual(stats["rate_limited"], 2)
            self.assertEqual(stats["in_flight"], 0)
            event = stats["last_event"]
            self.assertEqual(event["origin"], api.base)
            self.assertEqual(event["request_id"], 1)
            self.assertEqual(event["attempt"], 3)
            self.assertEqual(event["status"], 200)
            self.assertGreaterEqual(event["cooldown_ms"], 150)
            self.assertNotIn("hidden-query", str(stats))
            self.assertNotIn("fixture", str(stats))
            api.status = 403
            self.assertIn("error", search())
            stats = snapshot()
            self.assertEqual(stats["transport_failures"], 0)
            self.assertEqual(stats["last_event"]["status"], 403)
            api.status = 200
            self.assertEqual(search(q="slow", timeout_ms=120)["error"], "timeout")
            stats = snapshot()
            self.assertEqual(stats["requests"], 3)
            self.assertEqual(stats["attempts"], 5)
            self.assertEqual(stats["transport_failures"], 1)
            self.assertEqual(stats["last_event"]["status"], 0)
            self.assertGreaterEqual(stats["last_event"]["ttfb_ms"], 80)
            (component,) = stats["components"]
            self.assertEqual(component["component"], "zotero")
            self.assertEqual(component["attempts"], 5)
            self.assertEqual(component["transport_failures"], 1)
            for name in ["queue", "ttfb"]:
                self.assertGreaterEqual(
                    component[f"total_{name}_ms"], component[f"max_{name}_ms"]
                )

    def test_rate_limits(self):
        for mode in ("local", "cloud"):
            with self.subTest(mode=mode), self.session(mode) as (api, search, _, _home):
                api.responses = [
                    (429, {"Retry-After": "0"}),
                    (503, {"Retry-After": "0"}),
                    (200, {"Backoff": "1"}),
                ]
                self.assertIn("hits", search())
                self.assertEqual(len(api.calls), 3)
                self.assertEqual(search(timeout_ms=60)["error"], "timeout")
                self.assertEqual(len(api.calls), 3)
                started = time.monotonic()
                self.assertIn("hits", search(timeout_ms=2500))
                self.assertGreater(time.monotonic() - started, 0.65)
                api.responses = [(429, {"Retry-After": "0"})] * 3
                self.assertEqual(search()["error"], "rate_limited")
                self.assertEqual(len(api.calls), 7)
                api.responses = [(429, {"Retry-After": "30"})]
                # Exhaustion left a 400 ms cooldown. No fourth immediate request.
                self.assertEqual(search(timeout_ms=100)["error"], "timeout")
                self.assertEqual(len(api.calls), 7)
                self.assertEqual(search(timeout_ms=1800)["error"], "timeout")
                self.assertEqual(search(timeout_ms=100)["error"], "timeout")
                self.assertEqual(len(api.calls), 8)

    def test_details(self):
        with (
            importlib.import_module("library_fixture").library() as api,
            tempfile.TemporaryDirectory() as d,
        ):
            home = Path(d)
            env = ref.sandbox(home)
            env.update(
                PAPERBRIDGE_ALLOW_ZOTERO="1",
                PAPERBRIDGE_BACKEND_MODE="local",
                PAPERBRIDGE_LOCAL_API_BASE=api.base + "/api",
            )
            with ref.server(BINARY, "core", home, env) as rpc:
                start(rpc)
                for name, args in (
                    importlib.import_module("mcp_parity").detail_probes().values()
                ):
                    self.assertEqual(
                        rpc("tools/call", name=name, arguments=args)["error"]["code"],
                        -32602,
                    )
                self.assertFalse(api.calls)
            with ref.server(BINARY, "full", home, env) as rpc:
                start(rpc)
                for name, args in [
                    ("get_item", {"key": "../items"}),
                    ("get_item_fulltext", {"attachment_key": "BAD"}),
                    ("list_collections", {"top_only": 1}),
                ]:
                    self.assertEqual(
                        rpc("tools/call", name=name, arguments=args)["error"]["code"],
                        -32602,
                    )
                self.assertFalse(api.calls)
                page = ref.tool_result(rpc, "list_collections", limit=1)
                child = ref.tool_result(
                    rpc, "list_collections", offset=page["next_offset"]
                )
                self.assertEqual(
                    child["hits"][0]["parent_collection"], page["hits"][0]["key"]
                )
                api.leading_notes = 100
                item = ref.tool_result(rpc, "get_item", key="ABCD2345")
                self.assertEqual(
                    [
                        p["start"]
                        for path, p, _ in api.calls
                        if path.endswith("/children")
                    ],
                    [["0"], ["100"]],
                )
                (attachment,) = item["attachments"]
                self.assertEqual(attachment["content_type"], "application/pdf")
                key = attachment["key"]
                first = ref.tool_result(
                    rpc, "get_item_fulltext", attachment_key=key, max_chars=4
                )
                second = ref.tool_result(
                    rpc,
                    "get_item_fulltext",
                    attachment_key=key,
                    offset=first["next_offset"],
                )
                self.assertEqual(
                    first["content"] + second["content"], "Café ecology 🐟"
                )
                self.assertNotIn("next_offset", second)
                for name, args in [
                    ("get_item", {"key": "MISS2345"}),
                    ("get_item_fulltext", {"attachment_key": "MISS2345"}),
                ]:
                    result = rpc("tools/call", name=name, arguments=args)["result"]
                    self.assertTrue(result["isError"])
                    self.assertNotIn("River ecology", str(result))
                    self.assertEqual(result["structuredContent"]["error"], "not_found")
                self.assertTrue(all("Zotero-API-Key" not in h for _, _, h in api.calls))

    def test_library_identifiers(self):
        with (
            importlib.import_module("library_fixture").library() as api,
            tempfile.TemporaryDirectory() as d,
        ):
            home = Path(d)
            env = ref.sandbox(home)
            env.update(
                PAPERBRIDGE_ALLOW_ZOTERO="1",
                PAPERBRIDGE_BACKEND_MODE="local",
                PAPERBRIDGE_LOCAL_API_BASE=api.base + "/api",
            )
            api.identity_data = {
                "ISBN": "0306406152",
                "url": "https://arxiv.org/abs/2401.01234v2",
            }
            with ref.server(BINARY, "core", home, env) as rpc:
                start(rpc)
                for args in [
                    {"doi": "10.1234/EXAMPLE"},
                    {"hit_id": "arxiv:2401.01234"},
                    {"isbn": "9780306406157"},
                    {"url": "https://arxiv.org/abs/2401.01234v2#here"},
                ]:
                    api.calls.clear()
                    out = ref.tool_result(
                        rpc,
                        "open_paper",
                        **args,
                        want=["metadata", "fulltext"],
                        max_chars=4,
                    )
                    self.assertEqual(out["resolved"]["item_key"], "ABCD2345")
                    self.assertEqual(out["fulltext"]["content"], "Café")
                    self.assertEqual(out["metadata_page"]["returned_chars"], 4)
                    self.assertEqual(
                        out["content_provenance"]["retrieval"], "zotero_backend"
                    )
                    self.assertEqual(api.calls[0][1]["qmode"], ["everything"])
                api.calls.clear()
                miss = ref.tool_result(rpc, "open_paper", doi="10.1234/different")
                self.assertEqual(miss["metadata_status"], "identifier_only")
                self.assertEqual(len(api.calls), 1)
                corpus = home / "corpus"
                corpus.mkdir(exist_ok=True)
                row = {
                    "paper": {
                        "metadata": {
                            "id": "123456789abc",
                            "doi": "10.1234/example",
                            "title": "Local record",
                        }
                    }
                }
                (corpus / "corpus.json").write_text(json.dumps({"papers": [row]}))
                api.calls.clear()
                local = ref.tool_result(rpc, "open_paper", doi="10.1234/example")
                self.assertEqual(local["metadata"]["title"], "Local record")
                self.assertFalse(api.calls)
                remote = ref.tool_result(
                    rpc, "open_paper", doi="10.1234/example", want=["fulltext"]
                )
                self.assertEqual(remote["resolved"]["source"], "zotero")
                api.changed = True
                api.calls.clear()
                result = rpc(
                    "tools/call",
                    name="open_paper",
                    arguments={"isbn": "9780306406157", "want": ["fulltext"]},
                )
                self.assertEqual(
                    result["result"]["structuredContent"]["error"], "identity_changed"
                )
                self.assertEqual(len(api.calls), 2)
                self.assertTrue(all("Zotero-API-Key" not in h for _, _, h in api.calls))
                api.responses = [(429, {"Retry-After": "4"})]
                api.calls.clear()
                result = rpc(
                    "tools/call",
                    name="open_paper",
                    arguments={"doi": "10.1234/different", "timeout_ms": 100},
                )
                self.assertEqual(
                    result["result"]["structuredContent"]["error"], "timeout"
                )
                self.assertEqual(len(api.calls), 1)

    def test_cancel_library(self):
        for mode in ("local", "cloud"):
            with self.subTest(mode=mode):
                self.cancel_library(mode)

    def cancel_library(self, mode):
        with (
            importlib.import_module("library_fixture").library() as api,
            tempfile.TemporaryDirectory() as d,
        ):
            home = Path(d)
            env = ref.sandbox(home)
            env.update(
                PAPERBRIDGE_ALLOW_ZOTERO="1",
                PAPERBRIDGE_BACKEND_MODE=mode,
                PAPERBRIDGE_PDFTOTEXT=shutil.which("pdftotext") or "/missing",
                PAPERBRIDGE_LOCAL_API_BASE=api.base + "/api",
                PAPERBRIDGE_LOOPBACK_FIXTURE_KEY="fixture",
                PAPERBRIDGE_CLOUD_API_BASE=api.base,
            )
            with subprocess.Popen(
                [BINARY, "serve"],
                cwd=home,
                env=env,
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                bufsize=0,
            ) as process:
                if process.stdin is None or process.stdout is None:
                    raise RuntimeError("Missing MCP pipes")
                writer, reader = process.stdin, process.stdout

                def send(method, key=None, **params):
                    frame = {"jsonrpc": "2.0", "method": method, "params": params}
                    if key is not None:
                        frame["id"] = key
                    writer.write(json.dumps(frame).encode() + b"\n")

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
                    api.no_index = True
                    api.stall_file = True
                    send(
                        "tools/call",
                        8,
                        name="open_paper",
                        arguments={"attachment_key": "FILE2345", "want": ["fulltext"]},
                    )
                    self.assertTrue(api.file_started.wait(2))
                    send("notifications/cancelled", requestId=8)
                    send("tools/call", 9, name="backend_info", arguments={})
                    self.assertTrue(select.select([reader], [], [], 1.5)[0])
                    reply = json.loads(reader.readline())
                    self.assertEqual(reply["id"], 9)
                    stats = reply["result"]["structuredContent"]["request_router"]
                    self.assertEqual(stats["in_flight"], 0)
                    self.assertEqual(stats["attempts"], 2)
                    self.assertEqual(stats["transport_failures"], 0)
                    api.file_started.clear()
                    send(
                        "tools/call",
                        10,
                        name="open_paper",
                        arguments={"doi": "10.1234/example", "want": ["fulltext"]},
                    )
                    self.assertTrue(api.file_started.wait(2))
                    send("notifications/cancelled", requestId=10)
                    send("tools/call", 11, name="backend_info", arguments={})
                    self.assertEqual(receive(), 11)
                    api.file_started.clear()
                    send(
                        "tools/call",
                        12,
                        name="query_paper",
                        arguments={
                            "item_key": "ABCD2345",
                            "selector": "sections[0].text",
                        },
                    )
                    self.assertTrue(api.file_started.wait(2))
                    send("notifications/cancelled", requestId=12)
                    send("tools/call", 13, name="backend_info", arguments={})
                    self.assertEqual(receive(), 13)
                    api.calls.clear()
                    api.started.clear()
                    send("tools/call", 1, name="search_items", arguments={"q": "slow"})
                    self.assertTrue(api.started.wait(2))
                    send("notifications/cancelled", requestId=1)
                    send("tools/call", 2, name="search_items", arguments={"q": "ready"})
                    self.assertEqual(receive(), 2)
                    self.assertEqual(len(api.calls), 2)
                    api.responses = [(429, {"Retry-After": "4"})]
                    api.started.clear()
                    send(
                        "tools/call", 3, name="search_items", arguments={"q": "limited"}
                    )
                    self.assertTrue(api.started.wait(2))
                    self.assertFalse(select.select([reader], [], [], 0.2)[0])
                    send("notifications/cancelled", requestId=3)
                    send("tools/call", 4, name="backend_info", arguments={})
                    self.assertEqual(receive(), 4)
                    send(
                        "tools/call",
                        5,
                        name="search_items",
                        arguments={"q": "ready", "timeout_ms": 100},
                    )
                    self.assertEqual(receive(), 5)
                    self.assertEqual(len(api.calls), 3)
                finally:
                    api.release.set()
                    process.kill()

    def test_routes(self):
        for mode in ("cloud", "local", "hybrid"):
            with (
                self.subTest(mode=mode),
                importlib.import_module("library_fixture").library() as api,
                tempfile.TemporaryDirectory() as d,
            ):
                home = Path(d)
                env = ref.sandbox(home)
                cfg = home / "config.toml"
                cfg.write_text(
                    cfg.read_text()
                    .replace("'cloud'", repr(mode))
                    .replace("http://127.0.0.1:1", api.base)
                    + f"local_api_base='{api.base}/api'\n"
                )
                with ref.server(BINARY, "core", home, env) as rpc:
                    start(rpc)
                    self.assertFalse(
                        ref.tool_result(rpc, "backend_info")["read_library"]
                    )
                    self.assertTrue(
                        rpc("tools/call", name="search_items", arguments={})["result"][
                            "isError"
                        ]
                    )
                    self.assertFalse(api.calls)
                env.update(
                    PAPERBRIDGE_ALLOW_ZOTERO="1",
                    PAPERBRIDGE_LOOPBACK_FIXTURE_KEY="fixture",
                )
                with ref.server(BINARY, "core", home, env) as rpc:
                    start(rpc)
                    info = ref.tool_result(rpc, "backend_info")
                    self.assertTrue(info["read_library"])
                    self.assertFalse(info["write_basic"])
                    self.assertFalse(api.calls)
                    page = ref.tool_result(
                        rpc,
                        "search_items",
                        q="Café & river",
                        limit=1,
                        item_type="book",
                        tag="a+b",
                    )
                    self.assertEqual(page["next_offset"], 1)
                    self.assertEqual(page["hits"][0]["creators"], ["Fixture Author"])
                    path, params, headers = api.calls[0]
                    self.assertEqual(
                        path, ("" if mode == "cloud" else "/api") + "/users/123/items"
                    )
                    self.assertEqual(
                        headers.get("Zotero-API-Key"),
                        "fixture" if mode == "cloud" else None,
                    )
                    self.assertEqual(headers.get("Zotero-API-Version"), "3")
                    self.assertEqual(params["tag"], ["a+b"])
                    self.assertEqual(params["q"], ["Café & river"])
                    self.assertEqual(params["itemType"], ["book"])
                    self.assertEqual(params["limit"], ["2"])
                    page = ref.tool_result(rpc, "search_items", start=1, limit=1)
                    self.assertFalse(page["has_more"])
                    self.assertEqual(page["hits"][0]["key"], "TEST2345")
                    failed = rpc(
                        "tools/call",
                        name="search_items",
                        arguments={"q": "slow", "timeout_ms": 80},
                    )
                    self.assertEqual(
                        failed["result"]["structuredContent"]["error"], "timeout"
                    )
                    api.release.set()


class Stdio(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.home = Path(tmp.name)
        self.env = {
            "HOME": tmp.name,
            "PAPERBRIDGE_PAPERSEED_CORPUS_ROOT": tmp.name,
            "PAPERBRIDGE_ALLOW_PROVIDERS": "0",
            "PAPERBRIDGE_ALLOW_ZOTERO": "0",
        }
        self.core = ref.decode(
            (ROOT / "tests/fixtures/research-contract.json").read_bytes()
        )["core"]
        self.hit = self.core["open"]["resolved"]["hit_id"]

    def seed_text(self, text):
        key = self.hit.split(":")[1]
        digest = key.ljust(64, "a")
        path = self.home / "text" / key[:2] / f"{digest}.txt"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)
        row = {
            "paper": {
                "metadata": {"id": key, "title": "River ecology"},
                "file": {"hash": digest},
            },
            "full_text_path": str(path),
        }
        (self.home / "corpus.json").write_text(json.dumps({"papers": [row]}))

    def test_document_tools(self):
        self.seed_text(
            "Abstract\n\nStudy.\n\nMethods\n\n" + "x" * 120 + "\n\nResults\n\nCafé."
        )
        key = self.hit.split(":")[1]
        with ref.server(BINARY, "core", self.home, self.env) as rpc:
            start(rpc)
            selected = ref.tool_result(
                rpc, "query_paper", item_key=key, selector="sections[1].text"
            )
            self.assertEqual(selected, {"value": "x" * 120})
            for name in ("get_paper_structure", "prepare_paper_for_skill"):
                self.assertEqual(
                    rpc("tools/call", name=name, arguments={"item_key": key})["error"][
                        "code"
                    ],
                    -32602,
                )
        with ref.server(BINARY, "full", self.home, self.env) as rpc:
            start(rpc)
            tree = ref.tool_result(rpc, "get_paper_structure", item_key=key)
            self.assertEqual(tree["sections"][1]["text"], selected["value"])
            self.assertNotIn("text_chars", tree["sections"][0])
            skill = ref.tool_result(rpc, "prepare_paper_for_skill", item_key=key)
            self.assertEqual(skill["name"], "river-ecology")
            self.assertIn("## Evaluation", skill["markdown"])
            self.assertIn("## Method", skill["markdown"])
            self.assertFalse((self.home / "SKILL.md").exists())

    def test_document_budget(self):
        key = self.hit.split(":")[1]
        self.seed_text("x" * 40000)
        with ref.server(BINARY, "full", self.home, self.env) as rpc:
            start(rpc)
            tree = ref.tool_result(rpc, "get_paper_structure", item_key=key)
            self.assertEqual(len(tree["sections"][0]["text"]), 40000)
            args = {"item_key": key, "selector": "sections[0].text"}
            value = ref.tool_result(rpc, "query_paper", **args)["value"]
            self.assertEqual(len(value), 40000)
        self.seed_text("Method\n" + "x" * 70000)
        with ref.server(BINARY, "full", self.home, self.env) as rpc:
            start(rpc)
            for name, extra in [
                ("query_paper", {"selector": "sections[0].text"}),
                ("get_paper_structure", {}),
                ("prepare_paper_for_skill", {}),
            ]:
                reply = rpc(
                    "tools/call", name=name, arguments={"item_key": key, **extra}
                )["result"]
                self.assertTrue(reply["isError"])
                self.assertEqual(
                    reply["structuredContent"]["error"], "response_too_large"
                )
                (step,) = reply["structuredContent"]["recovery"]
                self.assertEqual(step["tool"], "open_paper")
                page = ref.tool_result(rpc, "open_paper", **step["arguments"])
                self.assertTrue(page["structure_page"]["truncated"])
            self.assertEqual(
                ref.tool_result(
                    rpc, "query_paper", item_key=key, selector="metadata.title"
                ),
                {"value": "River ecology"},
            )
            page = ref.tool_result(
                rpc,
                "open_paper",
                paper_id=key,
                want=["structure"],
                selector="sections[0].text",
                max_chars=2,
            )
            self.assertEqual(page["structure_page"]["next_offset"], 2)

    def test_empty_structure(self):
        key = self.hit.split(":")[1]
        row = {
            "paper": {
                "metadata": {
                    "id": key,
                    "title": "Water",
                    "authors": ["Test"],
                    "year": 2020,
                }
            }
        }
        (self.home / "corpus.json").write_text(json.dumps({"papers": [row]}))
        with ref.server(BINARY, "full", self.home, self.env) as rpc:
            start(rpc)
            self.assertEqual(
                ref.tool_result(rpc, "get_paper_structure", item_key=key)["sections"],
                [],
            )
            self.assertEqual(
                ref.tool_result(
                    rpc, "query_paper", item_key=key, selector="metadata.authors[0]"
                ),
                {"value": "Test"},
            )

    def test_structure(self):
        self.seed_text(
            "Abstract\n\nNotes.\n\n1 Introduction\n\n"
            + "x" * 120
            + "Café.\n\n2 Methods\n\nMeasure."
        )
        with ref.server(BINARY, "core", self.home, self.env) as rpc:
            start(rpc)
            args = {"hit_id": self.hit, "want": ["structure"]}
            tool = next(
                t
                for t in rpc("tools/list")["result"]["tools"]
                if t["name"] == "open_paper"
            )
            dependency = tool["inputSchema"]["dependentSchemas"]["selector"]
            self.assertEqual(
                dependency["then"]["properties"]["want"]["contains"],
                {"const": "structure"},
            )
            outline = ref.tool_result(rpc, "open_paper", **args)
            sections = outline["structure"]["sections"]
            self.assertEqual(
                [s["id"] for s in sections], ["abstract", "introduction", "method"]
            )
            self.assertEqual(sections[1]["text"], "x" * 80)
            self.assertEqual(sections[1]["text_chars"], 125)
            self.assertEqual(
                outline["structure_page"]["omitted_fields"], ["sections[1].text"]
            )
            self.assertEqual(
                outline["structure_provenance"]["parser"], "heuristic_fulltext"
            )
            part = ref.tool_result(
                rpc,
                "open_paper",
                **args,
                selector="sections[1].text",
                offset=120,
                max_chars=4,
            )
            self.assertEqual(part["structure"], "Café")
            self.assertEqual(part["structure_page"]["next_offset"], 125)
            whole = ref.tool_result(rpc, "open_paper", **args, selector="sections[1]")
            self.assertEqual(whole["structure"]["text"], "x" * 120 + "Café.")
            self.assertIsNone(whole["structure_page"]["next_offset"])
            with_text = ref.tool_result(
                rpc,
                "open_paper",
                hit_id=self.hit,
                want=["structure", "fulltext"],
                selector="metadata.title",
                max_chars=4,
            )
            self.assertEqual(with_text["structure"], "Rive")
            self.assertEqual(with_text["fulltext"]["content"], "Abst")
        with ref.server(BINARY, "full", self.home, self.env) as rpc:
            start(rpc)
            tail = ref.tool_result(
                rpc, "open_paper", **args, selector="sections[1].text", offset=125
            )
            self.assertEqual(tail["structure"], ".")

    def test_structure_errors(self):
        self.seed_text(ref.TEXT)
        with ref.server(BINARY, "core", self.home, self.env) as rpc:
            start(rpc)
            for fields in (
                {"selector": "sections[-1]"},
                {"selector": "sections[2].text"},
                {"selector": "sections[0].unknown"},
                {"selector": "sections[0].text", "offset": 4},
                {"selector": "sections", "offset": 2},
                {"selector": "metadata.title", "want": ["metadata"]},
                {"selector": "sections[999999999999999999999]"},
            ):
                reply = rpc(
                    "tools/call",
                    name="open_paper",
                    arguments={"hit_id": self.hit, "want": ["structure"], **fields},
                )
                self.assertEqual(reply["error"]["code"], -32602)

    def test_chapter(self):
        self.seed_text(
            "Preface.\nCHAPTER 1 - River\nCafé water.\nChapter 2: Forest\nTrees."
        )
        with ref.server(BINARY, "core", self.home, self.env) as rpc:
            start(rpc)
            toc = ref.tool_result(rpc, "open_paper", hit_id=self.hit, want=["toc"])
            self.assertEqual(
                [ch["title"] for ch in toc["toc"]["chapters"]], ["River", "Forest"]
            )
            self.assertNotIn("fulltext", toc)
            first = ref.tool_result(
                rpc,
                "open_paper",
                hit_id=self.hit,
                chapter=1,
                want=["chapter", "metadata", "chunks"],
                max_chars=22,
                max_chars_per_chunk=5,
            )
            self.assertEqual(first["fulltext"]["content"], "CHAPTER 1 - River\nCafé")
            self.assertEqual(first["chunks_page"]["next_offset"], 23)
            self.assertIn("metadata", first)
            self.assertTrue(all(len(c) <= 5 for c in first["chunks"]["chunks"]))
        with ref.server(BINARY, "full", self.home, self.env) as rpc:
            start(rpc)
            rest = ref.tool_result(
                rpc,
                "open_paper",
                hit_id=self.hit,
                chapter=1,
                want=["chunks"],
                offset=23,
            )
            self.assertNotIn("fulltext", rest)
            self.assertTrue(rest["chunks"]["chunks"][-1].endswith("water."))
            self.assertIsNone(rest["chunks_page"]["next_offset"])
            for fields in (
                {"want": ["chapter"]},
                {"chapter": 2, "want": ["metadata"]},
                {"chapter": 3, "want": ["chapter"]},
                {"chapter": 1, "want": ["chunks"], "offset": 22},
                {"want": ["chunks"], "max_chars_per_chunk": 0},
            ):
                reply = rpc(
                    "tools/call",
                    name="open_paper",
                    arguments={"hit_id": self.hit, **fields},
                )
                self.assertEqual(reply["error"]["code"], -32602)

    def test_chunks_only(self):
        self.seed_text(ref.TEXT)
        with ref.server(BINARY, "core", self.home, self.env) as rpc:
            start(rpc)
            page = ref.tool_result(
                rpc, "open_paper", hit_id=self.hit, want=["chunks", "toc"], max_chars=4
            )
            self.assertEqual(page["toc_status"], "failed")
            self.assertEqual(page["chunks"]["chunks"], ["Café"])
            self.assertEqual(page["chunks_page"]["next_offset"], 5)
            self.assertNotIn("fulltext", page)

    def test_read(self):
        self.seed_text(ref.TEXT)
        key = self.hit.split(":")[1]
        cli = subprocess.check_output(
            [
                BINARY,
                "--json",
                "papers",
                "search",
                "ecology",
                "--cache",
                "only",
                "--limit",
                "1",
            ],
            env=self.env,
            timeout=5,
        )
        with ref.server(BINARY, "core", self.home, self.env) as rpc:
            init = start(rpc)
            self.assertEqual(init["protocolVersion"], self.core["protocol"])
            self.assertIn("tools", init["capabilities"])
            tools = {t["name"]: t for t in rpc("tools/list")["result"]["tools"]}
            self.assertEqual(
                set(tools),
                {
                    "search_papers",
                    "open_paper",
                    "backend_info",
                    "search_items",
                    "resolve_doi",
                    "query_paper",
                },
            )
            for tool in tools.values():
                self.assertTrue(tool["annotations"]["readOnlyHint"])
                if tool["name"] == "backend_info":
                    self.assertEqual(
                        tool["inputSchema"],
                        {
                            "$schema": "https://json-schema.org/draft/2020-12/schema",
                            "type": "object",
                        },
                    )
                elif tool["name"] == "resolve_doi":
                    # Rust accepts and ignores unknown resolver arguments.
                    self.assertNotIn("additionalProperties", tool["inputSchema"])
                else:
                    self.assertFalse(tool["inputSchema"]["additionalProperties"])
                self.assertEqual(tool["outputSchema"]["type"], "object")
            self.assertEqual(
                tools["open_paper"]["inputSchema"]["properties"]["max_chars"][
                    "maximum"
                ],
                32000,
            )
            page = ref.tool_result(
                rpc, "search_papers", query="ecology", cache="only", limit=1
            )
            self.assertEqual(page, ref.decode(cli))
            self.assertEqual(page["hits"][0]["hit_id"], self.hit)
            self.assertEqual(page["diagnostics"], self.core["search"]["diagnostics"])
            self.assertEqual(page["hits"][0]["next"], ["open_paper"])
            self.assertEqual(
                page["hits"][0]["match"], self.core["search"]["hits"][0]["match"]
            )
            self.assertEqual(
                ref.tool_result(
                    rpc, "search_papers", q=" ecology ", cache="only", limit=1
                ),
                page,
            )
            explicit = ref.tool_result(
                rpc,
                "search_papers",
                query="ecology",
                q="ignored",
                cache="only",
                sources=["paperseed"],
                limit_per_source=1,
                offset=1,
            )
            self.assertEqual(explicit["diagnostics"], {"sources_ok": ["paperseed"]})
            self.assertEqual(explicit["total_count"], 1)
            self.assertEqual(explicit["hits"], [])
            body = ref.tool_result(
                rpc, "open_paper", hit_id=self.hit, want=["fulltext"], max_chars=4
            )
            self.assertEqual(body, self.core["open"])
            both = ref.tool_result(
                rpc,
                "open_paper",
                hit_id=self.hit,
                want=["fulltext", "metadata"],
                max_chars=4,
            )
            self.assertEqual(both["metadata"]["title"], "Rive")
            self.assertEqual(both["fulltext"], body["fulltext"])
            self.assertEqual(both["metadata_page"]["total_chars"], 13)
            end = ref.tool_result(
                rpc, "open_paper", hit_id=self.hit, want=["fulltext"], offset=99
            )
            self.assertEqual(end["fulltext"]["offset"], len(ref.TEXT.encode()))
            self.assertEqual(end["fulltext"]["content"], "")
            failure = rpc(
                "tools/call",
                name="open_paper",
                arguments={"hit_id": self.hit, "want": ["typo"]},
            )["error"]
            (retry,) = failure["data"]["recovery"]
            self.assertEqual(retry, {"tool": "backend_info", "arguments": {}})
            info = ref.tool_result(rpc, retry["tool"], **retry["arguments"])
            self.assertIn("read_library", info)
            reopened = ref.tool_result(
                rpc, "open_paper", hit_id=self.hit, want=["metadata"]
            )
            self.assertEqual(reopened["metadata"]["title"], "River ecology")
            rest = ref.tool_result(
                rpc, "open_paper", paper_id=key, want=["fulltext"], offset=5
            )
            self.assertEqual("Café" + rest["fulltext"]["content"], ref.TEXT)
            self.assertEqual(
                ref.tool_result(rpc, "open_paper", hit_id=self.hit)["metadata"][
                    "title"
                ],
                "River ecology",
            )

    def test_metadata_budget(self):
        key = self.hit.split(":")[1]
        row = {
            "paper": {
                "metadata": {
                    "id": key,
                    "title": "Water",
                    "authors": ["Café Δ", "Bob"],
                    "year": 2024,
                    "doi": "10.1234/test",
                },
                "file": {"mime": "text/plain"},
            }
        }
        (self.home / "corpus.json").write_text(json.dumps({"papers": [row]}))
        with ref.server(BINARY, "core", self.home, self.env) as rpc:
            start(rpc)
            data = ref.tool_result(rpc, "open_paper", paper_id=key, max_chars=4)
            self.assertEqual(data["metadata"]["authors"], ["Café", ""])
            self.assertEqual(data["metadata"]["doi"], "10.1234/test")
            self.assertEqual(data["metadata"]["title"], "")
            page = data["metadata_page"]
            self.assertEqual(page["returned_chars"], 4)
            self.assertEqual(page["total_chars"], 28)
            self.assertTrue(page["truncated"])
            self.assertEqual(
                page["omitted_fields"],
                [
                    "metadata.authors[0]",
                    "metadata.authors[1]",
                    "metadata.mime",
                    "metadata.title",
                    "metadata.year",
                ],
            )

    def test_disabled_attachments(self):
        with ref.server(BINARY, "full", self.home, self.env) as rpc:
            start(rpc)
            for name, args in [
                ("open_paper", {"item_key": "ABCD2345"}),
                ("get_pdf_text", {"attachment_key": "FILE2345"}),
            ]:
                result = rpc("tools/call", name=name, arguments=args)["result"][
                    "structuredContent"
                ]
                self.assertEqual(result["error"], "library_disabled")

    def test_errors(self):
        with ref.server(BINARY, "core", self.home, self.env) as rpc:
            self.assertIn("error", rpc("tools/list"))
            start(rpc)
            self.assertEqual(rpc("bogus")["error"]["code"], -32601)
            for name, args in [
                ("download", {}),
                ("search_papers", {"query": "x", "limit": True}),
                ("search_papers", {"query": "x", "sources": ["grimmory"]}),
                ("search_papers", {"query": "x", "limit": -1}),
                ("open_paper", {"hit_id": self.hit, "want": ["typo"]}),
                ("open_paper", {"hit_id": self.hit, "audit_jsonl": "write.jsonl"}),
                ("open_paper", {"hit_id": self.hit, "paper_id": "000000000001"}),
                ("open_paper", {"hit_id": self.hit, "max_chars": 32001}),
            ]:
                self.assertEqual(
                    rpc("tools/call", name=name, arguments=args)["error"]["code"],
                    -32602,
                )
            for extra in ({}, {"want": ["typo"]}):
                err = rpc(
                    "tools/call",
                    name="open_paper",
                    arguments={"hit_id": self.hit, **extra},
                )["error"]
                self.assertEqual(err["code"], -32602)
                self.assertEqual(err["data"]["error"], "invalid_input")
                self.assertEqual(err["data"]["reason"], err["message"])
                self.assertTrue(err["data"]["try"])
                (action,) = err["data"]["recovery"]
                self.assertEqual(action, {"tool": "backend_info", "arguments": {}})
                info = ref.tool_result(rpc, action["tool"], **action["arguments"])
                self.assertFalse(info["read_library"])
            for unsafe in ("x" * 4096, "private\\nvalue", "private@example.org"):
                err = rpc(
                    "tools/call",
                    name="open_paper",
                    arguments={"hit_id": self.hit, "want": [unsafe]},
                )["error"]
                self.assertNotIn("private", str(err))
                self.assertLess(len(str(err)), 1000)
            self.assertEqual(
                ref.tool_result(rpc, "search_papers", query="x")["hits"], []
            )
            self.assertEqual(rpc("ping")["result"], {})
        self.assertFalse(list(self.home.iterdir()))

    def test_source_access(self):
        article = "https://Example.org/article?x=1&y=a b"
        target = "https://example.org/article?x=1&y=a%20b"
        encoded = "https%3A%2F%2Fexample.org%2Farticle%3Fx%3D1%26y%3Da%2520b"
        proxy = "https://login.proxy.example.edu/login"
        athens = "https://go.openathens.net/redirector/example.edu?url="
        resolver = "https://resolver.example.edu/openurl?inst=1"

        def access(env, **args):
            env = {f"PAPERBRIDGE_INSTITUTION_{k}": v for k, v in env.items()}
            # Asks nobody. providers.py checks the lookups.
            env["PAPERBRIDGE_ALLOW_PROVIDERS"] = "0"
            with ref.server(BINARY, "full", self.home, {**self.env, **env}) as rpc:
                start(rpc)
                reply = rpc("tools/call", name="resolve_source_access", arguments=args)
                if "error" in reply:
                    self.assertEqual(reply["error"]["code"], -32602)
                    return reply["error"]["message"]
                return reply["result"]["structuredContent"]

        plain = access({}, url=article)
        self.assertEqual((plain["mode"], plain["selected_url"]), ("off", target))
        self.assertFalse(plain["authentication_required"])
        # Off ignores configured endpoints.
        off = {"ACCESS_MODE": "off", "GATEWAY_URL": proxy}
        self.assertEqual(access(off, url=article), plain)
        for gateway, kind, expected in (
            (proxy + "?url=", "ezproxy", f"{proxy}?url={target}"),
            (proxy, "ezproxy", f"{proxy}?url={target}"),
            (proxy + "?qurl=", "ezproxy", f"{proxy}?qurl={encoded}"),
            (athens, "open_athens", athens + encoded),
        ):
            for field in ("GATEWAY_URL", "ACCESS_URL"):
                env = {"ACCESS_MODE": "prefer", field: gateway}
                out = access(env, url=article)
                self.assertEqual(out["selected_url"], expected)
                self.assertEqual(out["gateway"], kind)
                self.assertTrue(out["authentication_required"])
        both = {
            "ACCESS_MODE": "fallback",
            "RESOLVER_URL": resolver,
            "GATEWAY_URL": proxy,
        }
        out = access(both, doi="doi:10.1234/RIVER")
        link = f"{resolver}&url_ver=Z39.88-2004&rft_id=info%3Adoi%2F10.1234%2Friver"
        self.assertEqual(out["selected_url"], link)
        self.assertEqual(out["target_url"], "https://doi.org/10.1234/river")
        self.assertEqual(out["holdings_status"], "not_checked")
        self.assertEqual(
            [o["provider"] for o in out["access_options"]],
            ["OpenURL resolver", "EZproxy"],
        )
        for bad in (
            {"ACCESS_MODE": "always"},
            {"ACCESS_MODE": "prefer", "RESOLVER_URL": "http://resolver.example.edu"},
            {
                "ACCESS_MODE": "prefer",
                "GATEWAY_URL": "https://u:secret@proxy.edu/login",
            },
            {"ACCESS_MODE": "prefer", "GATEWAY_URL": resolver},
        ):
            out = access(bad, url=article)
            self.assertEqual(out["error"], "invalid_config")
            self.assertNotIn("secret", str(out))
        for args in (
            {},
            {"url": article, "doi": "10.1234/river"},
            {"doi": "bad"},
            {"url": "nope"},
            {"url": "file:///etc/hosts"},
            {"url": "https://user:secret@example.org/"},
        ):
            self.assertNotIn("secret", access({}, **args))

    def test_search_arguments(self):
        self.seed_text("Café water.")
        with ref.server(BINARY, "core", self.home, self.env) as rpc:
            start(rpc)
            for args, reason in (
                ({}, "query (or q) is required"),
                ({"query": None}, "query (or q) is required"),
                ({"q": " "}, "query must not be empty"),
                ({"query": "", "q": "River"}, "query must not be empty"),
                ({"q": "x" * 2049}, "2048"),
                ({"q": "x", "limit": 0}, "limit must be between 1 and 50."),
                ({"q": "x", "limit": 51}, "limit must be between 1 and 50."),
                ({"q": "x", "limit_per_source": 0}, "between 1 and 200."),
                ({"q": "x", "cache": "sometimes"}, "Invalid tool arguments"),
                ({"q": "x", "sources": ["paperseed", 1]}, "Invalid tool arguments"),
                ({"q": "x", "per_source": 5}, "Invalid tool arguments"),
            ):
                with self.subTest(args=str(args)[:60]):
                    err = rpc("tools/call", name="search_papers", arguments=args)
                    self.assertIn(reason, err["error"]["message"])
            page = ref.tool_result(rpc, "search_papers", q="River", cache="only")
            fields = ("limit", "offset", "sources", "detail", "abstract_max_chars")
            unset = dict.fromkeys((*fields, "query", "limit_per_source", "timeout_ms"))
            again = ref.tool_result(
                rpc, "search_papers", **{**unset, "q": "River", "cache": "only"}
            )
            self.assertEqual(again, page)
            for names in ([], ["paperseed", "cache", "local_cache"], ["crossref"]):
                page = ref.tool_result(
                    rpc, "search_papers", q="River", cache="only", sources=names
                )
                self.assertEqual(page["diagnostics"], {"sources_ok": ["paperseed"]})

    def test_open_arguments(self):
        self.seed_text("Café water.")
        with ref.server(BINARY, "core", self.home, self.env) as rpc:
            start(rpc)

            def rejected(**args):
                err = rpc("tools/call", name="open_paper", arguments=args)["error"]
                self.assertEqual(err["code"], -32602)
                (action,) = err["data"]["recovery"]
                ref.tool_result(rpc, action["tool"], **action["arguments"])
                return err["message"]

            plain = ref.tool_result(rpc, "open_paper", hit_id=self.hit)
            unset = dict.fromkeys(("doi", "want", "offset", "max_chars", "chapter"))
            for args in (unset, {"want": []}, {"want": ["metadata", "metadata"]}):
                self.assertEqual(
                    ref.tool_result(rpc, "open_paper", hit_id=self.hit, **args), plain
                )
            missing = rejected()
            self.assertIn("open_paper requires hit_id", missing)
            for args in ({"hit_id": None}, {"hit_id": "bogus"}, {"hit_id": "foo:1"}):
                self.assertEqual(rejected(**args), missing)
            self.assertIn("must not be empty", rejected(hit_id=self.hit, doi=""))
            self.assertIn("exactly one", rejected(hit_id=self.hit, isbn="1"))
            for args, reason in (
                ({"max_chars": 32001}, "between 1 and 32000"),
                ({"max_chars_per_chunk": 0}, "between 1 and 32000"),
                ({"selector": "metadata.title"}, "selector requires want"),
                ({"chapter": 1}, "did not include"),
                ({"want": ["chapter"]}, "requires specifying which chapter"),
                ({"want": ["chapter"], "chapter": 0}, "Chapter 0 was not found"),
            ):
                self.assertIn(reason, rejected(hit_id=self.hit, **args))
            tree = ref.tool_result(
                rpc,
                "query_paper",
                item_key=self.hit.split(":")[1],
                selector="",
                attachment_key=None,
            )["value"]
            self.assertEqual(tree["sections"][0]["text"], "Café water.")

    def test_lookup_descriptors(self):
        golden = ref.decode(
            (ROOT / "tests/fixtures/research-contract.json").read_bytes()
        )
        for profile in ("core", "full"):
            with (
                self.subTest(profile=profile),
                ref.server(BINARY, profile, self.home, self.env) as rpc,
            ):
                start(rpc)
                tools = {t["name"]: t for t in rpc("tools/list")["result"]["tools"]}
                gates = {
                    "search_items": "configured Zotero library",
                    "resolve_doi": "allow_providers",
                    "open_paper": "allow_providers",
                    "search_papers": "allow_providers",
                    "get_item": "configured Zotero library",
                    "fetch_paper": "allow_browser = true",
                }
                for name, tool in tools.items():
                    self.assertIn(gates.get(name, ""), tool["description"])
                    # Two schema-level differences: a time budget, and an honest
                    # read-only hint where Rust may write to its cache.
                    if name not in (
                        "backend_info",
                        "search_papers",
                        "resolve_source_access",
                    ):
                        budget = tool["inputSchema"]["properties"].pop("timeout_ms")
                        longest = 300000 if name == "fetch_paper" else 60000
                        self.assertEqual(
                            (budget["minimum"], budget["maximum"]), (1, longest)
                        )
                    writer = name.split("_")[0] in ("create", "update", "delete")
                    reads = not writer and name != "fetch_paper"
                    self.assertIs(tool["annotations"]["readOnlyHint"], reads)
                    if writer:
                        self.assertIn("allow_writes = true", tool["description"])
                    parts = [
                        tool[k] for k in ("inputSchema", "outputSchema", "annotations")
                    ]
                    prints = [
                        ref.fingerprint(
                            [*parts[:2], {**parts[2], "readOnlyHint": writes}]
                        )
                        for writes in (True, False)
                    ]
                    self.assertIn(golden[profile]["tools"][name], prints, name)
                result = rpc("tools/call", name="search_items", arguments={})["result"]
                self.assertTrue(result["isError"])
                body = result["structuredContent"]
                self.assertEqual(body["error"], "library_disabled")
                self.assertIn("allow_zotero = true", body["reason"])
                (action,) = body["recovery"]
                info = ref.tool_result(rpc, action["tool"], **action["arguments"])
                self.assertFalse(info["read_library"])

    def test_profiles(self):
        guide = (ROOT / "docs/skill.md").read_text()
        for profile in ("core", "full"):
            with (
                self.subTest(profile=profile),
                ref.server(BINARY, profile, self.home, self.env) as rpc,
            ):
                self.assertEqual(
                    start(rpc)["capabilities"], {"tools": {}, "prompts": {}}
                )
                prompts = rpc("prompts/list")["result"]["prompts"]
                self.assertEqual([p["name"] for p in prompts], ["paperbridge_skill"])
                result = rpc("prompts/get", name="paperbridge_skill")["result"]
                self.assertEqual(
                    result["messages"],
                    [{"role": "user", "content": {"type": "text", "text": guide}}],
                )
                self.assertEqual(
                    rpc("prompts/get", name="missing")["error"]["code"], -32602
                )
                tools = {t["name"]: t for t in rpc("tools/list")["result"]["tools"]}
                self.assertEqual("prepare_vox_text" in tools, profile == "full")
                info = tools["backend_info"]
                self.assertTrue(info["annotations"]["idempotentHint"])
                self.assertEqual(info["outputSchema"]["title"], "BackendInfo")
                self.assertEqual(
                    ref.tool_result(rpc, "backend_info", extra=1),
                    ref.tool_result(rpc, "backend_info"),
                )
                for name in (
                    ["fake", "prepare_vox_text"] if profile == "core" else ["fake"]
                ):
                    failure = rpc("tools/call", name=name, arguments={"text": "hidden"})
                    self.assertEqual(failure["error"]["code"], -32602)
                    self.assertEqual(failure["error"]["message"], "tool not found")
        self.assertFalse(list(self.home.iterdir()))

    def test_vox(self):
        with ref.server(BINARY, "full", self.home, self.env) as rpc:
            start(rpc)
            name = "prepare_vox_text"
            tool = next(
                t for t in rpc("tools/list")["result"]["tools"] if t["name"] == name
            )
            self.assertIn("attachment_key", tool["inputSchema"]["properties"])
            self.assertTrue(tool["annotations"]["readOnlyHint"])
            empty = ref.tool_result(rpc, name, text="", attachment_key="FILE2345")
            self.assertEqual(empty["chunk_count"], 0)
            disabled = rpc(
                "tools/call", name=name, arguments={"attachment_key": "FILE2345"}
            )["result"]["structuredContent"]
            self.assertEqual(disabled["error"], "library_disabled")
            for text, limit, chunks in [
                ("  \t\n ", 2, []),
                ("Café 🍵", 0, ["C", "a", "f", "é", "🍵"]),
                ("A\u00a0test\u2003two\u2028yes", 22, ["A test two yes"]),
                ("aa bbbbbbb c", 5, ["aa", "bbbbb", "bb c"]),
                (
                    "Café  one. Two and three. Yay!",
                    23,
                    ["Café one.", "Two and three. Yay!"],
                ),
                ("foo.bar;hey!! 1.23", 80, ["foo. bar; hey! ! 1. 23"]),
                ("this is a test. xy.", 9, ["this is a", "test.", "xy."]),
                ("e\u0301 b", 2, ["e\u0301", "b"]),
            ]:
                payload = ref.tool_result(
                    rpc,
                    name,
                    text=text,
                    max_chars_per_chunk=limit,
                    source_label=" demo ",
                )
                self.assertEqual(
                    payload,
                    {"source": " demo ", "chunk_count": len(chunks), "chunks": chunks},
                )
            default = ref.tool_result(rpc, name, text="a" * 1201)
            self.assertEqual(default["source"], "manual-text")
            self.assertEqual(default["chunks"], ["a" * 1200, "a"])
            for args in (
                {},
                {"text": None, "attachment_key": None},
                {"attachment_key": 5},
                {"text": "x", "max_chars_per_chunk": -1},
                {"text": "x", "max_chars_per_chunk": True},
            ):
                self.assertEqual(
                    rpc("tools/call", name=name, arguments=args)["error"]["code"],
                    -32602,
                )
        self.assertFalse(list(self.home.iterdir()))

    def test_frames(self):
        data = (
            b"bad\n"
            + b"x" * 1048577
            + b'\n{"jsonrpc":"2.0","method":"ping","id":"ok"}\n'
        )
        result = subprocess.run(
            [BINARY, "serve"],
            input=data,
            env=self.env,
            timeout=5,
            capture_output=True,
            check=True,
        )
        self.assertFalse(result.stderr)
        bad, large, pong = map(ref.decode, result.stdout.splitlines())
        self.assertEqual(bad["error"]["code"], -32700)
        self.assertIn("error", large)
        self.assertEqual(pong, {"jsonrpc": "2.0", "id": "ok", "result": {}})


if __name__ == "__main__":
    unittest.main()
