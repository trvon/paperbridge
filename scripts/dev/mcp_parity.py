"""Compare public MCP surfaces and selected offline calls. Exit 1 on any difference."""

import argparse
import base64
import gzip
import json
import subprocess
import tempfile
from contextlib import contextmanager
from pathlib import Path

from library_fixture import library
from reference_contract import GOLDEN, TEXT, decode, fingerprint, sandbox, server
from write_fixture import writable_library


def probes(hit, book):
    search = {"query": "ecology", "cache": "only", "limit": 1}
    read = {"hit_id": hit, "want": ["fulltext"]}
    return {
        "backend": ("backend_info", {}),
        "query_cached": (
            "query_paper",
            {"item_key": hit.split(":")[1], "selector": "sections[0].text"},
        ),
        "query_doi": (
            "query_paper",
            {"item_key": "ABCD2345", "selector": "metadata.doi"},
        ),
        "query_abstract": (
            "query_paper",
            {"item_key": "ABCD2345", "selector": "sections[0].text"},
        ),
        "query_body": (
            "query_paper",
            {"item_key": "ABCD2345", "selector": "sections[1].text"},
        ),
        "query_authors": (
            "query_paper",
            {"item_key": "ABCD2345", "selector": "metadata.authors"},
        ),
        "item_meta": ("open_paper", {"item_key": "ABCD2345"}),
        "zotero_hit": (
            "open_paper",
            {"hit_id": "zotero:ABCD2345", "want": ["fulltext"], "max_chars": 4},
        ),
        "item_open": (
            "open_paper",
            {"item_key": "ABCD2345", "want": ["fulltext"], "max_chars": 4},
        ),
        "item_combined": (
            "open_paper",
            {"item_key": "ABCD2345", "want": ["metadata", "fulltext"], "max_chars": 4},
        ),
        "attachment_resume": (
            "open_paper",
            {"attachment_key": "FILE2345", "want": ["fulltext"], "offset": 5},
        ),
        "attachment_chunks": (
            "open_paper",
            {"attachment_key": "FILE2345", "want": ["chunks"]},
        ),
        "items_first": ("search_items", {"query": "River", "limit": 1}),
        "items_next": ("search_items", {"q": "River", "start": 1, "limit": 1}),
        "items_empty": ("search_items", {"offset": 2}),
        "items_all": ("search_items", {}),
        "items_null": ("search_items", {"query": None, "q": "River", "limit": None}),
        "items_blank": ("search_items", {"query": "", "tag": ""}),
        "items_limit": ("search_items", {"limit": 0}),
        "items_unknown": ("search_items", {"extra": 1}),
        "items_timeout": ("search_items", {"timeout_ms": 5000}),
        # Rust has no provider fixture port. Never send it a well-formed DOI here.
        "doi_missing": ("resolve_doi", {}),
        "doi_type": ("resolve_doi", {"doi": 5}),
        "doi_invalid": ("resolve_doi", {"doi": "bad"}),
        "search": ("search_papers", search),
        "alias": ("search_papers", {"q": "ecology", "cache": "only", "limit": 1}),
        "empty": ("search_papers", {**search, "query": "no_such_fixture_word"}),
        "window": (
            "search_papers",
            {
                "q": "ecology",
                "cache": "only",
                "sources": ["paperseed"],
                "offset": 1,
                "limit_per_source": 1,
            },
        ),
        "metadata": ("open_paper", {"hit_id": hit}),
        "metadata_budget": (
            "open_paper",
            {"paper_id": hit.split(":")[1], "max_chars": 4},
        ),
        "combined": (
            "open_paper",
            {**read, "want": ["metadata", "fulltext"], "max_chars": 4},
        ),
        **{
            label: ("open_paper", {"hit_id": hit, "want": ["structure"], **args})
            for label, args in {
                "outline": {},
                "outline_budget": {"max_chars": 10},
                "section": {"selector": "sections[0]", "max_chars": 12},
                "section_level": {"selector": "sections[0].level"},
                "selection": {"selector": "sections[0].text", "max_chars": 4},
                "selection_next": {"selector": "sections[0].text", "offset": 5},
            }.items()
        },
        "chunks": ("open_paper", {"hit_id": hit, "want": ["chunks"], "max_chars": 4}),
        "chunks_next": (
            "open_paper",
            {
                "hit_id": hit,
                "want": ["chunks", "fulltext"],
                "offset": 5,
                "max_chars_per_chunk": 6,
            },
        ),
        "toc": ("open_paper", {"hit_id": book, "want": ["toc"]}),
        "chapter": ("open_paper", {"hit_id": book, "want": ["chapter"], "chapter": 1}),
        "chapter_resume": (
            "open_paper",
            {
                "hit_id": book,
                "want": ["fulltext"],
                "chapter": 1,
                "offset": 23,
                "max_chars": 4,
            },
        ),
        "mid_scalar": ("open_paper", {**read, "offset": 4}),
        "past_end": ("open_paper", {**read, "offset": 99}),
        "open": ("open_paper", {**read, "max_chars": 4}),
        "resume": ("open_paper", {**read, "offset": 5}),
        "invalid_view": ("open_paper", {"hit_id": hit, "want": ["typo"]}),
        "invalid_second_view": (
            "open_paper",
            {"hit_id": hit, "want": ["metadata", "summary"]},
        ),
        "view_sequence": ("open_paper", {"hit_id": hit, "want": "metadata"}),
        "view_integer": ("open_paper", {"hit_id": hit, "want": [42]}),
        "missing_bare": ("open_paper", {"paper_id": "fffffffffffe"}),
        "mid_scalar_bare": (
            "open_paper",
            {"paper_id": hit.split(":")[1], "want": ["fulltext"], "offset": 4},
        ),
        "missing": ("open_paper", {"hit_id": "paperseed:000000000000"}),
        "vox": ("prepare_vox_text", {"text": "One. Two."}),
        "search_none": ("search_papers", {}),
        "search_empty": ("search_papers", {"q": " "}),
        "search_limit": ("search_papers", {"q": "ecology", "limit": 51}),
        "search_window": ("search_papers", {"q": "x", "limit_per_source": 201}),
        # Cache-only or cache-off calls never reach an external source.
        "search_null": (
            "search_papers",
            {"q": "ecology", "cache": "only", "sources": None, "limit": None},
        ),
        "search_repeat": (
            "search_papers",
            {"q": "ecology", "cache": "only", "sources": ["paperseed", "cache"]},
        ),
        "search_ignored": (
            "search_papers",
            {"q": "ecology", "cache": "only", "sources": ["crossref"]},
        ),
        "search_off": (
            "search_papers",
            {"q": "ecology", "cache": "off", "sources": ["paperseed"]},
        ),
        "search_full": (
            "search_papers",
            {"q": "ecology", "cache": "only", "detail": "full"},
        ),
        "open_null": ("open_paper", {"hit_id": hit, "doi": None, "want": None}),
        "open_repeat": ("open_paper", {"hit_id": hit, "want": ["metadata"] * 2}),
        "open_none": ("open_paper", {}),
        "open_empty": ("open_paper", {"hit_id": ""}),
        "open_two": ("open_paper", {"hit_id": hit, "doi": "10.1/x"}),
        "open_budget": ("open_paper", {**read, "max_chars": 32001}),
        "open_chapter": ("open_paper", {"hit_id": hit, "want": ["chapter"]}),
        "open_chapter_missing": ("open_paper", {**read, "chapter": 9}),
        "open_selector": (
            "open_paper",
            {"hit_id": hit, "selector": "metadata.title"},
        ),
        "query_all": (
            "query_paper",
            {"item_key": hit.split(":")[1], "selector": "", "attachment_key": None},
        ),
        "query_index": (
            "query_paper",
            {"item_key": hit.split(":")[1], "selector": "sections[9]"},
        ),
    }


