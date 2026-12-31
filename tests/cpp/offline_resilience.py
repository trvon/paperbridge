"""End-to-end tests for Wave 1-3 offline-first resilience features."""

import json
import os
import subprocess
import sys
import tempfile
import threading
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


if __name__ == "__main__":
    unittest.main(verbosity=2 if os.environ.get("VERBOSE") else 1)
