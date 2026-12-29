"""Paper structure from a stand-in GROBID service."""

import importlib
import os
import socket
import sys
import tempfile
import threading
import unittest
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/dev"))
ref = importlib.import_module("reference_contract")
library = importlib.import_module("library_fixture").library
BINARY = ROOT / "target/cpp-debug/paperbridge-cpp"
if __name__ == "__main__" and len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    BINARY = Path(sys.argv.pop(1)).resolve()
TEI = (ROOT / "tests/fixtures/grobid/river.tei.xml").read_bytes()
KEY = "ABCD2345"


class Service(ThreadingHTTPServer):
    def __init__(self, port=0):
        self.calls, self.alive, self.status, self.answer = [], 200, 200, TEI
        self.slow, self.release = False, threading.Event()
        service = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def reply(self, status, body):
                self.send_response(status)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self):
                service.calls.append((self.path, b""))
                self.reply(service.alive, b"true")

            def do_POST(self):
                body = self.rfile.read(int(self.headers["Content-Length"]))
                service.calls.append((self.path, body))
                if service.slow:
                    service.release.wait(10)
                self.reply(service.status, service.answer)

        super().__init__(("127.0.0.1", port), Handler)
        threading.Thread(target=self.serve_forever, daemon=True).start()

    def close(self):
        self.release.set()
        self.shutdown()
        self.server_close()