def detail_probes(hit=None):
    text = {"attachment_key": "FILE2345"}
    # A valid DOI makes Rust contact Crossref. Port 1 keeps both away from a real browser.
    dead = "http://127.0.0.1:1"
    return {
        "fetch_none": ("fetch_paper", {}),
        "fetch_doi": ("fetch_paper", {"doi": "nope", "cdp_url": dead}),
        "fetch_force": ("fetch_paper", {"doi": "x", "cdp_url": dead, "force": "yes"}),
        "fetch_remote": (
            "fetch_paper",
            {"doi": "nope", "cdp_url": "http://10.0.0.5:9222"},
        ),
        "fetch_scheme": (
            "fetch_paper",
            {"doi": "nope", "cdp_url": "https://127.0.0.1:1"},
        ),
        "fetch_url": ("fetch_paper", {"doi": "nope", "cdp_url": "junk"}),
        "fetch_login": (
            "fetch_paper",
            {"doi": "nope", "cdp_url": "http://user:secret@127.0.0.1:1"},
        ),
        "tree_cached": (
            "get_paper_structure",
            {"item_key": hit.split(":")[1] if hit else ""},
        ),
        "skill_cached": (
            "prepare_paper_for_skill",
            {"item_key": hit.split(":")[1] if hit else ""},
        ),
        "tree_library": ("get_paper_structure", {"item_key": "ABCD2345"}),
        "skill_library": ("prepare_paper_for_skill", {"item_key": "ABCD2345"}),
        "collections": ("list_collections", {"limit": 1}),
        "collections_next": ("list_collections", {"start": 1}),
        "collections_top": ("list_collections", {"top_only": True}),
        "item": ("get_item", {"key": "ABCD2345"}),
        "pdf_index": ("get_pdf_text", {**text, "max_chars": 4}),
        "pdf_next": ("get_pdf_text", {**text, "offset": 5}),
        "indexed": ("get_item_fulltext", {**text, "max_chars": 4}),
        "indexed_next": ("get_item_fulltext", {**text, "offset": 5}),
        "indexed_end": ("get_item_fulltext", {**text, "offset": 99}),
        "indexed_boundary": ("get_item_fulltext", {**text, "offset": 4}),
        "indexed_missing": ("get_item_fulltext", {"attachment_key": "MISS2345"}),
        "indexed_budget": ("get_item_fulltext", {**text, "max_chars": 0}),
        "vox_none": ("prepare_vox_text", {}),
        "vox_attachment": ("prepare_vox_text", {**text, "max_chars_per_chunk": 5}),
        "vox_label": ("prepare_vox_text", {**text, "source_label": "River"}),
        "vox_item": ("prepare_item_for_vox", {"item_key": "ABCD2345"}),
        "vox_cached": (
            "prepare_item_for_vox",
            {"item_key": hit.split(":")[1] if hit else ""},
        ),
        # Access by DOI and accepted citation lookups contact live services in Rust.
        "access_none": ("resolve_source_access", {}),
        "access_url": (
            "resolve_source_access",
            {"url": "https://example.org/article?x=1&y=a b"},
        ),
        "access_relative": ("resolve_source_access", {"url": "article"}),
        "access_scheme": ("resolve_source_access", {"url": "file:///tmp/x"}),
        "access_doi": ("resolve_source_access", {"doi": "bad"}),
        "access_login": (
            "resolve_source_access",
            {"url": "https://user:secret@example.org/"},
        ),
        "cite_missing": ("get_citations", {"hit_id": "doi:10.1234/river"}),
        "cite_empty": ("get_citations", {"hit_id": "", "direction": "refs"}),
        "cite_scheme": ("get_citations", {"hit_id": hit, "direction": "refs"}),
        "cite_limit": (
            "get_citations",
            {"hit_id": "doi:10.1234/river", "direction": "refs", "limit": 26},
        ),
        "cite_offset": (
            "get_citations",
            {"hit_id": "doi:10.1234/river", "direction": "refs", "offset": 100001},
        ),
        # Rust searches live sources in prepare_search_result_for_vox. Only
        # inputs rejected before that search belong here.
        "vox_search_empty": ("prepare_search_result_for_vox", {"q": ""}),
    }


