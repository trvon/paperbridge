"""Time the same offline work in several Paperbridge binaries, alternating arms.

Each arm is NAME=PATH; the first is the baseline and supplies the expected output.
A workload whose output differs between arms is reported and not timed as equal.
Run inside a loopback-only sandbox: the reference may contact Crossref for a DOI.
"""

import argparse
import json
import os
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from reference_contract import decode, sandbox, server, tool_result

WORDS = ["river", "ecology", "carbon", "sediment", "nitrogen", "forest", "climate", "model",
         "survey", "basin"]


def corpus(home, binary, env, count, large):
    """Fill one corpus with the reference importer; both programs read this format."""
    for n in range(count):
        words = [WORDS[(n * k + k) % len(WORDS)] for k in range(1, 400)]
        (home / "doc.txt").write_text(f"Paper {n}. " + " ".join(words) + "\n")
        title = f"Study {n} of {WORDS[n % 10]} and {WORDS[(n // 10) % 10]}"
        subprocess.run([binary, "--json", "paperseed", "corpus", "import", "doc.txt", "--title",
                        title], cwd=home, env=env, check=True, capture_output=True, timeout=30)
    line = "Café ecology research covers rivers, basins and sediment. "
    (home / "doc.txt").write_text(line * (large // len(line.encode())), encoding="utf-8")
    done = subprocess.run([binary, "--json", "paperseed", "corpus", "import", "doc.txt", "--title",
                           "Large report"], cwd=home, env=env, check=True, capture_output=True,
                          timeout=30)
    return decode(done.stdout)


def spawn(args, env, cwd):
    """Return output, wall ms, CPU ms and peak MiB for one process."""
    with tempfile.TemporaryFile() as out:
        start = time.perf_counter_ns()
        process = subprocess.Popen(args, env=env, cwd=cwd, stdout=out, stderr=subprocess.DEVNULL)
        _, status, usage = os.wait4(process.pid, 0)
        wall = (time.perf_counter_ns() - start) / 1e6
        process.returncode = os.waitstatus_to_exitcode(status)
        out.seek(0)
        text = out.read()
    if process.returncode:
        raise ValueError(f"exit {process.returncode}: {args}")
    peak = usage.ru_maxrss / (1 << 20 if sys.platform == "darwin" else 1 << 10)
    return text, wall, (usage.ru_utime + usage.ru_stime) * 1e3, peak


def ids(page):
    return sorted(hit["hit_id"] for hit in page["hits"])


def report(name, samples, base):
    for arm, rows in samples.items():
        walls = [row[0] for row in rows]
        mid = statistics.median(walls)
        ratio = statistics.median(r[0] for r in samples[base]) / mid
        cells = [f"{statistics.median(col):8.2f}" for col in zip(*rows)]
        print(f"{name:26} {arm:10} n={len(rows):<4} median {cells[0]} ms  range "
              f"{min(walls):7.2f}-{max(walls):7.2f}  "
              + (f"cpu {cells[1]} ms  peak {cells[2]} MiB  " if len(cells) > 1 else "")
              + f"{ratio:5.2f}x", flush=True)


def processes(arms, name, args, oracle, runs, env, cwd):
    samples = {arm: [] for arm in arms}
    base, expected = next(iter(arms)), None
    for turn in range(runs + 1):
        order = list(arms) if turn % 2 else list(reversed(arms))
        seen = {}
        for arm in order:
            text, *row = spawn([arms[arm], *args], env, cwd)
            seen[arm] = oracle(text)
            if turn:
                samples[arm].append(row)
        expected = expected or seen[base]
        bad = [arm for arm in arms if seen[arm] != expected]
        if bad:
            print(f"{name:26} NOT COMPARABLE: {bad} returned different output\n"
                  f"    expected {str(expected)[:300]}\n    actual   {str(seen[bad[0]])[:300]}")
            return
    report(name, samples, base)


def sessions(arms, runs, calls, env, home, probes):
    startup = {arm: [] for arm in arms}
    timed = {name: {arm: [] for arm in arms} for name in probes}
    wrong = set()
    for turn in range(runs):
        seen = {}
        for arm in list(arms) if turn % 2 else list(reversed(arms)):
            start = time.perf_counter_ns()
            with server(arms[arm], "core", home, env) as rpc:
                rpc("initialize", protocolVersion="2025-06-18", capabilities={},
                    clientInfo={"name": "profile", "version": "1"})
                startup[arm].append([(time.perf_counter_ns() - start) / 1e6])
                rpc("notifications/initialized")
                for name, (tool, args, oracle) in probes.items():
                    for call in range(calls + 1):
                        start = time.perf_counter_ns()
                        result = tool_result(rpc, tool, **args)
                        if call:
                            timed[name][arm].append([(time.perf_counter_ns() - start) / 1e6])
                    seen[name, arm] = oracle(result)
        base = next(iter(arms))
        wrong |= {name for name, arm in seen if seen[name, arm] != seen[name, base]}
    report("mcp start to initialize", startup, next(iter(arms)))
    for name in probes:
        if name in wrong:
            print(f"{name:26} NOT COMPARABLE: arms returned different output")
        else:
            report(name, timed[name], next(iter(arms)))


def imports(arms, runs, env, home):
    """Add new papers to a private copy of the corpus for each arm."""
    samples, roots = {arm: [] for arm in arms}, {}
    for arm in arms:
        roots[arm] = home / f"corpus-{arm}"
        shutil.copytree(home / "corpus", roots[arm])
    for turn in range(runs):
        (home / "new.txt").write_text(f"New finding {turn}. " + " ".join(WORDS * 400) + "\n")
        seen = {}
        for arm in list(arms) if turn % 2 else list(reversed(arms)):
            own = {**env, "PAPERBRIDGE_PAPERSEED_CORPUS_ROOT": str(roots[arm])}
            _, *row = spawn([arms[arm], "--json", "paperseed", "corpus", "import", "new.txt",
                             "--title", f"New {turn}"], own, home)
            seen[arm] = decode((roots[arm] / "corpus.json").read_bytes())["papers"][-1]["paper"][
                "metadata"]
            samples[arm].append(row)
        if any(value != seen[next(iter(arms))] for value in seen.values()):
            print("import                     NOT COMPARABLE: stored metadata differs")
            return
    report("import", samples, next(iter(arms)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arms", nargs="+", metavar="NAME=PATH")
    parser.add_argument("--papers", type=int, default=300)
    parser.add_argument("--large", type=int, default=4_000_000, help="bytes in the large paper")
    parser.add_argument("--runs", type=int, default=15)
    parser.add_argument("--reference", type=Path, required=True, help="binary that fills the corpus")
    args = parser.parse_args()
    arms = {n: str(Path(p).resolve()) for n, p in (arm.split("=", 1) for arm in args.arms)}
    with tempfile.TemporaryDirectory() as tmp:
        home = Path(tmp)
        env = sandbox(home)
        env["PAPERBRIDGE_PAPERSEED_CORPUS_ROOT"] = str(home / "corpus")
        big = corpus(home, str(args.reference.resolve()), env, args.papers, args.large)
        key = big["metadata"]["id"]

        for binary in arms.values():
            subprocess.run([binary, "--json", "paperseed", "corpus", "reindex"], cwd=home,
                           env=env, check=True, capture_output=True, timeout=120)

        def cli(name, words, oracle, runs=args.runs):
            processes(arms, name, ["--json", *words], oracle, runs, env, home)

        def page(text):
            return decode(text)["fulltext"]

        processes(arms, "version", ["--version"], lambda _: True, args.runs, env, home)
        read = ["papers", "open", "--hit-id", f"paperseed:{key}", "--want", "fulltext"]
        cli("open large, first page", [*read, "--max-chars", "4000"], page)
        cli("open large, last page", [*read, "--offset", str(args.large - 200_000),
                                      "--max-chars", "4000"], page)
        cli("title search", ["papers", "search", "large report", "--cache", "only", "--limit", "20"],
            lambda text: ids(decode(text)))
        probes = {
            "mcp open large": ("open_paper", {"hit_id": f"paperseed:{key}", "want": ["fulltext"],
                                              "max_chars": 4000}, lambda r: r["fulltext"]),
            "mcp title search": ("search_papers", {"query": "large report", "cache": "only",
                                                   "limit": 20}, ids),
        }
        imports(arms, args.runs, env, home)
        sessions(arms, 6, 40, env, home, probes)
        shutil.rmtree(home / "corpus")


if __name__ == "__main__":
    print(json.dumps({"load": os.getloadavg(), "cpus": os.cpu_count()}))
    main()