class Grobid(unittest.TestCase):
    @contextmanager
    def session(self, config="", **more):
        with library() as api, tempfile.TemporaryDirectory() as temp:
            home = Path(temp)
            env = ref.sandbox(home)
            path = home / "config.toml"
            text = path.read_text().replace("grobid_auto_spawn=false\n", "")
            path.write_text(text + config)
            env.update(
                PAPERBRIDGE_ALLOW_ZOTERO="1",
                PAPERBRIDGE_LOOPBACK_FIXTURE_KEY="fixture",
                PAPERBRIDGE_CLOUD_API_BASE=api.base,
                **more,
            )
            with ref.server(BINARY, "full", home, env) as rpc:
                rpc(
                    "initialize",
                    protocolVersion="2025-06-18",
                    capabilities={},
                    clientInfo={"name": "test", "version": "1"},
                )
                rpc("notifications/initialized")
                yield api, rpc

    @contextmanager
    def service(self):
        service = Service()
        try:
            url = f"grobid_url='http://127.0.0.1:{service.server_port}/'\n"
            with self.session(url) as (api, rpc):
                yield service, api, rpc
        finally:
            service.close()

    def test_tree(self):
        with self.service() as (service, api, rpc):
            tree = ref.tool_result(rpc, "get_paper_structure", item_key=KEY)
            self.assertEqual(tree["source"], {"kind": "grobid"})
            self.assertEqual(
                tree["metadata"],
                {
                    "title": "River & Sea Study",
                    "authors": ["Ada M Moss", "Solo"],
                    "abstract": "Abstract first. Second [1] end.",
                    "doi": "10.1234/tei",
                    "year": "2021",
                },
            )
            rows = [(s["heading"], s["level"], s["kind"]) for s in tree["sections"]]
            self.assertEqual(
                rows,
                [
                    ("Introduction", 1, "introduction"),
                    ("Motivation", 2, "other"),
                    ("Threat Model", 1, "other"),
                    ("Unnumbered Evaluation", 1, "other"),
                    ("Untitled", 1, "other"),
                    ("Empty", 1, "other"),
                ],
            )
            self.assertEqual(
                tree["sections"][0]["text"],
                "Intro para one [1].\n\nIntro para two.",
            )
            self.assertEqual(tree["sections"][1]["text"], "Why spaces newline.")
            self.assertEqual(
                tree["references"][0],
                {
                    "id": "b0",
                    "title": "Cited One",
                    "authors": ["Bo Lee", "C Day"],
                    "year": "2019",
                    "doi": "10.5555/one",
                    "raw": "B. Lee, C. Day. Cited One. 2019.",
                },
            )
            self.assertEqual(tree["references"][1]["raw"], "D Fox. A Book. 1999")
            self.assertEqual(
                tree["references"][2], {"id": "b2", "raw": "Raw only ref."}
            )
            self.assertEqual(tree["references"][3]["year"], "2020")
            self.assertEqual(
                tree["figures"][0],
                {"id": "f0", "label": "1", "caption": "A map of rivers."},
            )
            self.assertEqual(tree["figures"][1]["label"], "Bare head")
            (alive, _), (path, body) = service.calls
            self.assertEqual(alive, "/api/isalive")
            self.assertEqual(path, "/api/processFulltextDocument")
            self.assertIn(b'name="input"; filename="paper.pdf"', body)
            self.assertIn(api.file_body, body)
            self.assertFalse([c for c in api.calls if c[0].endswith("/fulltext")])

    def test_pages(self):
        with self.service() as (service, _api, rpc):

            def read(**args):
                return ref.tool_result(
                    rpc, "open_paper", item_key=KEY, want=["structure"], **args
                )

            out = read()
            page = out["structure_page"]
            self.assertEqual((page["reference_count"], page["figure_count"]), (4, 3))
            self.assertEqual(page["omitted_fields"], ["references", "figures"])
            self.assertTrue(page["truncated"])
            self.assertIn("references[0]", page["available_selectors"])
            self.assertNotIn("references", out["structure"])
            self.assertEqual(out["structure_provenance"]["parser"], "grobid")
            self.assertEqual(
                out["content_provenance"],
                {"origin": "zotero_pdf_text", "retrieval": "zotero_backend"},
            )
            for selector, value in (
                ("references[0].authors[1]", "C Day"),
                ("references[1].title", "A Book"),
                ("figures[0].caption", "A map of rivers."),
                ("sections[1].level", 2),
                ("source.kind", "grobid"),
                ("metadata.doi", "10.1234/tei"),
            ):
                self.assertEqual(read(selector=selector)["structure"], value)
            self.assertEqual(len(read(selector="references")["structure"]), 4)
            self.assertEqual(
                read(selector="references[0].title", max_chars=5)["structure_page"][
                    "next_offset"
                ],
                5,
            )
            for selector in (
                "references[9]",
                "references[2].year",
                "references[0",
                "references[]",
                "references..x",
                "figuresx",
                "references[0]title.",
            ):
                arguments = {"item_key": KEY, "want": ["structure"]}
                reply = rpc(
                    "tools/call",
                    name="open_paper",
                    arguments={**arguments, "selector": selector},
                )
                self.assertEqual(reply["error"]["code"], -32602, selector)
            # The service read the paper once.
            self.assertEqual(len([c for c in service.calls if c[1]]), 1)
            both = ref.tool_result(
                rpc, "open_paper", item_key=KEY, want=["fulltext", "structure"]
            )
            self.assertEqual(both["fulltext"]["content"], "Café ecology 🐟")
            self.assertEqual(both["structure"]["source"]["kind"], "grobid")
            skill = ref.tool_result(rpc, "prepare_paper_for_skill", item_key=KEY)
            self.assertIn(
                "- Cited One (2019) doi:10.5555/one\n- A Book (1999)\n- Raw only ref.\n",
                skill["markdown"],
            )
            self.assertIn("## When to use\n\nAbstract first.", skill["markdown"])

    def fallback(self, rpc, **args):
        tree = ref.tool_result(rpc, "get_paper_structure", item_key=KEY, **args)
        self.assertEqual(tree["source"]["kind"], "grobid_unavailable")
        self.assertEqual(tree["metadata"]["title"], "River ecology")
        self.assertNotIn("references", tree)
        return tree["source"]["reason"]

    def test_failures(self):
        with self.service() as (service, _api, rpc):
            service.status = 500
            self.assertIn("could not read", self.fallback(rpc))
            service.status = 200
            for answer in (b"<nope", b"", b"<TEI/>", b"<html><body/></html>"):
                service.answer = answer
                self.assertIn("unknown form", self.fallback(rpc))
            service.slow = True
            self.assertIn("time", self.fallback(rpc, timeout_ms=1200).lower())
            service.alive = 503
            self.assertIn("grobid_url", self.fallback(rpc))
        with self.session("grobid_url='http://127.0.0.1:9'\n") as (_api, rpc):
            self.assertIn("grobid_url", self.fallback(rpc))
        with self.session() as (_api, rpc):
            tree = ref.tool_result(rpc, "get_paper_structure", item_key=KEY)
            self.assertEqual(tree["source"]["kind"], "zotero_fulltext")

    @unittest.skipIf(os.name == "nt", "the stand-in docker is a shell script")
    def test_docker(self):
        auto = "grobid_auto_spawn=true\ngrobid_image='some/grobid:1'\n"
        with self.session(auto, PATH="/nowhere") as (_api, rpc):
            reason = self.fallback(rpc)
        with socket.socket() as probe:
            probe.settimeout(1)
            if probe.connect_ex(("127.0.0.1", 8070)) == 0:
                self.skipTest("something listens on port 8070")
        self.assertIn("Docker is not on PATH", reason)
        with tempfile.TemporaryDirectory() as temp:
            docker, log = Path(temp) / "docker", Path(temp) / "log"
            path = f"{temp}:{os.defpath}"
            docker.write_text(f"#!/bin/sh\necho \"$*\" >> '{log}'\nexit 125\n")
            docker.chmod(0o700)
            with self.session(auto, PATH=path) as (_api, rpc):
                self.assertIn("Docker could not start", self.fallback(rpc))
                self.assertEqual(
                    log.read_text(),
                    "run -d --rm -p 127.0.0.1:8070:8070 some/grobid:1\n",
                )
                docker.write_text("#!/bin/sh\nexit 0\n")
                started = []
                timer = threading.Timer(0.8, lambda: started.append(Service(8070)))
                timer.start()
                try:
                    tree = ref.tool_result(rpc, "get_paper_structure", item_key=KEY)
                finally:
                    timer.join()
                    for service in started:
                        service.close()
                self.assertEqual(tree["source"]["kind"], "grobid")
            bad = auto.replace("some/", "-v/")
            with self.session(bad, PATH=path) as (_api, rpc):
                tree = ref.tool_result(rpc, "get_paper_structure", item_key=KEY)
                self.assertEqual(tree["source"]["kind"], "zotero_fulltext")


if __name__ == "__main__":
    unittest.main()