def write_probes():
    item = {"key": "ABCD2345", "version": 7}
    group = {"key": "SUBC2345", "version": 7}
    article = {"item_type": "journalArticle", "title": "T"}
    faulty = {
        "item_type": "",
        "title": " ",
        "creators": [{"creator_type": "author"}],
        "tags": [{"tag": ""}],
        "doi": "bad",
        "isbn": "123",
    }
    return {
        "validate": ("validate_item", {"item": article}),
        "validate_faulty": ("validate_item", {"item": faulty}),
        "validate_untitled": (
            "validate_item",
            {"item": {"item_type": "journalArticle"}},
        ),
        "validate_keys": (
            "validate_item",
            {"item": {**article, "collections": ["bad"], "parent_item": ""}},
        ),
        "validate_missing": ("validate_item", {}),
        "validate_type": ("validate_item", {"item": {}}),
        "create_faulty": ("create_item", {"item": faulty}),
        "create": ("create_item", {"item": article}),
        "group_blank": ("create_collection", {"name": " "}),
        "group_create": ("create_collection", {"name": "N"}),
        "update_blank": ("update_item", {"item": {**item, "title": " "}}),
        "update_missing": ("update_item", {"item": {}}),
        "update_unversioned": (
            "update_item",
            {"item": {"key": "ABCD2345", "title": "New"}},
        ),
        "update_nothing": ("update_item", {"item": item}),
        "update": ("update_item", {"item": {**item, "title": "New"}}),
        "group_parent": (
            "create_collection",
            {"name": "N", "parent_collection": ""},
        ),
        "group_rename": ("update_collection", {"collection": {**group, "name": " "}}),
        "group_update": ("update_collection", {"collection": {**group, "name": "N"}}),
        "delete_blank": ("delete_item", {"item": {"key": "", "version": 7}}),
        "delete_path": (
            "delete_item",
            {"item": {"key": "../collections/SUBC2345", "version": 7}},
        ),
        "delete_stale": ("delete_item", {"item": {**item, "version": 3}}),
        "delete": ("delete_item", {"item": item}),
        "group_delete_blank": (
            "delete_collection",
            {"collection": {"key": "", "version": 7}},
        ),
        "group_delete": ("delete_collection", {"collection": group}),
    }


