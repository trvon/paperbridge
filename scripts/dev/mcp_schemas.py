"""Validate every advertised MCP schema against disposable loopback calls."""

import argparse
import json
import threading
from contextlib import contextmanager
from copy import deepcopy
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from importlib import import_module
from pathlib import Path
from tempfile import TemporaryDirectory

from browser_fixture import Web, fake_chrome
from library_fixture import library
from reference_contract import sandbox, server, tool_result
from write_fixture import writable_library


def validator(schema):
    # No remote schema resolution, including during a candidate comparison.
    def local(node):
        if isinstance(node, dict):
            for key, value in node.items():
                if key in ("$id", "$dynamicRef") or (
                    key == "$ref" and not value.startswith("#/")
                ):
                    raise ValueError("Expected local schema definitions")
                local(value)
        elif isinstance(node, list):
            for child in node:
                local(child)

    local(schema)
    draft = import_module("jsonschema").Draft202012Validator
    draft.check_schema(schema)
    return draft(schema)


@contextmanager
def provider():
    """Serve one synthetic Crossref work and its OpenAlex record."""

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, format, *args):
            pass

        def do_GET(self):
            body = {"is_retracted": True}
            if self.path.startswith("/openalex/"):
                key = "https://openalex.org/W1"
                row = {"id": key, "display_name": "River ecology"}
                body |= {**row, "referenced_works": [key], "results": [row]}
                body["meta"] = {"count": 1}
            if self.path.startswith("/crossref/"):
                notice = {"type": "correction", "source": "publisher"}
                work = {"DOI": "10.1234/river", "title": ["River ecology"]}
                body = {"message": {**work, "updated-by": [notice]}}
                if "?" in self.path:
                    body = {"message": {"items": [{**work, "type": "book"}]}}
            data = json.dumps(body).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as api:
        worker = threading.Thread(target=api.serve_forever, args=(0.02,))
        worker.start()
        try:
            yield api.server_port
        finally:
            api.shutdown()
            worker.join()


def expect(check, value, valid=True):
    if check.is_valid(value) != valid:
        raise ValueError(f"Expected valid={valid}: {str(value)[:200]}")


def rejected(outputs, value, mutations):
    outputs.validate(value)
    for path, bad in mutations:
        changed = deepcopy(value)
        parent = changed
        for key in path[:-1]:
            parent = parent[key]
        parent[path[-1]] = bad
        expect(outputs, changed, False)
    for key in outputs.schema["required"]:
        expect(outputs, {k: v for k, v in value.items() if k != key}, False)


def failure(rpc, name, code, **arguments):
    """Execution failures use the shared envelope, not the success schema."""
    result = rpc("tools/call", name=name, arguments=arguments)["result"]
    body = result["structuredContent"]
    if (
        not result["isError"]
        or body["error"] != code
        or set(body) != {"error", "reason", "retryable", "try", "recovery"}
    ):
        raise ValueError(f"{name}: expected a {code} envelope")
    for action in body["recovery"]:
        tool_result(rpc, action["tool"], **action["arguments"])


def check_items(rpc, tools):
    tool = tools["search_items"]
    inputs = validator(tool["inputSchema"])
    outputs = validator(tool["outputSchema"])
    for args in ({}, {"query": None, "limit": None}, {"q": "", "timeout_ms": 60000}):
        expect(inputs, args)
        outputs.validate(tool_result(rpc, "search_items", **args))
    for args in ({"limit": -1}, {"tag": 5}, {"extra": 1}, {"timeout_ms": 0}):
        expect(inputs, args, False)
        if "error" not in rpc("tools/call", name="search_items", arguments=args):
            raise ValueError(f"search_items accepted {args}")
    outputs.validate(tool_result(rpc, "search_items", start=1, limit=1))
    rejected(
        outputs,
        tool_result(rpc, "search_items", query="River", limit=1),
        [
            (("count_kind",), "total"),
            (("total_count",), -1),
            (("next_offset",), "1"),
            (("hits",), {}),
            (("hits", 0, "key"), None),
            (("hits", 0, "creators"), [5]),
        ],
    )
    failure(rpc, "search_items", "timeout", q="slow", timeout_ms=80)


