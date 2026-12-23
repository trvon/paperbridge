"""Record or check the public tool contract embedded in the C++ server."""

import argparse
import json
import tempfile
from pathlib import Path

from reference_contract import GOLDEN, decode, fingerprint, sandbox, server

CONTRACT = Path(__file__).resolve().parents[2] / "src/cli/contract.json"
PARTS = ("inputSchema", "outputSchema", "annotations")


def advertised(binary):
    with tempfile.TemporaryDirectory() as tmp:
        home = Path(tmp)
        with server(binary, "full", home, sandbox(home)) as rpc:
            rpc(
                "initialize",
                protocolVersion="2025-06-18",
                capabilities={},
                clientInfo={"name": "contract", "version": "1"},
            )
            rpc("notifications/initialized")
            tools = rpc("tools/list")["result"]["tools"]
    return {t["name"]: {k: t[k] for k in ("description", *PARTS)} for t in tools}


def header(tools):
    """Split the text: compilers need not support literals over 64 KiB."""
    text = json.dumps(tools, separators=(",", ":"), sort_keys=True)
    parts = [text[i : i + 16000] for i in range(0, len(text), 16000)]
    rows = "".join(f'    R"pbContract({part})pbContract",\n' for part in parts)
    return (
        "#pragma once\n#include <string_view>\n\nnamespace paperbridge {\n"
        f"inline constexpr std::string_view kContract[] = {{\n{rows}}};\n"
        "} // namespace paperbridge\n"
    )


def check(tools):
    """The golden fixture pins schemas and annotations, not descriptions."""
    golden = decode(GOLDEN.read_bytes())["full"]["tools"]
    actual = {n: fingerprint([t[k] for k in PARTS]) for n, t in tools.items()}
    if actual != golden:
        raise SystemExit("Contract differs from the reference fixture")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--record", type=Path, help="reference binary to read")
    parser.add_argument("--header", type=Path, help="C++ header to write")
    args = parser.parse_args()
    if args.record:
        tools = advertised(args.record.resolve())
        check(tools)
        CONTRACT.write_text(json.dumps(tools, indent=1, sort_keys=True) + "\n")
    contract = decode(CONTRACT.read_bytes())
    check(contract)
    if args.header:
        args.header.write_text(header(contract))
