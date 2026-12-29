"""Export scoped YAMS search JSON on stdin to a private offline research snapshot."""

import argparse
import json
import os
import re
import selectors
import subprocess
import sys
import time
from pathlib import Path

CAP = 4 << 20


def blob(binary, digest, deadline):
    with (
        subprocess.Popen(
            [binary, "cat", "--hash", digest],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
        ) as proc,
        selectors.DefaultSelector() as poll,
    ):
        try:
            if proc.stdout is None:
                raise RuntimeError("YAMS stdout unavailable")
            poll.register(proc.stdout, selectors.EVENT_READ)
            buf = bytearray()
            while len(buf) <= CAP:
                left = deadline - time.monotonic()
                if left <= 0 or not poll.select(left):
                    raise TimeoutError("YAMS export timed out")
                chunk = os.read(proc.stdout.fileno(), 65536)
                if not chunk:
                    if proc.wait(timeout=deadline - time.monotonic()) or b"\0" in buf:
                        return ""
                    if buf.startswith(b"%PDF-"):
                        return ""
                    try:
                        return buf.decode().strip()
                    except UnicodeDecodeError:
                        return ""
                buf.extend(chunk)
            raise ValueError("oversized YAMS blob")
        finally:
            if proc.poll() is None:
                proc.kill()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--yams", default="yams")
    args = parser.parse_args()
    data = sys.stdin.buffer.read(CAP + 1)
    if len(data) > CAP or not args.root.is_absolute() or args.root.parent == args.root:
        parser.error("use an absolute research directory and at most 4 MiB of JSON")
    try:
        rows = json.loads(data)
    except ValueError:
        parser.error("invalid search JSON")
    if not isinstance(rows, list) or len(rows) > 200:
        parser.error("expected at most 200 YAMS search rows")
    groups = {}
    order = [
        "main",
        "abstract",
        "introduction",
        "design",
        "evaluation",
        "results",
        "related-work",
        "conclusion",
        "appendix",
    ]
    for row in rows:
        if (
            not isinstance(row, dict)
            or not isinstance(row.get("path"), str)
            or not isinstance(row.get("hash"), str)
        ):
            parser.error("expected search rows with path and hash")
        path = Path(row["path"])
        if (
            ".." in path.parts
            or not path.is_relative_to(args.root)
            or path.suffix.lower() not in (".tex", ".txt", ".md", ".pdf")
        ):
            continue
        relative = path.relative_to(args.root)
        if len(relative.parts) < 2 or not re.fullmatch("[0-9a-f]{64}", row["hash"]):
            continue
        priority = (
            order.index(path.stem.lower()) if path.stem.lower() in order else len(order)
        )
        groups.setdefault(relative.parts[0], []).append(
            (
                priority,
                str(relative),
                row["hash"],
                row.get("title") or relative.parts[0],
            )
        )
    deadline = time.monotonic() + 30
    papers = []
    size = 0
    for fragments in groups.values():
        fragments.sort()
        parts = {}
        for _, _, digest, _ in fragments:
            if digest not in parts:
                parts[digest] = blob(args.yams, digest, deadline)
                size += len(parts[digest].encode())
                if size > CAP:
                    parser.error("reduce the search window")
        _, _, anchor, title = fragments[0]
        if not isinstance(title, str) or len(title.encode()) > 2048:
            parser.error("expected a project title of at most 2048 bytes")
        papers.append(
            {
                "hash": anchor,
                "title": title,
                "text": "\n\n".join(filter(None, parts.values())),
            }
        )
    payload = json.dumps({"version": 1, "papers": papers}, ensure_ascii=False).encode()
    if len(payload) > CAP:
        parser.error("snapshot exceeds 4 MiB")
    with os.fdopen(
        os.open(args.output, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "wb"
    ) as out:
        out.write(payload)


if __name__ == "__main__":
    main()