def check_doi(rpc, tools):
    tool = tools["resolve_doi"]
    inputs = validator(tool["inputSchema"])
    for args in ({"doi": "10.1234/river", "timeout_ms": 1}, {"doi": "x", "extra": 1}):
        expect(inputs, args)
    for args in ({}, {"doi": None}, {"doi": "10.1234/river", "timeout_ms": 60001}):
        expect(inputs, args, False)
        if "error" not in rpc("tools/call", name="resolve_doi", arguments=args):
            raise ValueError(f"resolve_doi accepted {args}")
    work = tool_result(rpc, "resolve_doi", doi="10.1234/river")
    if not work["openalex_only_retracted"] or len(work["notices"]) != 1:
        raise ValueError("Missing synthetic notices")
    rejected(
        validator(tool["outputSchema"]),
        work,
        [
            (("title",), 5),
            (("authors",), None),
            (("notices", 0, "type"), None),
            (("notices_checked",), "crossref"),
            (("openalex_only_retracted",), "yes"),
        ],
    )


def check_backend(rpc, tools):
    info = tools["backend_info"]
    inputs = validator(info["inputSchema"])
    outputs = validator(info["outputSchema"])
    inputs.validate({})
    if inputs.is_valid([]):
        raise ValueError("backend_info accepted array arguments")
    outputs.validate(tool_result(rpc, "backend_info"))
    tool_result(rpc, "search_items", query="river")
    after = tool_result(rpc, "backend_info")
    outputs.validate(after)
    if after["request_router"]["attempts"] != 1:
        raise ValueError("Missing loopback attempt")
    for path, value in [
        (("mode",), False),
        (("request_router", "requests"), -1),
        (("request_router", "last_event", "status"), 65536),
        (("request_router", "last_event", "attempt"), 256),
        (("request_router", "components", 0, "total_queue_ms"), "x"),
    ]:
        changed = deepcopy(after)
        parent = changed
        for key in path[:-1]:
            parent = parent[key]
        parent[path[-1]] = value
        if outputs.is_valid(changed):
            raise ValueError(f"Accepted invalid value at {path}")


def check_outputs(rpc, tools):
    """Validate one successful result per remaining tool and its required fields."""
    item, text = {"item_key": "ABCD2345"}, {"attachment_key": "FILE2345"}
    every = ["metadata", "fulltext", "structure", "chunks", "toc"]
    calls = {
        "open_paper": {**item, "want": every},
        "query_paper": {**item, "selector": ""},
        "search_papers": {"q": "River"},
        "list_collections": {},
        "get_item": {"key": "ABCD2345"},
        "get_item_fulltext": text,
        "get_pdf_text": text,
        "get_paper_structure": item,
        "prepare_paper_for_skill": item,
        "get_citations": {"hit_id": "doi:10.1234/river", "direction": "refs"},
        "resolve_source_access": {"url": "https://example.org/article"},
        "validate_item": {"item": {"item_type": "journalArticle"}},
        "prepare_vox_text": text,
        "prepare_item_for_vox": item,
        "prepare_search_result_for_vox": {"q": "River"},
    }
    checked = {"backend_info", "resolve_doi", "search_items"}
    checked |= (writes().keys() | {"fetch_paper"}) & tools.keys()
    if tools.keys() - calls.keys() != checked:
        raise ValueError("Add a schema check for every advertised tool")
    for name in tools.keys() & calls.keys():
        expect(validator(tools[name]["inputSchema"]), calls[name])
        outputs = validator(tools[name]["outputSchema"])
        value = tool_result(rpc, name, **calls[name])
        outputs.validate(value)
        for key in outputs.schema.get("required", []):
            expect(outputs, {k: v for k, v in value.items() if k != key}, False)
    search = {"q": "River", "sources": ["crossref"], "detail": "full"}
    expect(validator(tools["search_papers"]["inputSchema"]), search)
    page = tool_result(rpc, "search_papers", **search)
    if len(page["hits"]) != 1:
        raise ValueError("Expected the synthetic Crossref hit")
    validator(tools["search_papers"]["outputSchema"]).validate(page)
    expect(validator(tools["open_paper"]["inputSchema"]), {"doi": "x", "url": "y"}, False)


def writes():
    item = {"key": "ABCD2345", "version": 7}
    group = {"key": "SUBC2345", "version": 7}
    return {
        "create_item": {"item": {"item_type": "book", "title": "T"}},
        "update_item": {"item": {**item, "title": "New"}},
        "delete_item": {"item": item},
        "create_collection": {"name": "N"},
        "update_collection": {"collection": {**group, "name": "N"}},
        "delete_collection": {"collection": group},
    }