def write_calls(binary, home, env):
    """Run each change on a fresh library, and compare what it left behind."""
    results = {}
    for label, (name, args) in write_probes().items():
        with writable_library() as api:
            local = {
                **env,
                "PAPERBRIDGE_CLOUD_API_BASE": api.base,
                "PAPERBRIDGE_ALLOW_WRITES": "1",
            }
            with server(binary, "full", home, local) as rpc:
                rpc(
                    "initialize",
                    protocolVersion="2025-06-18",
                    capabilities={},
                    clientInfo={"name": "contract-check", "version": "1"},
                )
                rpc("notifications/initialized")
                results["write_" + label] = {
                    **call(rpc, name, args),
                    "stored": api.store,
                }
    return results


def indexed(items):
    result = {item["name"]: item for item in items}
    if len(items) != len(result):
        raise ValueError("Duplicate MCP names")
    return result


def call(rpc, name, args):
    reply = rpc("tools/call", name=name, arguments=args)
    if "error" in reply:
        return {"error": reply["error"]}
    result = reply["result"]
    # Ignore JSON whitespace but never accept a mismatched text fallback.
    if "structuredContent" in result:
        content = result["content"]
        if (
            len(content) != 1
            or content[0]["type"] != "text"
            or decode(content[0]["text"]) != result["structuredContent"]
        ):
            raise ValueError(f"Inconsistent content: {name}")
        result = {k: v for k, v in result.items() if k != "content"}
    return {"result": result}


