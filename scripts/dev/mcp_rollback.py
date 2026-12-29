"""Check that Rust works unchanged after C++ has used the same home."""

import argparse
import hashlib
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

from library_fixture import library
from mcp_parity import fingerprint, inspect_profile
from reference_contract import decode, sandbox

BOOK = "Preface.\n\nChapter 1: River\n\nCafé water.\n\nChapter 2: Forest\n\nTrees.\n"


def files(home):
    return {
        str(path.relative_to(home)): hashlib.sha256(path.read_bytes()).hexdigest()
        for path in sorted(home.rglob("*"))
        if path.is_file()
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path)
    args = parser.parse_args()
    rust, cpp = args.reference.resolve(), args.candidate.resolve()
    with TemporaryDirectory() as tmp, library() as api:
        home = Path(tmp)
        env = sandbox(home)
        env.update(
            PAPERBRIDGE_ALLOW_ZOTERO="1", PAPERBRIDGE_LOOPBACK_FIXTURE_KEY="fixture"
        )
        config = home / "config.toml"
        config.write_text(config.read_text().replace("http://127.0.0.1:1", api.base))
        (home / "book.txt").write_text(BOOK)

        def run(binary, *command):
            return subprocess.check_output(
                [binary, *command], env=env, cwd=home, timeout=30
            )

        ids = []
        for name, title in (("doc.txt", "River ecology"), ("book.txt", "Handbook")):
            saved = run(
                rust,
                *("--json", "paperseed", "corpus", "import", name, "--title", title),
            )
            ids.append("paperseed:" + decode(saved)["metadata"]["id"])

        def calls(binary, profile):
            return inspect_profile(binary, profile, home, env, *ids)["calls"]

        # The first Rust session may build its own index. Measure after it.
        calls(rust, "full")
        before, kept = calls(rust, "full"), files(home)
        for profile in ("core", "full"):
            calls(cpp, profile)
        added_by_reads = files(home).keys() - kept.keys()
        run(cpp, "--json", "paperseed", "corpus", "reindex")
        after = files(home)
        changed = [name for name, digest in kept.items() if after.get(name) != digest]
        if changed or added_by_reads:
            raise SystemExit(f"Changed: {changed} Added: {sorted(added_by_reads)}")
        again = calls(rust, "full")
        moved = [k for k in before if fingerprint(before[k]) != fingerprint(again[k])]
        if moved:
            raise SystemExit(f"Rust results changed after rollback: {moved}")
        added = sorted(after.keys() - kept.keys())
        print(f"{len(before)} Rust calls and {len(kept)} files unchanged; added {added}")


if __name__ == "__main__":
    main()