def check_writes(binary):
    for name, args in writes().items():
        with TemporaryDirectory() as tmp, writable_library() as api:
            env = sandbox(Path(tmp))
            env.update(
                PAPERBRIDGE_ALLOW_ZOTERO="1",
                PAPERBRIDGE_ALLOW_WRITES="1",
                PAPERBRIDGE_LOOPBACK_FIXTURE_KEY="fixture",
                PAPERBRIDGE_CLOUD_API_BASE=api.base,
            )
            with server(binary, "full", Path(tmp), env) as rpc:
                rpc(
                    "initialize",
                    protocolVersion="2025-06-18",
                    capabilities={},
                    clientInfo={"name": "schemas", "version": "1"},
                )
                rpc("notifications/initialized")
                listed = rpc("tools/list")["result"]["tools"]
                tool = next(t for t in listed if t["name"] == name)
                if tool["annotations"]["readOnlyHint"]:
                    raise ValueError(f"{name} claims to be read-only")
                expect(validator(tool["inputSchema"]), args)
                value = tool_result(rpc, name, **args)
                outputs = validator(tool["outputSchema"])
                outputs.validate(value)
                for key in outputs.schema["required"]:
                    rest = {k: v for k, v in value.items() if k != key}
                    expect(outputs, rest, False)
                if len(api.writes) != 1:
                    raise ValueError(f"Expected one request from {name}")


def check_fetch(binary):
    """A stored paper, a sign-in page and a bad DOI, with a fake browser."""
    web, page = Web(), "https://doi.org/10.1234/river"
    with TemporaryDirectory() as tmp, provider() as port, fake_chrome(web) as chrome:
        env = sandbox(Path(tmp)) | {
            "PAPERBRIDGE_ALLOW_BROWSER": "1",
            "PAPERBRIDGE_ALLOW_PROVIDERS": "1",
            "PAPERBRIDGE_PROVIDER_FIXTURE_PORT": str(port),
        }
        with server(binary, "full", Path(tmp), env) as rpc:
            rpc(
                "initialize",
                protocolVersion="2025-06-18",
                capabilities={},
                clientInfo={"name": "schemas", "version": "1"},
            )
            rpc("notifications/initialized")
            listed = rpc("tools/list")["result"]["tools"]
            tool = next(t for t in listed if t["name"] == "fetch_paper")
            if tool["annotations"]["readOnlyHint"]:
                raise ValueError("fetch_paper claims to be read-only")
            outputs = validator(tool["outputSchema"])

            def fetch(status, doi="10.1234/river"):
                args = {"doi": doi, "cdp_url": chrome.url, "force": True}
                expect(validator(tool["inputSchema"]), args)
                value = tool_result(rpc, "fetch_paper", **args)
                outputs.validate(value)
                for key in outputs.schema["required"]:
                    rest = {k: v for k, v in value.items() if k != key}
                    expect(outputs, rest, False)
                if value["status"] != status:
                    raise ValueError(f"Expected {status}: {value}")

            fetch("failed", "nope")
            web.html(page, "<title>Article</title>")
            fetch("no_pdf")
            web.redirect(page, "https://login.microsoftonline.com/x")
            fetch("auth_required")
            web.pdf(page, b"%PDF-1.4\n" + b"x" * 9000 + b"\n%%EOF\n")
            fetch("ok")


def check(binary, profile):
    with TemporaryDirectory() as tmp, library() as api, provider() as port:
        home = Path(tmp)
        env = sandbox(home)
        env.update(
            PAPERBRIDGE_ALLOW_ZOTERO="1",
            PAPERBRIDGE_LOOPBACK_FIXTURE_KEY="fixture",
            PAPERBRIDGE_CLOUD_API_BASE=api.base,
            PAPERBRIDGE_ALLOW_PROVIDERS="1",
            PAPERBRIDGE_PROVIDER_FIXTURE_PORT=str(port),
        )
        with server(binary, profile, home, env) as rpc:
            rpc(
                "initialize",
                protocolVersion="2025-06-18",
                capabilities={},
                clientInfo={"name": "schemas", "version": "1"},
            )
            rpc("notifications/initialized")
            tools = {t["name"]: t for t in rpc("tools/list")["result"]["tools"]}
            check_backend(rpc, tools)
            check_doi(rpc, tools)
            check_items(rpc, tools)
            check_outputs(rpc, tools)
            print(f"{profile}: {len(tools)} tool schemas and controls passed")
            api.release.set()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("candidate", type=Path)
    args = parser.parse_args()
    for profile in ("core", "full"):
        check(args.candidate.resolve(), profile)
        if profile == "full":
            check_writes(args.candidate.resolve())
            check_fetch(args.candidate.resolve())