def inspect_profile(binary, profile, home, env, hit, book):
    with server(binary, profile, home, env) as rpc:
        init = rpc(
            "initialize",
            protocolVersion="2025-06-18",
            capabilities={},
            clientInfo={"name": "contract-check", "version": "1"},
        )["result"]
        rpc("notifications/initialized")
        tools = indexed(rpc("tools/list")["result"]["tools"])
        prompts = rpc("prompts/list")
        listed = indexed(prompts["result"]["prompts"]) if "result" in prompts else {}
        return {
            "session": {
                "protocol": init["protocolVersion"],
                "capabilities": init["capabilities"],
            },
            "tools": tools,
            "prompts": {
                name: {
                    "descriptor": desc,
                    "body": rpc("prompts/get", name=name, arguments={})["result"],
                }
                for name, desc in listed.items()
            },
            "calls": {
                label: call(rpc, name, args)
                for label, (name, args) in (
                    probes(hit, book) | detail_probes(hit)
                ).items()
            },
        }


def verify_reference(profile, ref, golden):
    schemas = {
        name: fingerprint(
            [tool["inputSchema"], tool["outputSchema"], tool["annotations"]]
        )
        for name, tool in ref["tools"].items()
    }
    guide = ref["prompts"]["paperbridge_skill"]["body"]["messages"]
    expected = golden[profile]
    if (
        schemas != expected["tools"]
        or sorted(ref["prompts"]) != expected["prompts"]
        or ref["session"]["protocol"] != expected["protocol"]
        or guide[0]["content"]["text"]
        != (GOLDEN.parent / "rust-2.5.0/skill.md").read_text()
    ):
        raise ValueError(f"Reference drift: {profile} surface")
    calls = ref["calls"]
    for label in ("search", "open"):
        if calls[label]["result"]["structuredContent"] != golden["core"][label]:
            raise ValueError(f"Reference drift: {profile} {label}")
    if (
        calls["resume"]["result"]["structuredContent"]["fulltext"]["content"]
        != TEXT[4:]
    ):
        raise ValueError("Reference continuation changed")
    if (
        calls["items_first"]["result"]["structuredContent"]["next_offset"] != 1
        or calls["items_next"]["result"]["structuredContent"]["hits"][0]["key"]
        != "TEST2345"
        or calls["items_empty"]["result"]["structuredContent"]["hits"]
        or calls["items_all"]["result"]["structuredContent"]["total_count"] != 2
    ):
        raise ValueError("Library fixture mismatch")
    if (
        calls["toc"]["result"]["structuredContent"]["toc"]["total_chapters"] != 2
        or calls["chunks"]["result"]["structuredContent"]["chunks_page"]["next_offset"]
        != 5
    ):
        raise ValueError("Reference document paging changed")
    if calls["empty"]["result"]["structuredContent"]["hits"]:
        raise ValueError("Empty discovery probe unexpectedly matched a document")
    if (
        calls["selection"]["result"]["structuredContent"]["structure"] != "Café"
        or calls["section_level"]["result"]["structuredContent"]["structure"] != 1
    ):
        raise ValueError("Structure fixture changed")
    if (
        calls["item_open"]["result"]["structuredContent"]["fulltext"]["next_offset"]
        != 5
        or calls["attachment_resume"]["result"]["structuredContent"]["fulltext"][
            "content"
        ]
        != " ecology 🐟"
    ):
        raise ValueError("Attachment continuation changed")
    if (
        calls["query_cached"]["result"]["structuredContent"]["value"] != TEXT.strip()
        or calls["query_body"]["result"]["structuredContent"]["value"]
        != "Café ecology 🐟"
    ):
        raise ValueError("Query reference changed")
    errors = {
        "invalid_view",
        "missing",
        "mid_scalar",
        "invalid_second_view",
        "view_sequence",
        "view_integer",
        "missing_bare",
        "mid_scalar_bare",
        "items_limit",
        "items_unknown",
        "items_timeout",
        "doi_missing",
        "doi_type",
        "doi_invalid",
        "search_none",
        "search_empty",
        "search_limit",
        "search_window",
        "open_none",
        "open_empty",
        "open_two",
        "open_budget",
        "open_chapter",
        "open_chapter_missing",
        "open_selector",
        "query_index",
    }
    for label in errors:
        data = calls[label]["error"]["data"]
        if (
            data["recovery"] != [{"tool": "backend_info", "arguments": {}}]
            or data["reason"] != calls[label]["error"]["message"]
            or data["retryable"] is not False
        ):
            raise ValueError(f"Reference recovery changed: {label}")
    if profile == "core":
        errors.add("vox")
        errors.update(detail_probes())
    else:
        errors |= {
            "fetch_none",
            "fetch_force",
            "fetch_remote",
            "fetch_scheme",
            "fetch_url",
            "fetch_login",
            "access_none",
            "access_relative",
            "access_scheme",
            "access_doi",
            "cite_missing",
            "cite_empty",
            "cite_scheme",
            "cite_limit",
            "cite_offset",
        }
        errors |= {"indexed_boundary", "indexed_budget", "vox_none", "vox_search_empty"}
        if (
            calls["indexed"]["result"]["structuredContent"]["next_offset"] != 5
            or calls["item"]["result"]["structuredContent"]["attachments"][0]["key"]
            != "FILE2345"
        ):
            raise ValueError("Reference library handoff changed")
    for label, response in calls.items():
        if label in errors:
            if response["error"]["code"] != -32602:
                raise ValueError(f"Unexpected reference rejection: {label}")
        elif response["result"]["isError"] != (label == "indexed_missing"):
            raise ValueError(f"Reference probe failed: {label}")


