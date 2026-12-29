"""Compare corpus import in two disposable homes, then read each corpus with Rust."""

import argparse
import hashlib
import json
import shutil
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

from pdf_fixture import river_pdf
from reference_contract import sandbox

IMPORT = ("--json", "paperseed", "corpus", "import")
INGEST = {
    "title": "Handbook",
    "doi": "10.5555/ABC",
    "arxiv_id": "2401.01234",
    "isbn": "978-1-4493-7332-0",
    "work_type": "book",
    "authors": ["Ada B"],
    "year": 2020,
    "venue": "V",
    "abstract_note": "About rivers",
    "license": "cc-by",
    "source_url": "https://example.org/a",
}
LICENSES = [
    "cc0",
    "CC0",
    "cc-zero",
    "cc-by",
    "CC-BY",
    "cc-by-sa",
    "cc_by",
    "cc-by-nc",
    "cc-by-nd",
    "cc-by-4.0",
    "mit",
    "unknown",
    "public-domain",
    "PUBLIC-DOMAIN",
    "publicdomain",
    "user-owned-private",
    "private",
    "open-access",
    "cc by",
    " cc-by ",
    "public domain",
    "CC BY 4.0",
    "user owned private",
    "cc zero",
    "",
    "cc-by\n",
    "CC  BY",
    "cc--by",
    "\tcc0",
    "cc by sa",
    "cc\tby",
    "ＣＣ-BY",
    "cc-by-sa-4.0",
    "user-owned",
    "USER-OWNED",
    "cc by-sa",
    "cc-by sa",
    "public_domain",
    "zero",
    "by",
    "sa",
]
# Rust looks up DOIs online. Never let either binary leave this machine.
LOCAL_ONLY = (
    "/usr/bin/sandbox-exec",
    "-p",
    '(version 1)(allow default)(deny network-outbound)(allow network-outbound (remote ip "localhost:*"))',
)
# What differs, and the Rust and candidate error codes. Causes: docs/audits/cpp-import.md.
EXPECTED = {
    "title_new": ("reply corpus", None, None),
    "ingested_again": ("reply corpus", None, None),
    "drop_text": ("corpus", None, None),
    "upper_pdf": ("reply corpus", None, None),
    "junk_pdf_deferred": ("exit reply corpus", None, "invalid_input"),
    "junk_pdf": ("reply", "invalid_input", "invalid_input"),
    "broken_pdf": ("reply", "invalid_input", "pdf_extraction_failed"),
    "missing": ("reply", "invalid_input", "invalid_input"),
    "folder": ("reply", "invalid_input", "invalid_input"),
    "latin": ("reply", "configuration_error", "invalid_input"),
}


