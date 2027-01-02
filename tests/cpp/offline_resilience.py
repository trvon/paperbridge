"""End-to-end tests for Wave 1-3 offline-first resilience features."""

import contextlib
import json
import os
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import unquote, urlsplit

if __name__ == "__main__" and len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    BINARY = Path(sys.argv.pop(1)).resolve()

ROOT = Path(__file__).resolve().parents[2]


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


class OfflineResilience(unittest.TestCase):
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
        if code:
            payload = result.stderr or result.stdout
        else:
            self.assertEqual(result.stderr, "", result.stderr)
            payload = result.stdout
        return json.loads(payload)

    def add_pdf(self, name, pages, meta, corpus=None):
        pdf_path = self.home / name
        pdf_path.write_bytes(pdf(pages))
        meta_path = self.home / f"{name}.meta.json"
        meta_path.write_text(json.dumps(meta))
        extra = ["--corpus", str(corpus)] if corpus else []
        paper = self.call(
            "papers", "add", str(pdf_path), "--metadata", str(meta_path), *extra
        )
        return paper["metadata"]["id"], paper

    def test_verify_clean_corrupt_missing_and_orphan(self):
        key, paper = self.add_pdf(
            "clean.pdf",
            ["Glacier hydrology and alpine meltwater."],
            {"title": "Alpine Meltwater", "authors": ["Ada Lo"], "year": 2024},
        )
        clean = self.call("papers", "verify")
        self.assertTrue(clean["ok"])
        self.assertEqual(clean["papers"], 1)
        self.assertEqual(clean["verified"], 1)
        self.assertEqual(clean["missing_files"], [])
        self.assertEqual(clean["corrupt_files"], [])
        self.assertEqual(clean["orphan_files"], [])

        # Orphan file detection (still ok=True since no referenced files are missing/corrupt).
        orphan = self.root / "files/ff/orphan_extra.pdf"
        orphan.parent.mkdir(parents=True, exist_ok=True)
        orphan.write_bytes(b"%PDF-1.4\n%%EOF\n")
        with_orphan = self.call("papers", "verify")
        self.assertTrue(with_orphan["ok"])
        self.assertIn(str(orphan), with_orphan["orphan_files"])
        orphan.unlink()

        # Bit-rot corruption detection -> ok: false, exit 1.
        stored_path = Path(paper["file"]["path"])
        original = stored_path.read_bytes()
        stored_path.write_bytes(original + b"CORRUPTED")
        corrupt = self.call("papers", "verify", code=1)
        self.assertFalse(corrupt["ok"])
        self.assertEqual(corrupt["verified"], 0)
        self.assertEqual(len(corrupt["corrupt_files"]), 1)
        self.assertEqual(corrupt["missing_files"], [])

        # Missing PDF detection -> ok: false, exit 1.
        stored_path.unlink()
        missing = self.call("papers", "verify", code=1)
        self.assertFalse(missing["ok"])
        self.assertEqual(len(missing["missing_files"]), 1)
        self.assertEqual(missing["corrupt_files"], [])

        # Restore and confirm clean again.
        stored_path.write_bytes(original)
        restored = self.call("papers", "verify")
        self.assertTrue(restored["ok"])
        self.assertEqual(restored["verified"], 1)
        self.assertTrue(key)

        # --repair recovers valid orphan PDF and prunes invalid HTML orphan.
        junk_orphan = self.root / "files/ff/junk_html.pdf"
        junk_orphan.write_bytes(b"<html><body>403 Forbidden</body></html>")
        valid_orphan = self.root / "files/ff/valid_orphan.pdf"
        valid_orphan.write_bytes(
            (
                ROOT / "tests/fixtures/pdf/arxiv_1408_5939_planar_subgraphs.pdf"
            ).read_bytes()
        )
        repaired = self.call("papers", "verify", "--repair")
        self.assertTrue(repaired["ok"])
        self.assertEqual(repaired["repair"]["recovered"], 1)
        self.assertEqual(repaired["repair"]["pruned_invalid"], 1)
        self.assertEqual(repaired["repair"]["failed"], 0)
        self.assertEqual(repaired["orphan_files"], [])
        self.assertEqual(repaired["papers"], 2)
        self.assertEqual(repaired["verified"], 2)
        self.assertFalse(junk_orphan.exists())
        self.assertFalse(valid_orphan.exists())

    def test_export_grimmory_sharding_copy_hardlink_and_conflicts(self):
        id_a, paper_a = self.add_pdf(
            "a.pdf",
            ["Alpha paper content."],
            {"title": "Alpha Study", "authors": ["Ada Lo"], "year": 2023},
        )
        id_z, _ = self.add_pdf(
            "z.pdf",
            ["Zeta paper content."],
            {"title": "Zeta Study", "authors": ["Zoe Chen"], "year": 2024},
        )
        id_num, _ = self.add_pdf(
            "n.pdf",
            ["Numeric author paper content."],
            {"title": "Numeric Study", "authors": ["42 Research Group"], "year": 2024},
        )

        # Copy mode
        copy_dir = self.home / "grimmory-copy"
        summary = self.call(
            "papers", "export", "--format", "grimmory", "--out", str(copy_dir)
        )
        self.assertEqual(summary["exported"], 3)
        self.assertEqual(summary["skipped"], 0)
        file_a = copy_dir / "A" / f"Ada Lo - Alpha Study [{id_a}].pdf"
        file_z = copy_dir / "Z" / f"Zoe Chen - Zeta Study [{id_z}].pdf"
        file_n = copy_dir / "0-9" / f"42 Research Group - Numeric Study [{id_num}].pdf"
        for exported_file in (file_a, file_z, file_n):
            self.assertTrue(exported_file.is_file(), f"missing {exported_file}")
        src_a = Path(paper_a["file"]["path"])
        self.assertNotEqual(file_a.stat().st_ino, src_a.stat().st_ino)

        # Hardlink mode
        link_dir = self.home / "grimmory-link"
        linked = self.call(
            "papers", "export", "--format", "grimmory", "--out", str(link_dir), "--link"
        )
        self.assertEqual(linked["exported"], 3)
        linked_a = link_dir / "A" / f"Ada Lo - Alpha Study [{id_a}].pdf"
        self.assertTrue(linked_a.is_file())
        if os.name != "nt":
            self.assertEqual(linked_a.stat().st_ino, src_a.stat().st_ino)

        # Flag conflict refusals
        bad_no_format = self.call("papers", "export", "--out", str(copy_dir), code=2)
        self.assertEqual(bad_no_format["error"], "usage")
        bad_with_id = self.call(
            "papers",
            "export",
            id_a,
            "--format",
            "grimmory",
            "--out",
            str(copy_dir),
            code=2,
        )
        self.assertEqual(bad_with_id["error"], "usage")
        bad_no_out = self.call("papers", "export", "--format", "grimmory", code=2)
        self.assertEqual(bad_no_out["error"], "usage")

    def test_merge_corpus_dedup_self_refusal_and_fts(self):
        src_corpus = self.home / "src-corpus"
        dst_corpus = self.home / "dst-corpus"
        src_id, _ = self.add_pdf(
            "merged.pdf",
            ["Permafrost carbon feedback dynamics in boreal wetlands."],
            {"title": "Boreal Permafrost Feedback", "authors": ["Bo Li"], "year": 2025},
            corpus=src_corpus,
        )

        # Valid merge
        first = self.call(
            "papers", "merge", str(src_corpus), "--corpus", str(dst_corpus)
        )
        self.assertEqual(first, {"merged": 1, "skipped": 0, "errors": 0})

        # Duplicate skip on re-merge
        second = self.call(
            "papers", "merge", str(src_corpus), "--corpus", str(dst_corpus)
        )
        self.assertEqual(second, {"merged": 0, "skipped": 1, "errors": 0})

        # Self-merge refusal
        self_err = self.call(
            "papers", "merge", str(dst_corpus), "--corpus", str(dst_corpus), code=1
        )
        self.assertEqual(self_err["error"], "invalid_input")

        # FTS searchability of merged paper in destination corpus
        found = self.call(
            "papers",
            "search",
            "permafrost boreal",
            "--cache",
            "only",
            "--corpus",
            str(dst_corpus),
        )
        self.assertEqual([h["hit_id"] for h in found["hits"]], [f"paperseed:{src_id}"])

    def test_fts5_multiterm_prefix_bm25_and_remove(self):
        high_id, _ = self.add_pdf(
            "high.pdf",
            [
                "Quantum cryptography lattice cryptography quantum cryptography lattice.",
                "Quantum cryptography protocol with post-quantum lattice cryptography.",
            ],
            {"title": "Quantum Cryptography Lattice Survey", "authors": ["Ada Lo"]},
        )
        low_id, _ = self.add_pdf(
            "low.pdf",
            [
                "A broad overview of classical networking, routing, storage, and hardware.",
                "A brief note on quantum cryptography appears once at the end.",
            ],
            {"title": "Networking Overview", "authors": ["Cy Po"]},
        )
        self.add_pdf(
            "other.pdf",
            ["Marine biology and coral reef ecology in tropical basins."],
            {"title": "Coral Reef Ecology", "authors": ["Di Ru"]},
        )

        # Multi-term query + BM25 ranking
        ranked = self.call(
            "papers", "search", "quantum cryptography", "--cache", "only"
        )
        ids = [h["hit_id"] for h in ranked["hits"]]
        self.assertEqual(ids, [f"paperseed:{high_id}", f"paperseed:{low_id}"])

        # Prefix search
        prefixed = self.call("papers", "search", "cryptograph", "--cache", "only")
        prefix_ids = {h["hit_id"] for h in prefixed["hits"]}
        self.assertEqual(prefix_ids, {f"paperseed:{high_id}", f"paperseed:{low_id}"})

        # Removing a paper excludes stale hits from FTS5
        self.call("papers", "remove", high_id)
        after_remove = self.call(
            "papers", "search", "quantum cryptography", "--cache", "only"
        )
        self.assertEqual(
            [h["hit_id"] for h in after_remove["hits"]], [f"paperseed:{low_id}"]
        )

    def test_offline_mode_enforcement(self):
        key, _ = self.add_pdf(
            "local.pdf",
            ["Offline resilience testing for scholarly archives."],
            {"title": "Offline Scholarly Archives", "authors": ["Ada Lo"]},
        )
        offline_env = {
            "PAPERBRIDGE_OFFLINE": "1",
            "PAPERBRIDGE_ALLOW_PROVIDERS": "1",
            "PAPERBRIDGE_ALLOW_ZOTERO": "1",
        }

        # External providers blocked even when PAPERBRIDGE_ALLOW_PROVIDERS=1
        refs_err = self.call(
            "papers", "refs", "10.1234/offline-test", code=1, **offline_env
        )
        self.assertEqual(refs_err["error"], "provider_disabled")

        # Local paperseed search still works in offline mode
        local_hits = self.call(
            "papers", "search", "resilience", "--sources", "paperseed", **offline_env
        )
        self.assertEqual(
            [h["hit_id"] for h in local_hits["hits"]], [f"paperseed:{key}"]
        )

        # config check passes with note (not problem) when Zotero is configured + offline
        check = self.call(
            "config",
            "check",
            **(offline_env | {"PAPERBRIDGE_USER_ID": "12345"}),
        )
        self.assertTrue(check["valid"], check)
        self.assertEqual(check["problems"], [])
        self.assertTrue(
            any("offline" in n.lower() for n in check["notes"]), check["notes"]
        )

        # config init refused cleanly in offline mode
        init_err = self.call("config", "init", code=1, **offline_env)
        self.assertEqual(init_err["error"], "provider_disabled")

    def test_mirror_queue_status_and_drain(self):
        # Empty corpus status
        empty = self.call("papers", "mirror", "status")
        self.assertEqual(empty["pending"], 0)
        self.assertTrue(empty["path"].endswith("mirror-queue.jsonl"))

        # Symlink safety refusal
        if os.name != "nt":
            self.root.mkdir(parents=True, exist_ok=True)
            victim = self.home / "victim.jsonl"
            victim.write_text("")
            queue_path = self.root / "mirror-queue.jsonl"
            queue_path.symlink_to(victim)
            sym_err = self.call("papers", "mirror", "status", code=1)
            self.assertEqual(sym_err["error"], "invalid_corpus")
            queue_path.unlink()

        # Populate queue and verify status + offline refusal + live fixture drain
        self.root.mkdir(parents=True, exist_ok=True)
        queue_path = self.root / "mirror-queue.jsonl"
        sample_pdf = (
            ROOT / "tests/fixtures/pdf/arxiv_1408_5939_planar_subgraphs.pdf"
        ).read_bytes()
        entry = {
            "hit_id": "s2:queued-1",
            "hit": {
                "hit_id": "s2:queued-1",
                "title": "Queued Mirror Paper",
                "authors": ["Ada Moss"],
                "year": "2024",
                "oa_pdf_url": "https://files.test/queued.pdf",
            },
            "reason": "timeout",
            "attempts": 1,
            "updated_at_ms": 1700000000000,
        }
        queue_path.write_text(json.dumps(entry) + "\n")

        pending = self.call("papers", "mirror", "status")
        self.assertEqual(pending["pending"], 1)

        # Offline drain is refused without losing queued entries
        offline_drain = self.call(
            "papers",
            "mirror",
            "drain",
            code=1,
            PAPERBRIDGE_OFFLINE="1",
            PAPERBRIDGE_ALLOW_PROVIDERS="1",
        )
        self.assertEqual(offline_drain["error"], "provider_disabled")
        self.assertEqual(self.call("papers", "mirror", "status")["pending"], 1)

        # Drain against a local fixture server
        class Handler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def do_GET(self):
                path = unquote(urlsplit(self.path).path)
                if path == "/open_access/files.test/queued.pdf":
                    self.send_response(200)
                    self.send_header("Content-Length", str(len(sample_pdf)))
                    self.end_headers()
                    self.wfile.write(sample_pdf)
                else:
                    self.send_response(404)
                    self.send_header("Content-Length", "0")
                    self.end_headers()

        server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=server.serve_forever, args=(0.02,), daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)

        drained = self.call(
            "papers",
            "mirror",
            "drain",
            "--limit",
            "5",
            PAPERBRIDGE_ALLOW_PROVIDERS="1",
            PAPERBRIDGE_PROVIDER_FIXTURE_PORT=str(server.server_port),
        )
        self.assertEqual(drained, {"mirrored": 1, "remaining": 0, "failed": 0})
        self.assertEqual(self.call("papers", "mirror", "status")["pending"], 0)
        listed = self.call("papers", "list")
        self.assertEqual(listed["total_count"], 1)
        self.assertEqual(listed["hits"][0]["title"], "Queued Mirror Paper")

        # Type-mismatched corrupt JSONL lines are skipped without crashing status
        queue_path.write_text(
            json.dumps(
                {"hit_id": "bad:1", "hit": {"title": "Bad"}, "attempts": "not-an-int"}
            )
            + "\n"
            + json.dumps({"hit_id": "bad:2", "hit": {"title": "Bad2"}, "reason": None})
            + "\n"
            + json.dumps(entry)
            + "\n"
        )
        self.assertEqual(self.call("papers", "mirror", "status")["pending"], 1)

        # CLI refuses --limit 0
        zero_limit = self.call("papers", "mirror", "drain", "--limit", "0", code=2)
        self.assertEqual(zero_limit["error"], "usage")

    def test_http_proxy_validation_and_masking_and_mirror_override(self):
        # Reject malformed proxy URLs
        for bad in (
            "http:///",
            "http://@",
            "http://proxy.test?bad=1",
            "ftp://proxy.test:8080",
        ):
            err = self.call("config", "set", "http_proxy", bad, code=2)
            self.assertEqual(err["error"], "usage")

        # Valid proxy URL with credentials is stored and masked by default
        self.call("config", "set", "http_proxy", "http://alice:s3cr3t@127.0.0.1:8080")
        masked = self.call("config", "get", "http_proxy")
        self.assertNotIn("s3cr3t", json.dumps(masked))
        shown = self.call("config", "get", "http_proxy", "--show-secret")
        self.assertEqual(shown["value"], "http://alice:s3cr3t@127.0.0.1:8080")

        # PAPERBRIDGE_MIRROR_OPENALEX rejects authority-confusion loopback URL
        bad_mirror = self.call(
            "papers",
            "search",
            "test",
            "--sources",
            "openalex",
            PAPERBRIDGE_ALLOW_PROVIDERS="1",
            PAPERBRIDGE_MIRROR_OPENALEX="http://127.0.0.1:80@evil.com",
        )
        self.assertEqual(bad_mirror["error"], "sources_failed")
        self.assertEqual(
            bad_mirror["diagnostics"]["sources_failed"],
            [{"source": "openalex", "reason": "invalid_configuration"}],
        )

        # PAPERBRIDGE_MIRROR_OPENALEX routes to a valid local loopback mirror
        class MirrorHandler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def do_GET(self):
                payload = json.dumps({"results": []}).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(payload)))
                self.end_headers()
                self.wfile.write(payload)

        server = ThreadingHTTPServer(("127.0.0.1", 0), MirrorHandler)
        threading.Thread(target=server.serve_forever, args=(0.02,), daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)

        ok = self.call(
            "papers",
            "search",
            "test",
            "--sources",
            "openalex",
            PAPERBRIDGE_ALLOW_PROVIDERS="1",
            PAPERBRIDGE_MIRROR_OPENALEX=f"http://127.0.0.1:{server.server_port}",
        )
        self.assertEqual(ok["hits"], [])

    def test_incremental_grimmory_export_and_seed_refs_and_enrich(self):
        # 1. Incremental Grimmory export skips already-exported [<id>].pdf files
        id_a, _ = self.add_pdf(
            "ref_seed.pdf",
            [
                "Main body about offline research archives.",
                "References\n[1] arXiv:2401.12345v2\n[2] 10.1234/ref-target-1\n",
            ],
            {
                "title": "Recovered paper 000000000000",
                "doi": "10.1234/incomplete-paper",
            },
        )
        export_dir = self.home / "grimmory-inc"
        first = self.call(
            "papers",
            "export",
            "--format",
            "grimmory",
            "--out",
            str(export_dir),
            "--incremental",
        )
        self.assertEqual(first["exported"], 1)
        self.assertEqual(first["skipped"], 0)
        second = self.call(
            "papers",
            "export",
            "--format",
            "grimmory",
            "--out",
            str(export_dir),
            "--incremental",
        )
        self.assertEqual(second["exported"], 0)
        self.assertEqual(second["skipped"], 1)

        # 2. Offline seed-refs extracts arXiv + DOI from local PDF references and queues them
        seeded = self.call(
            "papers",
            "seed-refs",
            id_a,
            "--limit",
            "10",
            PAPERBRIDGE_OFFLINE="1",
        )
        self.assertGreaterEqual(seeded["candidates_found"], 2)
        self.assertEqual(seeded["queued"], 2)
        status = self.call("papers", "mirror", "status")
        self.assertEqual(status["pending"], 2)

        # 3. papers enrich refused offline; succeeds with dry-run and real merge against fixture
        off_err = self.call("papers", "enrich", code=1, PAPERBRIDGE_OFFLINE="1")
        self.assertEqual(off_err["error"], "provider_disabled")

        class CrossrefHandler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def do_GET(self):
                if "/crossref/works/" in self.path:
                    payload = json.dumps(
                        {
                            "status": "ok",
                            "message": {
                                "DOI": "10.1234/incomplete-paper",
                                "title": ["Enriched Real Title"],
                                "author": [{"given": "Ada", "family": "Lovelace"}],
                                "container-title": ["Journal of Archives"],
                                "issued": {"date-parts": [[2025]]},
                            },
                        }
                    ).encode()
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(payload)))
                    self.end_headers()
                    self.wfile.write(payload)
                else:
                    self.send_response(404)
                    self.send_header("Content-Length", "0")
                    self.end_headers()

        server = ThreadingHTTPServer(("127.0.0.1", 0), CrossrefHandler)
        threading.Thread(target=server.serve_forever, args=(0.02,), daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)

        dry = self.call(
            "papers",
            "enrich",
            "--dry-run",
            "--limit",
            "5",
            PAPERBRIDGE_ALLOW_PROVIDERS="1",
            PAPERBRIDGE_PROVIDER_FIXTURE_PORT=str(server.server_port),
        )
        self.assertEqual(dry["inspected"], 1)
        self.assertEqual(dry["enriched"], 1)
        self.assertTrue(dry["dry_run"])

        live = self.call(
            "papers",
            "enrich",
            "--limit",
            "5",
            "--concurrency",
            "2",
            PAPERBRIDGE_ALLOW_PROVIDERS="1",
            PAPERBRIDGE_PROVIDER_FIXTURE_PORT=str(server.server_port),
        )
        self.assertEqual(live["enriched"], 1)
        self.assertEqual(live["failed"], 0)
        opened = self.call("papers", "open", id_a, "--want", "metadata")
        self.assertEqual(opened["metadata"]["title"], "Enriched Real Title")
        self.assertEqual(opened["metadata"]["authors"], ["Lovelace, Ada"])
        self.assertEqual(opened["metadata"]["venue"], "Journal of Archives")
        self.assertEqual(opened["metadata"]["year"], "2025")

        # 4. Offline BibTeX export to --out file + FTS5 --snippets opt-in
        bib_out = self.home / "exports" / "refs.bib"
        bib_res = self.call(
            "papers",
            "export",
            "--format",
            "bibtex",
            "--out",
            str(bib_out),
            PAPERBRIDGE_OFFLINE="1",
        )
        self.assertEqual(bib_res["format"], "bibtex")
        self.assertEqual(bib_res["exported"], 1)
        bib_text = bib_out.read_text()
        self.assertTrue(bib_text.lstrip().startswith("@"), bib_text)
        self.assertIn("Enriched Real Title", bib_text)
        self.assertIn("10.1234/incomplete-paper", bib_text)

        self.call("papers", "reindex")
        no_snip = self.call(
            "papers", "search", "offline research archives", "--cache", "only"
        )
        self.assertNotIn("snippet", no_snip["hits"][0])
        with_snip = self.call(
            "papers",
            "search",
            "offline research archives",
            "--cache",
            "only",
            "--snippets",
        )
        self.assertIn("snippet", with_snip["hits"][0])
        self.assertIn("«", with_snip["hits"][0]["snippet"])

    def test_catalog_cache_bracket_author_and_unreadable_orphan_preserved(self):
        # 1. Author starting with '[' survives SQLite catalog_cache roundtrip without
        #    being misparsed as JSON array or truncated.
        key, _ = self.add_pdf(
            "bracket_author.pdf",
            ["Unique bracket author resilience corpus test."],
            {
                "title": "Bracket Author Paper",
                "authors": ["[Anonymous]", "Ada Lo"],
            },
        )
        self.call("papers", "reindex")
        # First search populates catalog_cache; second reads from catalog_cache.
        first = self.call("papers", "search", "bracket author", "--cache", "only")
        second = self.call("papers", "search", "bracket author", "--cache", "only")
        for res in (first, second):
            self.assertEqual([h["hit_id"] for h in res["hits"]], [f"paperseed:{key}"])
            self.assertEqual(res["hits"][0]["authors"], ["[Anonymous]", "Ada Lo"])

        # 2. repairCorpus never deletes an unreadable orphan file (distinguishes I/O
        #    load failure from confirmed non-PDF content).
        if os.name != "nt" and os.geteuid() != 0:
            orphan = self.root / "files" / ("a" * 64 + ".pdf")
            orphan.parent.mkdir(parents=True, exist_ok=True)
            orphan.write_bytes(b"%PDF-1.4\nplaceholder")
            os.chmod(orphan, 0)
            self.addCleanup(lambda: orphan.exists() and os.chmod(orphan, 0o644))
            rep = self.call("papers", "verify", "--repair")
            self.assertTrue(orphan.exists())
            self.assertEqual(rep["repair"]["pruned_invalid"], 0)
            self.assertEqual(rep["repair"]["recovered"], 0)
            self.assertEqual(rep["repair"]["failed"], 1)

    def test_search_year_author_sort_and_corpus_stats(self):
        id_old, _ = self.add_pdf(
            "old.pdf",
            ["Lattice cryptography foundations and algorithms."],
            {
                "title": "Lattice Foundations",
                "authors": ["Alice Cipher"],
                "year": 2018,
                "venue": "CryptoConf",
                "doi": "10.1234/lattice-2018",
            },
        )
        id_new, _ = self.add_pdf(
            "new.pdf",
            ["Lattice cryptography post-quantum deployments."],
            {
                "title": "Lattice Deployments",
                "authors": ["Bob Quantum"],
                "year": 2025,
                "venue": "CryptoConf",
                "doi": "10.1234/lattice-2025",
            },
        )
        self.call("papers", "reindex")

        # --year single + range + invalid range
        only_2025 = self.call(
            "papers", "search", "lattice", "--sources", "paperseed", "--year", "2025"
        )
        self.assertEqual(
            [h["hit_id"] for h in only_2025["hits"]], [f"paperseed:{id_new}"]
        )
        by_author = self.call(
            "papers",
            "search",
            "lattice",
            "--sources",
            "paperseed",
            "--author",
            "alice",
        )
        self.assertEqual(
            [h["hit_id"] for h in by_author["hits"]], [f"paperseed:{id_old}"]
        )
        desc = self.call(
            "papers",
            "search",
            "lattice",
            "--sources",
            "paperseed",
            "--year",
            "2015-2026",
            "--sort",
            "year-desc",
        )
        self.assertEqual(
            [h["hit_id"] for h in desc["hits"]],
            [f"paperseed:{id_new}", f"paperseed:{id_old}"],
        )
        asc = self.call(
            "papers",
            "search",
            "lattice",
            "--sources",
            "paperseed",
            "--sort",
            "year-asc",
        )
        self.assertEqual(
            [h["hit_id"] for h in asc["hits"]],
            [f"paperseed:{id_old}", f"paperseed:{id_new}"],
        )
        bad_year = self.call(
            "papers",
            "search",
            "lattice",
            "--sources",
            "paperseed",
            "--year",
            "2026-2020",
            code=2,
        )
        self.assertEqual(bad_year["error"], "usage")
        bad_scope = self.call(
            "papers",
            "search",
            "lattice",
            "--sources",
            "arxiv",
            "--year",
            "2025",
            code=2,
        )
        self.assertEqual(bad_scope["error"], "usage")

        # papers stats reports coverage, year histogram, top venues, and storage bytes
        st = self.call("papers", "stats")
        self.assertEqual(st["papers"], 2)
        self.assertEqual(st["with_pdf"], 2)
        self.assertEqual(st["with_doi"], 2)
        self.assertEqual(st["years"], {"2018": 1, "2025": 1})
        self.assertEqual(st["top_venues"], [{"venue": "CryptoConf", "count": 2}])
        self.assertGreater(st["storage_bytes"]["total"], 0)

    def test_stats_empty_nonexistent_and_damaged_records(self):
        # 1. Empty / non-existent --corpus reports zeros and does NOT create the directory
        missing_corpus = self.home / "does-not-exist-corpus"
        empty_json = self.call("papers", "stats", "--corpus", str(missing_corpus))
        self.assertEqual(empty_json["papers"], 0)
        self.assertEqual(empty_json["years"], {})
        self.assertEqual(empty_json["top_venues"], [])
        self.assertEqual(empty_json["storage_bytes"]["total"], 0)
        self.assertNotIn("damaged_records", empty_json)
        self.assertFalse(missing_corpus.exists())

        empty_txt = self.run_cli("papers", "stats", "--corpus", str(missing_corpus))
        self.assertIn("Papers: 0", empty_txt.stdout)
        self.assertIn("Storage: 0.0 MiB", empty_txt.stdout)
        self.assertFalse(missing_corpus.exists())

        # 2. Corpus with 1 complete paper, 1 incomplete paper, and 2 damaged records
        self.add_pdf(
            "complete.pdf",
            ["Complete paper text."],
            {
                "title": "Complete Study",
                "authors": ["Ada Lo"],
                "year": 2024,
                "venue": "ArchiveConf",
                "doi": "10.1234/complete",
            },
        )
        self.add_pdf(
            "incomplete.pdf",
            ["Incomplete metadata paper text."],
            {"title": "Incomplete Study"},
        )
        manifest = self.root / "corpus.json"
        data = json.loads(manifest.read_text())
        data["papers"].append({"broken": True})
        data["papers"].append("not-an-object")
        manifest.write_text(json.dumps(data))

        st = self.call("papers", "stats")
        self.assertEqual(st["papers"], 2)
        self.assertEqual(st["damaged_records"], 2)
        self.assertEqual(st["incomplete_metadata"], 1)
        self.assertEqual(st["with_pdf"], 2)

    def test_search_filters_sort_diacritics_and_validation(self):
        id_2022, _ = self.add_pdf(
            "elodie.pdf",
            ["Hermetic filter corpus alpha benchmark."],
            {
                "title": "Hermetic Alpha",
                "authors": ["Élodie Marceau", "Ada Lovelace"],
                "year": 2022,
            },
        )
        id_2019, _ = self.add_pdf(
            "ada_old.pdf",
            ["Hermetic filter corpus beta benchmark."],
            {
                "title": "Hermetic Beta",
                "authors": ["Ada Lovelace"],
                "year": 2019,
            },
        )
        id_noyear, _ = self.add_pdf(
            "ada_noyear.pdf",
            ["Hermetic filter corpus gamma benchmark."],
            {
                "title": "Hermetic Gamma",
                "authors": ["Ada Lovelace"],
            },
        )
        self.call("papers", "reindex")

        # Combined --cache only + --year range + --author
        filtered = self.call(
            "papers",
            "search",
            "hermetic filter",
            "--cache",
            "only",
            "--year",
            "2020-2025",
            "--author",
            "ada",
        )
        self.assertEqual(
            [h["hit_id"] for h in filtered["hits"]], [f"paperseed:{id_2022}"]
        )

        # --sort year-asc places yearless papers last
        asc = self.call(
            "papers",
            "search",
            "hermetic filter",
            "--cache",
            "only",
            "--sort",
            "year-asc",
        )
        self.assertEqual(
            [h["hit_id"] for h in asc["hits"]],
            [f"paperseed:{id_2019}", f"paperseed:{id_2022}", f"paperseed:{id_noyear}"],
        )

        # Unicode case-insensitive & NFKC-normalized --author matching ("Élodie" <- "élodie" / NFD)
        for query_author in ("élodie", "e\u0301lodie"):
            diacritic = self.call(
                "papers",
                "search",
                "hermetic filter",
                "--cache",
                "only",
                "--author",
                query_author,
            )
            self.assertEqual(
                [h["hit_id"] for h in diacritic["hits"]],
                [f"paperseed:{id_2022}"],
                f"author={query_author!r}",
            )

        # Malformed --year values -> exit 2 usage
        for bad_year in ("202", "abcd", "0999", "3000", "2020-", "-2020"):
            err = self.call(
                "papers",
                "search",
                "hermetic",
                "--cache",
                "only",
                "--year",
                bad_year,
                code=2,
            )
            self.assertEqual(err["error"], "usage", f"year={bad_year}")

        # Invalid --sort value -> exit 2 usage
        bad_sort = self.call(
            "papers",
            "search",
            "hermetic",
            "--cache",
            "only",
            "--sort",
            "title",
            code=2,
        )
        self.assertEqual(bad_sort["error"], "usage")

        # Whitespace-only --author -> 0 hits
        blank_author = self.call(
            "papers",
            "search",
            "hermetic filter",
            "--cache",
            "only",
            "--author",
            "   ",
        )
        self.assertEqual(blank_author["hits"], [])

    def test_export_json_out_file_and_path_safety(self):
        self.add_pdf(
            "exp1.pdf",
            ["Export JSON test paper one."],
            {"title": "Export One", "authors": ["Ada Lo"], "year": 2023},
        )
        self.add_pdf(
            "exp2.pdf",
            ["Export JSON test paper two."],
            {"title": "Export Two", "authors": ["Bo Li"], "year": 2024},
        )

        stdout_export = json.loads(
            self.run_cli("papers", "export", "--format", "json").stdout
        )

        # --out creates parent dirs, matches stdout export, and returns JSON summary
        out_file = self.home / "deep" / "nested" / "corpus-export.json"
        summary = self.call(
            "papers", "export", "--format", "json", "--out", str(out_file)
        )
        self.assertEqual(
            summary,
            {"exported": 2, "format": "json", "out": str(out_file)},
        )
        self.assertEqual(json.loads(out_file.read_text()), stdout_export)

        # Human summary without --json
        out_human = self.home / "deep2" / "human-export.json"
        human = self.run_cli(
            "papers", "export", "--format", "json", "--out", str(out_human)
        )
        self.assertIn(f"Exported 2 papers to {out_human}", human.stdout)
        self.assertEqual(json.loads(out_human.read_text()), stdout_export)

        # Reject trailing slash and existing directory
        trailing_err = self.call(
            "papers",
            "export",
            "--format",
            "json",
            "--out",
            f"{self.home / 'dir_slash'}/",
            code=1,
        )
        self.assertEqual(trailing_err["error"], "invalid_input")

        existing_dir = self.home / "existing_export_dir"
        existing_dir.mkdir()
        dir_err = self.call(
            "papers", "export", "--format", "json", "--out", str(existing_dir), code=1
        )
        self.assertEqual(dir_err["error"], "invalid_input")

        # Reject symlink leaf target and symlinked ancestor directory without mutating target
        if os.name != "nt":
            victim = self.home / "victim-export.json"
            victim.write_text("DO_NOT_OVERWRITE")
            leaf_link = self.home / "leaf-link.json"
            leaf_link.symlink_to(victim)
            leaf_err = self.call(
                "papers", "export", "--format", "json", "--out", str(leaf_link), code=1
            )
            self.assertEqual(leaf_err["error"], "invalid_input")
            self.assertEqual(victim.read_text(), "DO_NOT_OVERWRITE")

            real_dir = self.home / "real_export_dir"
            real_dir.mkdir()
            link_dir = self.home / "link_dir"
            link_dir.symlink_to(real_dir)
            anc_err = self.call(
                "papers",
                "export",
                "--format",
                "json",
                "--out",
                str(link_dir / "out.json"),
                code=1,
            )
            self.assertEqual(anc_err["error"], "invalid_input")
            self.assertFalse((real_dir / "out.json").exists())

    def test_seed_refs_cached_skip_limit_unknown_and_validation(self):
        self.add_pdf(
            "cached_ref.pdf",
            ["Already cached cited paper."],
            {"title": "Already Cached Paper", "doi": "10.1234/already-cached"},
        )
        seed_id, _ = self.add_pdf(
            "citing.pdf",
            [
                "Survey of offline reference seeding.",
                (
                    "References\n"
                    "[1] 10.1234/already-cached\n"
                    "[2] 10.1234/missing-target-a\n"
                    "[3] arXiv:2402.54321v1\n"
                ),
            ],
            {"title": "Citing Paper", "doi": "10.1234/citing-paper"},
        )

        # Cached-skip: 1 already cached, 2 queued
        seeded = self.call(
            "papers",
            "seed-refs",
            seed_id,
            "--limit",
            "10",
            PAPERBRIDGE_OFFLINE="1",
        )
        self.assertEqual(seeded["already_cached"], 1)
        self.assertEqual(seeded["queued"], 2)
        self.assertGreaterEqual(seeded["candidates_found"], 3)

        # --limit 1 caps queued count to 1
        queue_path = self.root / "mirror-queue.jsonl"
        queue_path.unlink()
        capped = self.call(
            "papers",
            "seed-refs",
            seed_id,
            "--limit",
            "1",
            PAPERBRIDGE_OFFLINE="1",
        )
        self.assertEqual(capped["queued"], 1)

        # Unknown ID offline yields 0 candidates and 0 queued
        unknown = self.call(
            "papers",
            "seed-refs",
            "10.9999/unknown-offline-id",
            PAPERBRIDGE_OFFLINE="1",
        )
        self.assertEqual(unknown["candidates_found"], 0)
        self.assertEqual(unknown["queued"], 0)

        # --limit 0 -> exit 2 usage
        bad_limit = self.call("papers", "seed-refs", seed_id, "--limit", "0", code=2)
        self.assertEqual(bad_limit["error"], "usage")

    def test_enrich_arxiv_doi_dry_run_unchanged_empty_and_validation(self):
        # Empty corpus returns zero counts
        empty = self.call("papers", "enrich", PAPERBRIDGE_ALLOW_PROVIDERS="1")
        self.assertEqual(empty["inspected"], 0)
        self.assertEqual(empty["enriched"], 0)

        # Invalid --concurrency values -> exit 2 usage
        for bad_c in ("0", "9"):
            err = self.call("papers", "enrich", "--concurrency", bad_c, code=2)
            self.assertEqual(err["error"], "usage", f"concurrency={bad_c}")

        # Add paper with arXiv ID only (no doi/authors/venue/year)
        arxiv_id, _ = self.add_pdf(
            "arxiv_only.pdf",
            ["Preprint content for arXiv-derived Crossref enrichment."],
            {"title": "ArXiv Derived Paper", "arxiv_id": "2401.99999"},
        )

        class CrossrefHandler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def do_GET(self):
                decoded = unquote(urlsplit(self.path).path).lower()
                if "/crossref/works/10.48550/arxiv.2401.99999" in decoded:
                    payload = json.dumps(
                        {
                            "status": "ok",
                            "message": {
                                "DOI": "10.48550/arXiv.2401.99999",
                                "title": ["ArXiv Derived Paper"],
                                "author": [{"given": "Grace", "family": "Hopper"}],
                                "container-title": ["arXiv Preprints"],
                                "issued": {"date-parts": [[2024]]},
                            },
                        }
                    ).encode()
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(payload)))
                    self.end_headers()
                    self.wfile.write(payload)
                elif "/crossref/works/10.1234/no-new-fields" in decoded:
                    payload = json.dumps(
                        {
                            "status": "ok",
                            "message": {
                                "DOI": "10.1234/no-new-fields",
                                "title": ["Sparse Paper"],
                            },
                        }
                    ).encode()
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(payload)))
                    self.end_headers()
                    self.wfile.write(payload)
                else:
                    self.send_response(404)
                    self.send_header("Content-Length", "0")
                    self.end_headers()

        server = ThreadingHTTPServer(("127.0.0.1", 0), CrossrefHandler)
        threading.Thread(target=server.serve_forever, args=(0.02,), daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        fixture_env = {
            "PAPERBRIDGE_ALLOW_PROVIDERS": "1",
            "PAPERBRIDGE_PROVIDER_FIXTURE_PORT": str(server.server_port),
        }

        # --dry-run leaves corpus.json byte-identical
        manifest = self.root / "corpus.json"
        before_bytes = manifest.read_bytes()
        dry = self.call("papers", "enrich", "--dry-run", **fixture_env)
        self.assertEqual(dry["inspected"], 1)
        self.assertEqual(dry["enriched"], 1)
        self.assertTrue(dry["dry_run"])
        self.assertEqual(manifest.read_bytes(), before_bytes)

        # Live enrich backfills doi, authors, venue, year via 10.48550/arXiv.<id>
        live = self.call("papers", "enrich", **fixture_env)
        self.assertEqual(live["inspected"], 1)
        self.assertEqual(live["enriched"], 1)
        self.assertEqual(live["unchanged"], 0)
        self.assertEqual(live["failed"], 0)
        opened = self.call("papers", "open", arxiv_id, "--want", "metadata")
        self.assertEqual(opened["metadata"]["doi"].lower(), "10.48550/arxiv.2401.99999")
        self.assertEqual(opened["metadata"]["authors"], ["Hopper, Grace"])
        self.assertEqual(opened["metadata"]["venue"], "arXiv Preprints")
        self.assertEqual(opened["metadata"]["year"], "2024")

        # When Crossref returns no new fields -> unchanged == 1, enriched == 0
        self.add_pdf(
            "sparse.pdf",
            ["Sparse metadata paper."],
            {"title": "Sparse Paper", "doi": "10.1234/no-new-fields"},
        )
        noop = self.call("papers", "enrich", **fixture_env)
        self.assertEqual(noop["inspected"], 1)
        self.assertEqual(noop["unchanged"], 1)
        self.assertEqual(noop["enriched"], 0)
        self.assertEqual(noop["failed"], 0)

    def test_verify_missing_text_orphan_text_repair_and_damaged_records(self):
        _, paper = self.add_pdf(
            "text_check.pdf",
            ["Indexed fulltext blob for verify coverage."],
            {"title": "Text Verify Paper", "authors": ["Ada Lo"], "year": 2024},
        )
        digest = paper["file"]["hash"]
        text_blob = self.root / "text" / digest[:2] / f"{digest}.txt"
        self.assertTrue(text_blob.is_file())
        saved_text = text_blob.read_bytes()

        # Missing text blob reported in missing_text
        text_blob.unlink()
        missing = self.call("papers", "verify")
        self.assertEqual(len(missing["missing_text"]), 1)
        text_blob.write_bytes(saved_text)

        # Orphan text/ff/orphan.txt detected and pruned by --repair
        orphan_txt = self.root / "text" / "ff" / "orphan.txt"
        orphan_txt.parent.mkdir(parents=True, exist_ok=True)
        orphan_txt.write_text("stale orphan extracted text")
        with_orphan = self.call("papers", "verify")
        self.assertIn(str(orphan_txt), with_orphan["orphan_files"])

        repaired = self.call("papers", "verify", "--repair")
        self.assertTrue(repaired["ok"])
        self.assertEqual(repaired["repair"]["pruned_text"], 1)
        self.assertFalse(orphan_txt.exists())

        # Damaged record in corpus.json -> ok: false, exit 1, damaged_records: 1
        manifest = self.root / "corpus.json"
        data = json.loads(manifest.read_text())
        data["papers"].append({"corrupt_row": 123})
        manifest.write_text(json.dumps(data))

        damaged = self.call("papers", "verify", code=1)
        self.assertFalse(damaged["ok"])
        self.assertEqual(damaged["damaged_records"], 1)

    def test_merge_skips_metadata_only_and_bitrot_and_missing_source(self):
        dst_corpus = self.home / "dst-merge"
        missing_src = self.home / "no-such-src"

        # Missing source corpus.json fails with exit 1 not_found
        miss_err = self.call(
            "papers",
            "merge",
            str(missing_src),
            "--corpus",
            str(dst_corpus),
            code=1,
        )
        self.assertEqual(miss_err["error"], "not_found")

        # Build source corpus: 1 valid PDF + 1 bit-rot PDF + 1 metadata-only row
        src_corpus = self.home / "src-merge"
        valid_id, _ = self.add_pdf(
            "valid_src.pdf",
            ["Valid PDF payload for selective merge."],
            {
                "title": "Valid Merge Paper",
                "authors": ["Ada Lo", "Bo Li"],
                "doi": "10.1234/valid-merge",
                "venue": "MergeConf",
                "year": 2024,
            },
            corpus=src_corpus,
        )
        _, rot_paper = self.add_pdf(
            "rot_src.pdf",
            ["Bit-rot PDF payload."],
            {"title": "Bit-Rot Paper", "authors": ["Cy Po"], "year": 2024},
            corpus=src_corpus,
        )
        rot_path = Path(rot_paper["file"]["path"])
        rot_path.write_bytes(rot_path.read_bytes() + b"BITROT")

        src_manifest = src_corpus / "corpus.json"
        data = json.loads(src_manifest.read_text())
        data["papers"].append(
            {
                "paper": {
                    "metadata": {
                        "id": "abcdef012345",
                        "title": "Metadata Only Entry",
                        "authors": ["Di Ru"],
                    }
                }
            }
        )
        src_manifest.write_text(json.dumps(data))

        merged = self.call(
            "papers", "merge", str(src_corpus), "--corpus", str(dst_corpus)
        )
        self.assertEqual(merged, {"merged": 1, "skipped": 2, "errors": 0})

        opened = self.call(
            "papers",
            "open",
            valid_id,
            "--want",
            "metadata",
            "--corpus",
            str(dst_corpus),
        )
        self.assertEqual(opened["metadata"]["authors"], ["Ada Lo", "Bo Li"])
        self.assertEqual(opened["metadata"]["doi"], "10.1234/valid-merge")
        self.assertEqual(opened["metadata"]["venue"], "MergeConf")

    def test_catalog_cache_v3_indexed_lookups_and_invalidation(self):
        id1, paper1 = self.add_pdf(
            "cache_primary.pdf",
            ["Indexed catalog cache v3 lookup parity test content."],
            {
                "title": "Catalog Cache Primary",
                "authors": ["Ada Lo"],
                "doi": "10.5555/Shared.DOI",
                "arxiv_id": "2305.01234",
                "isbn": "978-0-306-40615-7",
                "year": 2024,
            },
        )
        hash1 = paper1["file"]["hash"]

        # Inject a metadata-only row BEFORE paper1 sharing the same DOI (tests full-text
        # tie-breaker) and a row sharing hash1[:4] (tests ambiguous_id on 4-char prefix).
        manifest = self.root / "corpus.json"
        data = json.loads(manifest.read_text())
        alt_char = "0" if hash1[4] != "0" else "1"
        ambig_id = hash1[:4] + alt_char + "deadbee"
        meta_only_row = {
            "paper": {
                "metadata": {
                    "id": ambig_id,
                    "title": "Metadata Only Shared DOI",
                    "doi": "10.5555/Shared.DOI",
                }
            }
        }
        data["papers"].insert(0, meta_only_row)
        manifest.write_text(json.dumps(data))

        self.call("papers", "reindex")
        # Poll until corpus.json passes settled() (max(mtime, ctime) > 2s) and warm search
        # populates SQLite catalog_cache at schema v3.
        db_path = self.root / "paperbridge-fts.sqlite3"
        deadline = time.monotonic() + 6.0
        ver = 0
        count = 0
        while time.monotonic() < deadline:
            st = manifest.stat()
            if time.time() - max(st.st_mtime, st.st_ctime) > 2.2:
                self.call("papers", "search", "catalog cache", "--cache", "only")
                with contextlib.closing(sqlite3.connect(db_path)) as conn:
                    ver = conn.execute("PRAGMA user_version").fetchone()[0]
                    count = conn.execute(
                        "SELECT COUNT(*) FROM catalog_cache"
                    ).fetchone()[0]
                if ver >= 3 and count == 2:
                    break
            time.sleep(0.1)
        self.assertGreaterEqual(ver, 3)
        self.assertEqual(count, 2)

        # Verify v3 index columns and mutate cached row_json (without touching corpus.json)
        # to prove all 5 indexed lookups actually hit catalog_cache rather than falling back.
        with contextlib.closing(sqlite3.connect(db_path)) as conn:
            row = conn.execute(
                "SELECT doi_norm, arxiv_norm, isbn_norm, row_json "
                "FROM catalog_cache WHERE id = ?",
                (id1,),
            ).fetchone()
            self.assertIsNotNone(row)
            doi_norm, arxiv_norm, isbn_norm, row_json = row
            self.assertEqual(doi_norm, "10.5555/shared.doi")
            self.assertEqual(arxiv_norm, "2305.01234")
            self.assertEqual(isbn_norm, "9780306406157")
            self.assertTrue(row_json)
            cached_obj = json.loads(row_json)
            cached_obj["paper"]["metadata"]["title"] = "From Catalog Cache"
            conn.execute(
                "UPDATE catalog_cache SET row_json = ? WHERE id = ?",
                (json.dumps(cached_obj), id1),
            )
            conn.commit()

        # Indexed lookups: exact ID, unique 6-char hash prefix, DOI (case-insensitive + full-text
        # tie-breaker), arXiv ID, and ISBN — all must serve from catalog_cache.
        for query in (
            id1,
            hash1[:6],
            "10.5555/shared.doi",
            "arxiv:2305.01234",
            "978-0-306-40615-7",
        ):
            opened = self.call("papers", "open", query, "--want", "metadata")
            self.assertEqual(
                opened["metadata"]["paper_id"], id1, f"lookup failed for {query}"
            )
            self.assertEqual(
                opened["metadata"]["title"],
                "From Catalog Cache",
                f"expected catalog_cache hit for {query}",
            )

        # Ambiguous 4-char hash prefix -> exit 1 ambiguous_id
        ambig = self.call("papers", "open", hash1[:4], "--want", "metadata", code=1)
        self.assertEqual(ambig["error"], "ambiguous_id")

        # External corpus.json edit invalidates catalog_cache immediately
        edited = json.loads(manifest.read_text())
        for row in edited["papers"]:
            if row["paper"]["metadata"]["id"] == id1:
                row["paper"]["metadata"]["title"] = "Externally Edited Title"
        manifest.write_text(json.dumps(edited))

        after_edit = self.call("papers", "open", id1, "--want", "metadata")
        self.assertEqual(after_edit["metadata"]["title"], "Externally Edited Title")

    def test_search_snippets_utf8_pagination_and_metadata_only(self):
        id_utf8, paper_utf8 = self.add_pdf(
            "utf8_snip.pdf",
            ["Placeholder text replaced with multi-byte UTF-8."],
            {"title": "UTF8 Snippet Paper", "authors": ["Ada Lo"], "year": 2024},
        )
        digest = paper_utf8["file"]["hash"]
        text_path = self.root / "text" / digest[:2] / f"{digest}.txt"
        text_path.write_text(
            "Éclairage résumé café "
            + ("日本語テスト" * 10)
            + " hermeticneedle "
            + ("漢字仮名交じり" * 10)
            + " naïve über façade.",
            encoding="utf-8",
        )

        self.add_pdf(
            "page_two.pdf",
            ["Secondary paper containing hermeticneedle for pagination testing."],
            {"title": "Pagination Second Paper", "authors": ["Bo Li"], "year": 2023},
        )

        # Inject a metadata-only paper matched by title (no text blob)
        manifest = self.root / "corpus.json"
        data = json.loads(manifest.read_text())
        data["papers"].append(
            {
                "paper": {
                    "metadata": {
                        "id": "fedcba987654",
                        "title": "UniqueMetaOnlyTitle Study",
                        "authors": ["Cy Po"],
                    }
                }
            }
        )
        manifest.write_text(json.dumps(data))
        self.call("papers", "reindex")

        # Multi-byte UTF-8 boundary safety + highlight markers
        both = self.call(
            "papers",
            "search",
            "hermeticneedle",
            "--cache",
            "only",
            "--snippets",
        )
        self.assertEqual(len(both["hits"]), 2)
        utf8_hit = next(
            h for h in both["hits"] if h["hit_id"] == f"paperseed:{id_utf8}"
        )
        self.assertIn("snippet", utf8_hit)
        self.assertIn("«hermeticneedle»", utf8_hit["snippet"])
        self.assertIn("…", utf8_hit["snippet"])
        self.assertNotIn("\ufffd", utf8_hit["snippet"])

        # --limit 1 --offset 1 --snippets pagination
        paged = self.call(
            "papers",
            "search",
            "hermeticneedle",
            "--cache",
            "only",
            "--limit",
            "1",
            "--offset",
            "1",
            "--snippets",
        )
        self.assertEqual(len(paged["hits"]), 1)
        self.assertEqual(paged["hits"][0]["hit_id"], both["hits"][1]["hit_id"])
        self.assertIn("snippet", paged["hits"][0])
        self.assertIn("«", paged["hits"][0]["snippet"])

        # Metadata-only paper matched by title with --snippets omits snippet
        meta_hit = self.call(
            "papers",
            "search",
            "UniqueMetaOnlyTitle",
            "--cache",
            "only",
            "--snippets",
        )
        self.assertEqual(len(meta_hit["hits"]), 1)
        self.assertEqual(meta_hit["hits"][0]["hit_id"], "paperseed:fedcba987654")
        self.assertNotIn("snippet", meta_hit["hits"][0])

    def test_security_audit_export_and_yams_hardening(self):
        key, paper = self.add_pdf(
            "sec.pdf",
            ["Security hardening regression test content."],
            {"title": "Security Hardening Paper", "authors": ["Ada Lo"], "year": 2025},
        )
        if os.name == "nt":
            return

        # 1. appendAudit creates private 0600 .jsonl and rejects symlink leaf & ancestor
        audit_ok = self.home / "audit.jsonl"
        self.call(
            "papers",
            "search",
            "hardening",
            "--cache",
            "only",
            "--audit-jsonl",
            str(audit_ok),
        )
        self.assertTrue(audit_ok.is_file())
        self.assertEqual(audit_ok.stat().st_mode & 0o777, 0o600)

        victim = self.home / "victim.jsonl"
        victim.write_text("KEEP\n")
        sym_leaf = self.home / "sym-leaf.jsonl"
        sym_leaf.symlink_to(victim)
        leaf_err = self.call(
            "papers",
            "search",
            "hardening",
            "--cache",
            "only",
            "--audit-jsonl",
            str(sym_leaf),
            code=1,
        )
        self.assertEqual(leaf_err["error"], "audit_failed")
        self.assertEqual(victim.read_text(), "KEEP\n")

        real_dir = self.home / "real-dir"
        real_dir.mkdir()
        sym_dir = self.home / "sym-dir"
        sym_dir.symlink_to(real_dir)
        anc_err = self.call(
            "papers",
            "search",
            "hardening",
            "--cache",
            "only",
            "--audit-jsonl",
            str(sym_dir / "nested.jsonl"),
            code=1,
        )
        self.assertEqual(anc_err["error"], "audit_failed")
        self.assertFalse((real_dir / "nested.jsonl").exists())

        # 2. exportGrimmoryTree rejects symlinked ancestor and leaves target untouched
        export_target = self.home / "export-target"
        export_target.mkdir()
        export_sym = self.home / "export-sym"
        export_sym.symlink_to(export_target)
        exp_err = self.call(
            "papers",
            "export",
            "--format",
            "grimmory",
            "--out",
            str(export_sym / "sub"),
            code=1,
        )
        self.assertEqual(exp_err["error"], "export_failed")
        self.assertEqual(list(export_target.iterdir()), [])

        # 3. copyToYams sanitizes control chars in --name= and refuses symlinked files
        fake_bin = self.home / "fake-bin"
        fake_bin.mkdir()
        yams_log = self.home / "yams-argv.json"
        fake_yams = fake_bin / "yams"
        fake_yams.write_text(
            f"#!{sys.executable}\n"
            "import json, sys\n"
            f"open({str(yams_log)!r}, 'w').write(json.dumps(sys.argv[1:]))\n"
            'print(json.dumps({"hash": "a" * 64}))\n'
        )
        os.chmod(fake_yams, 0o700)

        self.call("config", "set", "paperseed_yams_enabled", "true")
        ctrl_pdf = self.home / "ctrl.pdf"
        ctrl_pdf.write_bytes(pdf(["Control char title test."]))
        ctrl_meta = self.home / "ctrl.meta.json"
        ctrl_meta.write_text(
            json.dumps(
                {"title": "Clean\x01\x07\x1bTitle\x7fHere", "authors": ["Ada Lo"]}
            )
        )
        added = self.call(
            "papers",
            "add",
            str(ctrl_pdf),
            "--metadata",
            str(ctrl_meta),
            PATH=f"{fake_bin}:/usr/bin:/bin",
        )
        self.assertTrue(added.get("yams_indexed"))
        argv = json.loads(yams_log.read_text())
        self.assertIn("--name=CleanTitleHere", argv)

        # Title containing only control characters omits --name= entirely
        yams_log.unlink()
        empty_title_pdf = self.home / "empty_title.pdf"
        empty_title_pdf.write_bytes(pdf(["Only control chars title test."]))
        empty_title_meta = self.home / "empty_title.meta.json"
        empty_title_meta.write_text(
            json.dumps({"title": "\x01\x07\x1b\x7f", "authors": ["Ada Lo"]})
        )
        added_empty = self.call(
            "papers",
            "add",
            str(empty_title_pdf),
            "--metadata",
            str(empty_title_meta),
            PATH=f"{fake_bin}:/usr/bin:/bin",
        )
        self.assertTrue(added_empty.get("yams_indexed"))
        argv_empty = json.loads(yams_log.read_text())
        self.assertFalse(
            any(arg.startswith("--name=") for arg in argv_empty), argv_empty
        )

        # Corpus under a symlinked ancestor reaches copyToYams() directly (papers add succeeds
        # with code=0), and copyToYams() refuses to invoke yams (yams_indexed=False).
        yams_log.unlink()
        sym_corpus_real = self.home / "sym-corpus-real"
        sym_corpus_real.mkdir()
        sym_corpus_link = self.home / "sym-corpus-link"
        sym_corpus_link.symlink_to(sym_corpus_real)
        sym_corpus = sym_corpus_link / "corpus"
        sym_added = self.call(
            "papers",
            "add",
            str(ctrl_pdf),
            "--metadata",
            str(ctrl_meta),
            "--corpus",
            str(sym_corpus),
            PATH=f"{fake_bin}:/usr/bin:/bin",
        )
        self.assertFalse(sym_added.get("yams_indexed"))
        self.assertFalse(yams_log.exists())
        self.assertTrue(key)
        self.assertTrue(paper)

    def test_corpus_stats_sqlite_parity_edge_cases(self):
        # Add 8 distinct PDFs covering all stats edge cases, then patch corpus.json
        # directly to exercise raw string years ("2024-05", "0999", "3000", "202a")
        # and damaged records.
        specs = [
            (
                "p1.pdf",
                "Valid paper body one.",
                {
                    "title": "Valid Complete Paper",
                    "authors": ["Ada Lo"],
                    "year": 2024,
                    "venue": "VenueB",
                    "doi": "10.1234/valid-1",
                    "arxiv_id": "2401.00001",
                },
            ),
            (
                "p2.pdf",
                "Recovered uppercase title body.",
                {
                    "title": "Recovered paper 1234567890ab",
                    "authors": ["Bob Li"],
                    "year": 2023,
                    "venue": "VenueB",
                },
            ),
            (
                "p3.pdf",
                "Recovered lowercase title body.",
                {
                    "title": "recovered paper lowercase",
                    "authors": ["Cy Wu"],
                    "year": 2024,
                    "venue": "VenueA",
                },
            ),
            (
                "p4.pdf",
                "Bracket anonymous author body.",
                {
                    "title": "Anonymous Author Study",
                    "authors": ["[Anonymous]"],
                    "year": 2022,
                    "venue": "VenueA",
                },
            ),
            (
                "p5.pdf",
                "Invalid year 0999 body.",
                {
                    "title": "Year Too Small",
                    "authors": ["Di Ru"],
                    "year": 2021,
                    "venue": "VenueC",
                },
            ),
            (
                "p6.pdf",
                "Invalid year 3000 body.",
                {
                    "title": "Year Too Large",
                    "authors": ["Ed Ko"],
                    "year": 2021,
                },
            ),
            (
                "p7.pdf",
                "Invalid year 202a body.",
                {
                    "title": "Year Non Digit",
                    "authors": ["Fe Mi"],
                    "year": 2021,
                },
            ),
            (
                "p8.pdf",
                "No authors valid year body.",
                {
                    "title": "Missing Authors Paper",
                    "year": 2020,
                    "venue": "VenueD",
                },
            ),
        ]
        ids = {}
        for fname, text, meta in specs:
            pid, _ = self.add_pdf(fname, [text], meta)
            ids[fname] = pid

        corpus_path = self.root / "corpus.json"
        doc = json.loads(corpus_path.read_text())
        year_overrides = {
            ids["p3.pdf"]: "2024-05",
            ids["p5.pdf"]: "0999",
            ids["p6.pdf"]: "3000",
            ids["p7.pdf"]: "202a",
        }
        for row in doc["papers"]:
            meta = row["paper"]["metadata"]
            if meta["id"] in year_overrides:
                meta["year"] = year_overrides[meta["id"]]
        doc["papers"] = [3, {}, *doc["papers"]]
        corpus_path.write_text(json.dumps(doc))

        # Build FTS index, then wait for corpus.json FileStamp to settle (>2s) so
        # cachedPapers() populates the v3 SQLite catalog_cache mirror.
        self.call("papers", "reindex")
        st_corpus = corpus_path.stat()
        settle_until = max(st_corpus.st_mtime, st_corpus.st_ctime) + 2.15
        while time.time() < settle_until:
            time.sleep(0.05)
        self.call("papers", "search", "body", "--cache", "only")
        fts_path = self.root / "paperbridge-fts.sqlite3"
        with contextlib.closing(sqlite3.connect(fts_path)) as conn:
            ver = conn.execute("PRAGMA user_version").fetchone()[0]
            rows = conn.execute("SELECT COUNT(*) FROM catalog_cache").fetchone()[0]
        self.assertGreaterEqual(ver, 3)
        self.assertEqual(rows, 8)

        # Warm SQLite-aggregated path.
        warm = self.call("papers", "stats")
        self.assertEqual(warm["papers"], 8)
        self.assertEqual(warm["with_pdf"], 8)
        self.assertEqual(warm["with_full_text"], 8)
        self.assertEqual(warm["with_doi"], 1)
        self.assertEqual(warm["with_arxiv"], 1)
        self.assertEqual(warm["with_authors"], 7)
        self.assertEqual(warm["with_venue"], 6)
        self.assertEqual(warm["with_year"], 5)
        # Incomplete: p2 ("Recovered paper "), p5/p6/p7 (invalid years), p8 (no authors) => 5.
        # Complete: p1, p3 ("recovered paper lowercase" + "2024-05"), p4 ("[Anonymous]") => 3.
        self.assertEqual(warm["incomplete_metadata"], 5)
        self.assertEqual(warm["damaged_records"], 2)
        self.assertEqual(warm["years"], {"2020": 1, "2022": 1, "2023": 1, "2024": 2})
        self.assertEqual(
            warm["top_venues"],
            [
                {"venue": "VenueA", "count": 2},
                {"venue": "VenueB", "count": 2},
                {"venue": "VenueC", "count": 1},
                {"venue": "VenueD", "count": 1},
            ],
        )
        self.assertGreater(warm["storage_bytes"]["fts_index"], 0)

        # Anti-false-green proof: mutate catalog_cache without touching corpus.json or
        # catalog_meta so only the SQLite-aggregated path observes with_yams == 1.
        with contextlib.closing(sqlite3.connect(fts_path)) as conn:
            conn.execute("UPDATE catalog_cache SET yams = 1 WHERE seq = 0")
            conn.commit()
        self.assertEqual(self.call("papers", "stats")["with_yams"], 1)

        # Delete FTS DB to force cachedPapers() fallback path, then assert exact parity.
        fts_path.unlink()
        fallback = self.call("papers", "stats")
        self.assertEqual(fallback["with_yams"], 0)
        self.assertEqual(fallback["storage_bytes"]["fts_index"], 0)
        self.assertEqual(
            warm["storage_bytes"]["total"] - warm["storage_bytes"]["fts_index"],
            fallback["storage_bytes"]["total"],
        )
        warm_normalized = json.loads(json.dumps(warm))
        warm_normalized["storage_bytes"]["fts_index"] = 0
        warm_normalized["storage_bytes"]["total"] = fallback["storage_bytes"]["total"]
        self.assertEqual(
            json.dumps(warm_normalized),
            json.dumps(fallback),
        )


if __name__ == "__main__":
    unittest.main(verbosity=2 if os.environ.get("VERBOSE") else 1)
