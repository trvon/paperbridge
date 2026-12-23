"""Run whole jobs through the CLI and print each step. Same limits as cli_audit.py."""

import argparse
import json
import re
import shutil
from pathlib import Path
from tempfile import TemporaryDirectory

from cli_audit import DOI, Runner, seeded
from library_fixture import library
from write_fixture import writable_library


class Job:
    def __init__(self, runner, title, home):
        self.runner, self.home = runner, home
        print(f"\n## {title}")

    def step(self, args, stdin="", width=230, human=False, **env):
        words = args if isinstance(args, list) else args.split()
        head = [] if human else ["--json"]
        result = self.runner.run(self.home, [*head, *words], stdin, **env)
        text = (result["out"] + result["err"]).replace(str(self.runner.root), "$ROOT")
        text = re.sub(r"\s+", " ", text).strip()
        print(f"[{result['code']}] {' '.join(words)[:150]}\n      {text[:width]}")
        try:
            return json.loads(result["out"])
        except json.JSONDecodeError:
            return {}


def first(page, key):
    hits = page.get("hits") if isinstance(page, dict) else page
    return hits[0].get(key, "") if hits else ""


def journeys(runner, rust):
    nowhere = "http://127.0.0.1:1"
    job = Job(runner, "File to text, empty home", runner.home("file"))
    job.step("paperseed corpus import new.txt")
    if rust:
        job.step("config set user_id 1")
        job.step("paperseed corpus import new.txt")
    page = job.step("papers search lakes --cache only")
    if not first(page, "hit_id"):
        job.step("paperseed corpus reindex")
        page = job.step("papers search lakes --cache only")
    job.step(f"papers open --hit-id {first(page, 'hit_id')} --want fulltext")

    home, paper = seeded(runner, "topic", nowhere)
    job = Job(runner, "Topic to text to evidence, stored paper", home)
    hit = first(job.step("papers search river --cache only", width=600), "hit_id")
    job.step(f"papers open --hit-id {hit} --want fulltext")
    job.step(f"papers open --hit-id paperseed:{paper} --want fulltext")
    for key in (hit, DOI, f"paperseed:{paper}", paper):
        job.step(f"papers query --key {key} --snippet river", width=130)
    for key in (hit, paper):
        job.step(f"papers structure --key {key}", width=130)
        job.step(f"paperseed corpus show {key}", width=130)
        job.step(f"paperseed seed check --paper-id {key}", width=130)
    job.step("papers search river --cache only", human=True, width=700)
    if not rust:
        cleaned(runner, home, paper)
        return

    with library() as api:
        home, _ = seeded(runner, "library", api.base)
        job = Job(runner, "Library item to text", home)
        key = first(job.step("library query --query river"), "key")
        job.step(f"library read --item-key {key}", width=130)
        job.step(f"papers open --item-key {key} --want fulltext", width=130)
        job.step(f"papers open --hit-id {key} --want fulltext", width=130)
        job.step(f"papers open --hit-id zotero:{key} --want metadata", width=130)
        job = Job(runner, "Where does an edit get the item version?", home)
        for args in ("library query --query river", f"library read --item-key {key}"):
            print("      version of the item shown:", "version" in str(job.step(args)))
        shown = job.step(f"papers open --item-key {key} --want metadata", width=900)
        print("      version of the item shown:", "version" in json.dumps(shown))
        (home / "seen.json").write_text(json.dumps(shown.get("metadata", {})))
        job.step("item validate --file seen.json")
        job.step(f"papers structure --key {key}", width=130)
    with writable_library() as api:
        home, _ = seeded(runner, "write", api.base)
        job = Job(runner, "Rename an item, then look at what the library kept", home)
        before = dict(api.store["items/ABCD2345"])
        job.step("item update --file edit.json")
        after = api.store["items/ABCD2345"]
        print("      lost fields:", sorted(before.keys() - after.keys()))
        print(
            "      emptied:",
            sorted(k for k in before if before[k] and k in after and not after[k]),
        )
        job.step("item create --file item.json")
        job.step("item create --file item.json")
        print("      items now stored:", len(api.store) - 1)

    job = Job(runner, "Setup prompts", runner.home("setup"))
    job.step("config init --interactive", width=1500, human=True)
    job.step(
        "config init --interactive --force", stdin="\n" * 60, width=2500, human=True
    )
    job.step("config doctor --setup", width=900, human=True)
    job.step("config doctor --setup", stdin="\n" * 60, width=1500, human=True)
    job.step("status", PAPERBRIDGE_USER_ID="1")

    home, paper = seeded(runner, "moved", nowhere)
    job = Job(runner, "Remove from a copied corpus", home)
    copy = runner.home("copy")
    shutil.copytree(home / "corpus", copy / "corpus")
    text = (home / "config.toml").read_text().replace(str(home), str(copy))
    (copy / "config.toml").write_text(text)
    Job(runner, "(in the copy)", copy).step(f"paperseed corpus remove {paper}")
    print("      original file still there:", any((home / "corpus/files").glob("*/*")))
    print("      copied file still there:", any((copy / "corpus/files").glob("*/*")))

    home, paper = seeded(runner, "disabled", nowhere)
    text = (home / "config.toml").read_text()
    (home / "config.toml").write_text(
        text.replace("paperseed_enabled = true", "paperseed_enabled = false")
    )
    job = Job(
        runner, "Stored paper while paperseed_enabled is false (the default)", home
    )
    job.step("papers search river --cache only", width=500)
    job.step(f"papers open --paper-id {paper} --want fulltext", width=130)
    job.step("paperseed corpus query --q river", width=130)


def cleaned(runner, home, paper):
    """The same jobs with the fewest commands of the C++ CLI."""
    start = Job(runner, "Now: file to text, empty home", runner.home("now"))
    added = start.step("papers add new.txt")["metadata"]["id"]
    start.step(f"papers open {added} --want fulltext")
    job = Job(runner, "Now: topic to text, topic to quote", home)
    hit = first(job.step("papers search river --cache only"), "hit_id")
    job.step(f"papers open {hit} --want fulltext")
    job.step(f"papers quote {hit} river")
    allow = {"PAPERBRIDGE_ALLOW_ZOTERO": "1", "PAPERBRIDGE_ALLOW_WRITES": "1"}
    allow["PAPERBRIDGE_LOOPBACK_FIXTURE_KEY"] = "fixture"
    allow["PAPERBRIDGE_USER_ID"] = "123"
    with library() as api:
        job = Job(runner, "Now: library item to Vox chunks", home)
        env = allow | {"PAPERBRIDGE_CLOUD_API_BASE": api.base}
        key = first(job.step("library search river", **env), "key")
        job.step(f"library read {key}", **env)
    with writable_library() as api:
        job = Job(runner, "Now: rename a library item", home)
        env = allow | {"PAPERBRIDGE_CLOUD_API_BASE": api.base}
        before = dict(api.store["items/ABCD2345"])
        job.step(["item", "update", "ABCD2345", "--title", "New title"], **env)
        after = api.store["items/ABCD2345"]
        print("      lost fields:", sorted(before.keys() - after.keys()))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--seeder", type=Path, help="Rust binary that stores the paper")
    args = parser.parse_args()
    seeder = (args.seeder or args.binary).resolve()
    with TemporaryDirectory() as tmp:
        runner = Runner(args.binary.resolve(), seeder, Path(tmp).resolve())
        journeys(runner, args.seeder is None)


if __name__ == "__main__":
    main()