def cases(home):
    def put(name, data):
        (home / name).write_bytes(data if isinstance(data, bytes) else data.encode())
        return name

    put("item.json", json.dumps(INGEST))
    (home / "folder").mkdir()
    a = put("a.txt", "River one.\n\nCafé two.\n")
    (home / "link.txt").symlink_to(put("target.txt", "linked"))
    yield "text", [a]
    yield "again", [a]
    yield "options", [a, "--title", "T", "--license", "cc-by"]
    yield "title_new", [a]
    yield "title_empty", [a, "--title", "", "--license", "private"]
    yield "title_spaces", [a, "--title", '  Two\n lines \t"q" \\ é \u2028 \x7f \x01']
    yield "drop_text", [a, "--title", "D", "--license", "cc0", "--no-fulltext"]
    yield "link", ["link.txt"]
    yield "markdown", [put("m.md", "# Heading\n\ntext")]
    yield "pdf", [put("r.pdf", river_pdf())]
    yield "pdf_deferred", [put("d.pdf", river_pdf() + b"\n"), "--no-fulltext"]
    yield "upper_pdf", [put("u.PDF", river_pdf() + b"\n\n")]
    yield "upper_text", [put("U.TXT", "upper")]
    yield "deferred", [put("later.txt", "later"), "--no-fulltext"]
    yield "empty", [put("e.txt", "")]
    yield "nul", [put("n.txt", "a\0b")]
    yield "binary", [put("b.bin", b"\0\xff\xfe\1")]
    for name in (
        "d.tar.gz",
        "noext",
        ".hidden",
        "sp ace.v1.txt",
        "i.markdown",
        "h.html",
        "dot.",
    ):
        yield "name " + name, [put(name, "content " + name)]
    for index, value in enumerate(LICENSES):
        yield (
            f"license {value!r}",
            [put(f"l{index}.txt", f"license {index}"), "--license", value],
        )
    yield "junk_pdf", [put("x.pdf", "junk")]
    yield "broken_pdf", [put("y.pdf", "%PDF-1.4 broken")]
    yield "latin", [put("latin.txt", b"caf\xe9")]
    yield "missing", ["missing.txt"]
    yield "folder", ["folder"]
    yield "junk_pdf_deferred", [put("z.pdf", "junk z"), "--no-fulltext"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path)
    args = parser.parse_args()
    rust, other = args.reference.resolve(), args.candidate.resolve()
    pdftotext = shutil.which("pdftotext")
    if not Path(LOCAL_ONLY[0]).exists():
        raise SystemExit(
            "Run on macOS. This check needs sandbox-exec to block the network."
        )
    if not pdftotext:
        raise SystemExit("Install pdftotext to compare PDF imports.")

    with TemporaryDirectory() as left, TemporaryDirectory() as right:
        arms = []
        for binary, tmp in ((rust, left), (other, right)):
            home = Path(tmp)
            env = sandbox(home) | {"PAPERBRIDGE_PDFTOTEXT": pdftotext}
            arms.append((binary, home, env, dict(cases(home))))

        def run(arm, binary, *command):
            _, home, env, _ = arm
            return subprocess.run(
                [*LOCAL_ONLY, binary, *command],
                env=env,
                cwd=home,
                capture_output=True,
                timeout=60,
                check=False,
            )

        def plain(arm, raw):
            return raw.decode().replace(str(arm[1]), "HOME")

        def state(arm):
            """The manifest text and every stored file, without staging or indexes."""
            root = arm[1] / "corpus"
            stored = {
                str(path.relative_to(root)): hashlib.sha256(
                    path.read_bytes()
                ).hexdigest()
                for kind in ("files", "text")
                for path in sorted((root / kind).rglob("*"))
                if path.is_file()
            }
            return plain(arm, (root / "corpus.json").read_bytes()), stored

        def restore():
            """Give both arms the same corpus so one difference cannot cause the next."""
            source, target = arms[0][1] / "corpus", arms[1][1] / "corpus"
            shutil.rmtree(target)
            shutil.copytree(source, target)
            manifest = target / "corpus.json"
            manifest.write_text(
                manifest.read_text().replace(str(arms[0][1]), str(arms[1][1]))
            )

        found, total = {}, 0

        def compare(name, results):
            nonlocal total
            total += 1
            views = [
                (
                    result.returncode,
                    json.loads(plain(arm, result.stdout or result.stderr)),
                    state(arm),
                )
                for arm, result in zip(arms, results, strict=True)
            ]
            if views[0] != views[1]:
                parts = zip(("exit", "reply", "corpus"), *views, strict=True)
                found[name] = (
                    " ".join(part for part, a, b in parts if a != b),
                    *(view[1].get("error") for view in views),
                )
                restore()

        for name in arms[0][3]:
            compare(name, [run(arm, arm[0], *IMPORT, *arm[3][name]) for arm in arms])
        # Rust records full metadata in both corpora. Import the same file over it.
        ingest = ("--json", "paperseed", "corpus", "ingest", "--metadata", "item.json")
        for arm in arms:
            (arm[1] / "h.txt").write_text("handbook zebra")
            run(arm, rust, *ingest, "--file", "h.txt").check_returncode()
        compare("ingested_again", [run(arm, arm[0], *IMPORT, "h.txt") for arm in arms])

        print(f"{total - len(found)}/{total} imports match")
        for name, actual in found.items():
            print(f"  {name}: {actual}")
        expected = {} if other == rust else EXPECTED
        if found != expected:
            wrong = [k for k in found | expected if found.get(k) != expected.get(k)]
            raise SystemExit(f"Unexpected result: {wrong}")

    if other != rust:
        check_readers(rust, other, pdftotext)