def compare(expected, actual):
    report = {}
    for category, items in expected.items():
        observed = actual.get(category, {})
        rows = {}
        for name in sorted(items.keys() | observed.keys()):
            if name not in observed:
                status = "missing" if actual else "unavailable"
            elif name not in items:
                status = "extra"
            elif fingerprint(items[name]) == fingerprint(observed[name]):
                status = "match"
            elif category in {"tools", "prompts"}:
                a, b = items[name], observed[name]
                status = "different: " + ", ".join(
                    k
                    for k in sorted(a.keys() | b.keys())
                    if k not in a
                    or k not in b
                    or fingerprint(a[k]) != fingerprint(b[k])
                )
            else:
                status = "different"
            rows[name] = status
        report[category] = rows
    return report


def seed(binary, home, env):
    """Store two documents with Rust. Returns their hit IDs."""
    (home / "book.txt").write_text(
        "Preface.\n\nChapter 1: River\n\nCafé water.\n\nChapter 2: Forest\n\nTrees.\n"
    )
    hits = []
    for name, title in (
        ("doc.txt", "River ecology"),
        ("book.txt", "Watershed handbook"),
    ):
        saved = subprocess.run(
            [binary, "--json", "paperseed", "corpus", "import", name, "--title", title],
            env=env,
            cwd=home,
            capture_output=True,
            check=True,
            timeout=15,
        )
        hits.append("paperseed:" + decode(saved.stdout)["metadata"]["id"])
    return hits


def places(home, api):
    """What differs between two runs: the disposable folder and the loopback address."""
    return {"@HOME@": str(home), "@API@": api.base}


def record(reference, profile, home, env, api):
    """The answers of Rust as it gave them, and the corpus that they are about."""
    hits = seed(reference, home, env)
    corpus = {
        str(path.relative_to(home)): base64.b64encode(
            path.read_bytes().replace(str(home).encode(), b"@HOME@")
        ).decode()
        for path in sorted((home / "corpus").rglob("*"))
        if path.is_file()
    }
    answers = inspect_profile(reference, profile, home, env, *hits)
    if profile == "full":
        answers["calls"] |= write_calls(reference, home, env)
    text = json.dumps({"hits": hits, "corpus": corpus, "answers": answers})
    for name, value in places(home, api).items():
        text = text.replace(value, name)
    return json.loads(text)


def replay(saved, home, api):
    text = json.dumps(saved)
    for name, value in places(home, api).items():
        text = text.replace(name, value)
    saved = json.loads(text)
    for name, content in saved["corpus"].items():
        path = home / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(
            base64.b64decode(content).replace(b"@HOME@", str(home).encode())
        )
    return saved["hits"], saved["answers"]


