"""Run every CLI command from an empty and a configured home. Local fixtures only.

Prints one JSON object per run. No network, browser, npm or real home access.
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from tempfile import TemporaryDirectory

from browser_fixture import Web, fake_chrome
from library_fixture import library
from pdf_fixture import river_pdf
from write_fixture import writable_library

DOI = "10.1234/river"
ITEM = {"key": "ABCD2345", "version": 7}
GROUP = {"key": "SUBC2345", "version": 7}
FILES = {
    "item.json": {"item_type": "journalArticle", "title": "T"},
    "faulty.json": {"item_type": "", "title": " "},
    "edit.json": {**ITEM, "title": "New"},
    "stale.json": {"key": "ABCD2345", "version": 3},
    "gone.json": {**ITEM},
    "group.json": {**GROUP, "name": "N"},
    "nogroup.json": {**GROUP},
    "stalegroup.json": {**GROUP, "version": 3},
    "meta.json": {"title": "Lakes", "doi": "10.1234/lakes", "license": "cc-by"},
}
RULES = """(version 1)(allow default)
(deny network-outbound)(allow network-outbound (remote ip "localhost:*"))
(deny file-write* (subpath "{home}"))
(deny process-exec (literal "/usr/bin/open") (literal "/usr/bin/osascript")
  (subpath "/Applications") (subpath "/opt/homebrew") (subpath "/usr/local"))"""

# name: (arguments, arguments with a likely mistake). {x} is filled per run.
CASES = {
    "completions": ("zsh", "tcsh"),
    "status": ("", None),
    "skill": ("", None),
    "update": ("", None),
    "config path": ("", None),
    "config init": ("", None),
    "config validate": ("", None),
    "config doctor": ("", None),
    "config get": ("log_level", "loglevel"),
    "config set": ("log_level debug", "loglevel debug"),
    "config resolve-user-id": ("--login 123", "--login nobody"),
    "config snippet": ("--target claude", "--target cursor"),
    "library query": ("--query river", "river"),
    "library collections": ("", None),
    "library read": ("--item-key ABCD2345", "--item-key ZZZZ9999"),
    "library read-search": ("--q river", "river"),
    "item validate": ("--file item.json", "--file faulty.json"),
    "item create": ("--file item.json", "--file faulty.json"),
    "item update": ("--file edit.json", "--file stale.json"),
    "item delete": ("--file gone.json", "--file stale.json"),
    "collection create": ("--name N", "N"),
    "collection update": ("--file group.json", "--file nogroup.json"),
    "collection delete": ("--file nogroup.json", "--file stalegroup.json"),
    "browser start": ("--cdp-url {free} --profile prof --chrome {bin}/chrome", None),
    "browser stop": ("--cdp-url {chrome} --profile prof --dry-run", None),
    "browser status": ("--cdp-url {free} --profile prof", None),
    "papers search": ("river --cache only", "--cache only"),
    "papers open": ("--paper-id {paper} --want fulltext", "{paper}"),
    "papers refs": ("doi:" + DOI, "paperseed:{paper}"),
    "papers cited-by": ("doi:" + DOI, "paperseed:{paper}"),
    "papers related": ("doi:" + DOI, "paperseed:{paper}"),
    "papers resolve-doi": ("--doi " + DOI, DOI),
    "papers access": ("--url https://example.org/a --browser {bin}/browser", ""),
    "papers fetch": (
        "--doi " + DOI + " --cdp-url {chrome}",
        "--doi bad --cdp-url {chrome}",
    ),
    "papers structure": ("--key {paper}", "--key paperseed:{paper}"),
    "papers query": (
        "--key {paper} --snippet river",
        "--key paperseed:{paper} --snippet river",
    ),
    "papers skill": ("--key {paper}", "--key paperseed:{paper}"),
    "paperseed corpus status": ("", None),
    "paperseed corpus list": ("", None),
    "paperseed corpus show": ("{paper}", "000000000000"),
    "paperseed corpus remove": ("{paper}", "000000000000"),
    "paperseed corpus import": ("new.txt", "missing.txt"),
    "paperseed corpus ingest": (
        "--metadata meta.json --file new.txt",
        "--file new.txt",
    ),
    "paperseed corpus query": ("--q river", "river"),
    "paperseed corpus export": ("", "--format json"),
    "paperseed corpus reindex": ("", None),
    "paperseed seed check": ("--paper-id {paper}", "{paper}"),
    "paperseed seed create": ("--paper-id {paper}", "--paper-id 000000000000"),
}
WRITES = ("item ", "collection ")


def config(home, base):
    return f"""backend_mode = "cloud"