def check_readers(rust, other, pdftotext):
    """Rust must read, index and extend a corpus that the candidate has changed."""
    with TemporaryDirectory() as tmp:
        home = Path(tmp)
        env = sandbox(home) | {"PAPERBRIDGE_PDFTOTEXT": pdftotext}

        def run(binary, *command):
            raw = subprocess.check_output(
                [*LOCAL_ONLY, binary, "--json", *command], env=env, cwd=home
            )
            return json.loads(raw)

        corpus = ("paperseed", "corpus")
        (home / "item.json").write_text(json.dumps(INGEST))
        for name, body in (("old", "walrus"), ("new", "zebra"), ("last", "heron")):
            (home / f"{name}.txt").write_text(body)
        (home / "r.pdf").write_bytes(river_pdf())
        (home / "d.pdf").write_bytes(river_pdf() + b"\n")

        def reads(key):
            hit = ("papers", "open", "--hit-id", "paperseed:" + key)
            return [
                run(rust, *corpus, "show", key),
                run(rust, *hit),
                run(rust, *hit, "--want", "fulltext"),
            ]

        old = run(
            rust, *corpus, "ingest", "--metadata", "item.json", "--file", "old.txt"
        )
        old = old["metadata"]["id"]
        kept = reads(old)
        stored = {
            path: path.read_bytes()
            for path in (home / "corpus").rglob("*")
            if path.is_file() and path.name != "corpus.json"
        }
        new = run(other, *corpus, "import", "new.txt")["metadata"]["id"]
        pdf = run(other, *corpus, "import", "r.pdf")["metadata"]["id"]
        later = run(other, *corpus, "import", "d.pdf", "--no-fulltext")["metadata"][
            "id"
        ]
        run(other, *corpus, "import", "old.txt")

        def expect(condition, message):
            if not condition:
                raise SystemExit("Rust reader check failed: " + message)

        # Check before the reads: a deferred read makes Rust save again.
        # Import does not edit the Rust index, so Rust cannot find the text yet.
        before = run(rust, *corpus, "query", "-q", "zebra")
        expect(
            not run(rust, *corpus, "status")["index_in_sync"],
            "status must report the drift",
        )
        expect(
            all(p.read_bytes() == raw for p, raw in stored.items()),
            "a stored file changed",
        )
        expect(reads(old) == kept, "the original paper reads differently")
        expect(reads(new)[2]["fulltext"]["content"] == "zebra", "new text")
        expect("river ecology" in reads(pdf)[2]["fulltext"]["content"], "PDF text")
        expect(
            "river ecology" in reads(later)[2]["fulltext"]["content"],
            "deferred PDF text",
        )
        expect(len(run(rust, *corpus, "list")) == 4, "list")
        expect("zebra" not in json.dumps(run(rust, *corpus, "export")), "export")
        run(rust, *corpus, "reindex")
        after = run(rust, *corpus, "query", "-q", "zebra")
        expect([row["id"] for row in after] == [new], "query after reindex")
        last = run(rust, *corpus, "import", "last.txt")["metadata"]["id"]
        run(other, *corpus, "import", "new.txt", "--title", "Renamed")
        ids = [
            row["paper"]["metadata"]["id"]
            for row in json.loads((home / "corpus/corpus.json").read_text())["papers"]
        ]
        expect(ids == [old, new, pdf, later, last], "import order")
        expect(reads(old)[:1] == kept[:1], "metadata after a Rust import")
        # Replace the original paper with a newer file for its DOI, as fetch_paper does.
        (home / "copy.txt").write_text("osprey")
        command = [other.parent / "replace-paper", home / "corpus", "copy.txt"]
        reply = json.loads(
            subprocess.check_output(
                [*command, json.dumps({"doi": INGEST["doi"], "title": "Copy"})],
                env=env,
                cwd=home,
            )
        )
        expect(reply["replaced"] == [old], "replaced record")
        copy = reply["paper"]["metadata"]["id"]
        expect(not run(rust, *corpus, "status")["index_in_sync"], "drift after replace")
        expect(reads(copy)[2]["fulltext"]["content"] == "osprey", "replacement text")
        expect(len(run(rust, *corpus, "list")) == 5, "list after replace")
        stale = run(rust, *corpus, "query", "-q", "walrus")
        run(rust, *corpus, "reindex")
        expect(run(rust, *corpus, "query", "-q", "walrus") == [], "replaced text")
        found = run(rust, *corpus, "query", "-q", "osprey")
        expect([row["id"] for row in found] == [copy], "replacement in the index")
        print(f"Rust reads the replacement; old text before reindex: {len(stale)} hits")
        print(
            f"Rust reads the changed corpus; text query before reindex: {len(before)} hits, "
            f"after: {len(after)}"
        )


if __name__ == "__main__":
    main()
