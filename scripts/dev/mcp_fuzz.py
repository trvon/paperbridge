"""Send schema-shaped and hostile calls to every tool. Loopback fixtures only.

A lost reply, a server exit, an internal error or a rejected fixture reply
fails the run. Use a
sanitizer build: see docs/audits/mcp-parity.md.
"""

import argparse
import json
import random
import time
from collections import Counter
from pathlib import Path
from tempfile import TemporaryDirectory

from browser_fixture import Web, fake_chrome
from library_fixture import library
from mcp_schemas import provider
from reference_contract import sandbox, server
from write_fixture import writable_library

PAPER = {"id": "0123456789ab", "title": "River ecology", "doi": "10.1234/river"}
TEXTS = [
    *("", "  ", "River", "doi:10.1234/river", "10.1234/river", "arxiv:2401.01234"),
    *("https://openalex.org/W1", "ABCD2345", "SUBC2345", "FILE2345", "../x"),
    *("0123456789ab", "paperseed:0123456789ab", "sections[0].text", "metadata.title"),
    *("sections[99999999999].x", "a" * 3000, "é🐟" * 50, "\n\t", "%00", "{url}"),
    *("isbn:9780306406157", "journalArticle", "crossref", "paperseed"),
]
NUMBERS = [
    *(-1, 0, 1, 2, 3, 7, 10, 24, 25, 26, 49, 50, 100, 199, 200, 9990, 9996, 9999),
    *(10000, 10001, 100000, 32000, 32001, 2**31, 2**32, 2**53, 2**63 - 1, 2**64 - 1),
]


def value(rng, spec, root):
    if rng.random() < 0.03:
        return rng.choice([None, True, -1, 1.5, "", [], {}, "x"])
    if not isinstance(spec, dict):
        return rng.choice(TEXTS)
    if "$ref" in spec:
        return value(rng, root["$defs"][spec["$ref"].split("/")[-1]], root)
    for choice in ("anyOf", "oneOf"):
        if choice in spec:
            return value(rng, rng.choice(spec[choice]), root)
    if "enum" in spec:
        return rng.choice(spec["enum"])
    if "const" in spec:
        return spec["const"]
    kind = spec.get("type")
    kind = rng.choice(kind) if isinstance(kind, list) else kind
    if kind == "string":
        return rng.choice(TEXTS)
    if kind == "integer":
        low, high = spec.get("minimum", 0), spec.get("maximum", 2**63 - 1)
        near = rng.randint(low, min(high, low + 50))
        return rng.choice([low, high, near, rng.choice(NUMBERS)])
    if kind == "boolean":
        return rng.random() < 0.5
    if kind == "array":
        return [value(rng, spec.get("items"), root) for _ in range(rng.randint(0, 3))]
    if kind == "object" or "properties" in spec:
        needed = spec.get("required", [])
        return {
            name: value(rng, field, root)
            for name, field in spec.get("properties", {}).items()
            if rng.random() < (0.97 if name in needed else 0.4)
        }
    return None


def session(rng, binary, end, outcomes):
    fixture = rng.choice([library, writable_library])
    web = Web()
    web.html("https://doi.org/10.1234/river", "<title>Article</title>")
    with (
        TemporaryDirectory() as tmp,
        fixture() as api,
        provider() as port,
        fake_chrome(web) as chrome,
    ):
        home = Path(tmp)
        env = sandbox(home)
        (home / "corpus").mkdir()
        (home / "corpus/corpus.json").write_text(
            json.dumps({"papers": [{"paper": {"metadata": PAPER}}]})
        )
        env.update(
            PAPERBRIDGE_ALLOW_ZOTERO="1",
            PAPERBRIDGE_ALLOW_WRITES="1",
            PAPERBRIDGE_LOOPBACK_FIXTURE_KEY="fixture",
            PAPERBRIDGE_CLOUD_API_BASE=api.base,
            PAPERBRIDGE_ALLOW_PROVIDERS="1",
            PAPERBRIDGE_ALLOW_BROWSER="1",
            PAPERBRIDGE_PROVIDER_FIXTURE_PORT=str(port),
            # Stop on the first report: stderr is not read.
            ASAN_OPTIONS="symbolize=0:detect_leaks=0:halt_on_error=1",
            UBSAN_OPTIONS="symbolize=0:halt_on_error=1",
        )
        with server(binary, "full", home, env) as rpc:
            rpc(
                "initialize",
                protocolVersion="2025-06-18",
                capabilities={},
                clientInfo={"name": "fuzz", "version": "1"},
            )
            rpc("notifications/initialized")
            tools = rpc("tools/list")["result"]["tools"]
            for _ in range(150):
                if time.monotonic() > end:
                    return
                tool = rng.choice(tools)
                schema = tool["inputSchema"]
                args = value(rng, schema, schema)
                args = args if isinstance(args, dict) else {}
                if "timeout_ms" in schema.get("properties", {}):
                    args["timeout_ms"] = 1500
                if tool["name"] == "fetch_paper":
                    # Never the default port: that can be a browser someone uses.
                    ends = [chrome.url, chrome.url, "http://127.0.0.1:1", "x"]
                    args["cdp_url"] = rng.choice(ends)
                last = json.dumps([tool["name"], args])[:2000]
                try:
                    reply = rpc("tools/call", name=tool["name"], arguments=args)
                except (ValueError, OSError, TimeoutError) as error:
                    raise SystemExit(f"No valid reply to {last}") from error
                if "error" in reply:
                    code = str(reply["error"]["code"])
                    if code != "-32602":
                        raise SystemExit(f"Error {code} for {last}")
                else:
                    body = reply["result"]
                    failed = body.get("isError")
                    code = body["structuredContent"]["error"] if failed else "ok"
                    if code == "invalid_response":
                        raise SystemExit(f"Rejected a fixture reply for {last}")
                outcomes[code] += 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--seconds", type=float, default=30)
    args = parser.parse_args()
    rng = random.Random(args.seed)
    outcomes = Counter()
    end = time.monotonic() + args.seconds
    while time.monotonic() < end:
        session(rng, args.candidate.resolve(), end, outcomes)
    print(f"seed {args.seed}: {outcomes.total()} calls", dict(outcomes.most_common()))


if __name__ == "__main__":
    main()