cloud_api_base = "{base}"
user_id = 123
api_key = "fixture"
update_check_enabled = false
paperseed_enabled = true
paperseed_auto_download = false
paperseed_yams_enabled = false
paperseed_corpus_root = "{home / "corpus"}"
"""


class Runner:
    def __init__(self, binary, seeder, root):
        self.binary, self.seeder, self.root = binary, seeder, root
        self.rules = root / "rules.sb"
        self.rules.write_text(RULES.format(home=Path.home()))
        self.bin = root / "bin"
        self.bin.mkdir()
        # Stubs record their arguments in the working directory and do nothing.
        for name in ("npm", "chrome", "browser", "open", "xdg-open"):
            stub = self.bin / name
            stub.write_text(f'#!/bin/sh\necho "{name} $@" >> "$HOME/stub.log"\n')
            stub.chmod(0o755)

    def home(self, name):
        home = self.root / name
        home.mkdir()
        for file, value in FILES.items():
            (home / file).write_text(json.dumps(value))
        (home / "new.txt").write_text("New text about lakes.")
        (home / "river.pdf").write_bytes(river_pdf())
        return home

    def run(self, home, args, stdin="", timeout=30, binary=None, **extra):
        env = {
            "HOME": str(home),
            "PATH": f"{self.bin}:{os.defpath}",
            "XDG_CONFIG_HOME": str(home / "conf"),
            "XDG_DATA_HOME": str(home / "data"),
            **extra,
        }
        if (home / "config.toml").exists():
            env["PAPERBRIDGE_CONFIG"] = str(home / "config.toml")
        started = time.monotonic()
        try:
            done = subprocess.run(
                [
                    "/usr/bin/sandbox-exec",
                    "-f",
                    self.rules,
                    binary or self.binary,
                    *args,
                ],
                cwd=home,
                env=env,
                input=stdin,
                capture_output=True,
                text=True,
                timeout=timeout,
                check=False,
            )
            code, out, err = done.returncode, done.stdout, done.stderr
        except subprocess.TimeoutExpired as late:
            code, out, err = "timeout", str(late.stdout or ""), str(late.stderr or "")
        log = home / "stub.log"
        if "--browser" in args:
            time.sleep(0.5)  # The browser is started in the background.
        return {
            "code": code,
            "out": out,
            "err": err,
            "ms": round(1000 * (time.monotonic() - started)),
            "stubs": log.read_text().splitlines() if log.exists() else [],
        }


def seeded(runner, name, base):
    """A configured home with one stored paper. Records hold absolute paths, so never copy one."""
    home = runner.home(name)
    (home / "config.toml").write_text(config(home, base))
    meta = {"title": "River ecology", "doi": DOI, "license": "cc-by", "year": 2020}
    (home / "seed.json").write_text(json.dumps(meta))
    (home / "seed.txt").write_text("River plants grow. The river is cold.")
    args = "--json paperseed corpus ingest --metadata seed.json --file seed.txt"
    stored = runner.run(home, args.split(), binary=runner.seeder)
    if stored["code"]:
        raise RuntimeError(stored["err"])
    return home, next((home / "corpus/files").glob("*/*")).stem[:12]


def audit(binary, seeder, root, chrome):
    # Rust stores the paper, so both binaries read the same corpus.
    runner = Runner(binary, seeder, root)
    values = {"bin": runner.bin, "chrome": chrome, "free": "http://127.0.0.1:1"}

    def one(job):
        number, (name, state, args) = job
        write = name.startswith(WRITES)
        with writable_library() if write else library() as api:
            home, paper = runner.home(f"r{number}"), "000000000000"
            if state != "cold":
                shutil.rmtree(home)
                home, paper = seeded(runner, f"r{number}", api.base)
            words = args.format(paper=paper, **values).split()
            head = ["--json"] if state != "human" else []
            result = runner.run(home, [*head, *name.split(), *words])
            result["writes"] = [w[0] for w in getattr(api, "writes", [])]
            result["reads"] = len(getattr(api, "calls", []))
        shutil.rmtree(home, ignore_errors=True)
        text = json.dumps({"name": name, "state": state, "args": args, **result})
        return text.replace(str(runner.root), "$ROOT")

    jobs = []
    for name, (good, bad) in CASES.items():
        jobs += [(name, "cold", good), (name, "ready", good), (name, "human", good)]
        if bad is not None:
            jobs.append((name, "mistake", bad))
    with ThreadPoolExecutor(4) as pool:
        yield from pool.map(one, enumerate(jobs))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--seeder", type=Path, help="Rust binary that stores the paper")
    args = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("needs sandbox-exec")
    binary = args.binary.resolve()
    seeder = (args.seeder or args.binary).resolve()
    with TemporaryDirectory() as tmp, fake_chrome(Web()) as chrome:
        for line in audit(binary, seeder, Path(tmp).resolve(), chrome.url):
            print(line, flush=True)


if __name__ == "__main__":
    main()