@contextmanager
def fixture():
    with tempfile.TemporaryDirectory() as tmp, library() as api:
        # Answers count the characters of paths, so every run needs one length.
        home = Path(tmp) / ("h" * (120 - len(tmp)))
        home.mkdir()
        env = sandbox(home)
        env.update(
            PAPERBRIDGE_ALLOW_ZOTERO="1", PAPERBRIDGE_LOOPBACK_FIXTURE_KEY="fixture"
        )
        config = home / "config.toml"
        config.write_text(config.read_text().replace("http://127.0.0.1:1", api.base))
        yield home, env, api


def inspect_pair(reference, candidate, profile, golden, writes=False):
    with fixture() as (home, env, api):
        if reference.suffix == ".gz":
            saved = json.loads(gzip.decompress(reference.read_bytes()))[profile]
            hits, ref = replay(saved, home, api)
            if not writes:
                ref["calls"] = {
                    k: v for k, v in ref["calls"].items() if not k.startswith("write_")
                }
            verify_reference(
                profile,
                ref
                | {
                    "calls": {
                        k: v
                        for k, v in ref["calls"].items()
                        if not k.startswith("write_")
                    }
                },
                golden,
            )
        else:
            hits = seed(reference, home, env)
            ref = inspect_profile(reference, profile, home, env, *hits)
            verify_reference(profile, ref, golden)
            if writes and profile == "full":
                ref["calls"] |= write_calls(reference, home, env)
        try:
            actual = inspect_profile(candidate, profile, home, env, *hits)
            if writes and profile == "full":
                actual["calls"] |= write_calls(candidate, home, env)
        except (
            ValueError,
            KeyError,
            TypeError,
            IndexError,
            OSError,
            TimeoutError,
        ) as exc:
            # Never print raw responses or silently omit an unavailable profile.
            return {
                "status": f"unavailable ({type(exc).__name__})",
                "matrix": compare(ref, {}),
            }
        matrix = compare(ref, actual)
        ok = all(v == "match" for rows in matrix.values() for v in rows.values())
        return {"status": "match" if ok else "different", "matrix": matrix}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "reference", type=Path, help="Rust program, or its saved answers (.json.gz)"
    )
    parser.add_argument("candidate", type=Path)
    parser.add_argument(
        "--record", action="store_true", help="save the answers to CANDIDATE instead"
    )
    parser.add_argument(
        "--expect",
        type=Path,
        help="fail only if the --json report differs from this file",
    )
    parser.add_argument(
        "--json", action="store_true", help="print the complete comparison matrix"
    )
    parser.add_argument(
        "--writes",
        action="store_true",
        help="also change disposable loopback libraries (full profile)",
    )
    args = parser.parse_args()
    golden = decode(GOLDEN.read_bytes())
    if args.record:
        saved = {}
        for profile in ("core", "full"):
            with fixture() as (home, env, api):
                saved[profile] = record(
                    args.reference.resolve(), profile, home, env, api
                )
        text = json.dumps(saved, sort_keys=True).encode()
        args.candidate.write_bytes(gzip.compress(text, mtime=0))
        return 0
    reports = {
        p: inspect_pair(
            args.reference.resolve(), args.candidate.resolve(), p, golden, args.writes
        )
        for p in ("core", "full")
    }
    if args.expect:
        expected = json.loads(args.expect.read_text())
        changed = [
            f"{profile} {group} {name}: {expected[profile]['matrix'][group].get(name)} -> {status}"
            for profile, report in reports.items()
            for group, rows in report["matrix"].items()
            for name, status in rows.items()
            if expected[profile]["matrix"][group].get(name) != status
        ]
        print("\n".join(changed) or "Same as expected")
        return int(reports != expected)
    if args.json:
        print(json.dumps(reports, indent=2))
    else:
        for profile, report in reports.items():
            print(f"{profile}: {report['status']}")
            for group, rows in report["matrix"].items():
                for status in sorted(set(rows.values())):
                    names = ", ".join(
                        name for name, value in rows.items() if value == status
                    )
                    print(f"  {group} [{status}]: {names}")
    return int(any(report["status"] != "match" for report in reports.values()))


if __name__ == "__main__":
    raise SystemExit(main())
