"""Provision and check only the local Paperbridge Compose fixture."""

import argparse
import hashlib
import http.client
import io
import json
import os
import secrets
import subprocess
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
COMPOSE = ROOT / "scripts/dev/grimmory.sh"
STATE = (
    Path(os.getenv("XDG_STATE_HOME", Path.home() / ".local/state"))
    / "paperbridge/grimmory-test"
)
ACCOUNTS = STATE / "accounts.json"
TITLE = "River Ecology Field Notes"
USER = "fixtureopds"


def epub():
    buffer = io.BytesIO()
    with zipfile.ZipFile(buffer, "w") as book:
        book.writestr("mimetype", "application/epub+zip")
        book.writestr(
            "META-INF/container.xml",
            """<container version="1.0"
 xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles>
 <rootfile full-path="book.opf" media-type="application/oebps-package+xml"/>
 </rootfiles></container>""",
        )
        book.writestr(
            "book.opf",
            f"""<package xmlns="http://www.idpf.org/2007/opf"
 version="3.0" unique-identifier="uid"><metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
 <dc:identifier id="uid">urn:uuid:fd425ff3-3fd1-4fb1-95d7-a8f9ed7c9e98</dc:identifier>
 <dc:title>{TITLE}</dc:title><dc:creator>Fixture Author</dc:creator><dc:language>en</dc:language>
 <meta property="dcterms:modified">2026-01-01T00:00:00Z</meta></metadata>
 <manifest><item id="text" href="text.xhtml" media-type="application/xhtml+xml" properties="nav"/>
 </manifest><spine><itemref idref="text"/></spine></package>""",
        )
        book.writestr(
            "text.xhtml",
            f"""<html xmlns="http://www.w3.org/1999/xhtml"
 xmlns:epub="http://www.idpf.org/2007/ops"><head><title>{TITLE}</title></head>
 <body><nav epub:type="toc"><ol><li><a href="#notes">Observations</a></li></ol></nav>
 <h1 id="notes">{TITLE}</h1><p>A kingfisher crossed the river at dawn.</p></body></html>""",
        )
    return buffer.getvalue()


def accounts():
    try:
        return json.loads(ACCOUNTS.read_text())
    except (OSError, ValueError) as exc:
        raise SystemExit("Missing or invalid fixture accounts.json") from exc


def api(method, path, data=None, token=None):
    headers = {"Content-Type": "application/json"}
    if token:
        headers["Authorization"] = "Bearer " + token
    conn = http.client.HTTPConnection("127.0.0.1", 16060, timeout=30)
    try:
        conn.request(
            method,
            "/api/" + path,
            json.dumps(data) if data is not None else None,
            headers,
        )
        response = conn.getresponse()
        body = response.read()
        if not 200 <= response.status < 300:
            raise SystemExit(f"{method} {path}: HTTP {response.status}")
        if not body:
            return {}
        result = json.loads(body)
        return result.get("data", result) if isinstance(result, dict) else result
    finally:
        conn.close()


def initialize():
    pending = api("GET", "v1/setup/status") is False
    if not ACCOUNTS.exists():
        if not pending:
            raise SystemExit("Refusing an existing instance without fixture accounts")
        with ACCOUNTS.open("x") as f:
            json.dump(
                {k: secrets.token_urlsafe(24) + "!9Aa" for k in ["admin", "opds"]}, f
            )
    c = accounts()
    login = {"username": "fixtureadmin", "password": c["admin"]}
    if pending:
        api(
            "POST",
            "v1/setup",
            dict(login, name="Local Fixture", email="fixture@example.invalid"),
        )
    token = api("POST", "v1/auth/login", login)["accessToken"]
    libraries = api("GET", "v1/libraries", token=token)
    users = api("GET", "v2/opds-users", token=token)
    if libraries or users:
        raise SystemExit("Expected empty fixture. Use check for an initialized stack.")
    api("PUT", "v1/settings", [{"name": "OPDS_SERVER_ENABLED", "value": True}], token)
    if not api("GET", "v1/settings", token=token)["opdsServerEnabled"]:
        raise SystemExit("OPDS disabled")
    api(
        "POST",
        "v2/opds-users",
        {"username": USER, "password": c["opds"], "sortOrder": "RECENT"},
        token,
    )
    subprocess.run(
        [
            COMPOSE,
            "exec",
            "-T",
            "--user",
            "1000:1000",
            "app",
            "sh",
            "-c",
            "set -C; cat > /books/river.epub",
        ],
        input=epub(),
        check=True,
    )
    api(
        "POST",
        "v1/libraries",
        {
            "name": "Fixture",
            "paths": [{"path": "/books"}],
            "watch": False,
            "allowedFormats": ["EPUB"],
            "formatPriority": ["EPUB"],
            "metadataSource": "EMBEDDED",
            "organizationMode": "BOOK_PER_FILE",
        },
        token,
    )
    print("Library created. Run check after the scan finishes.")


def check(download=False):
    with tempfile.TemporaryDirectory() as home:
        config = Path(home) / "config.toml"
        config.write_text(
            'grimmory_opds_url = "http://127.0.0.1:16060/api/v1/opds"\n'
            f"grimmory_snapshot_dir = {json.dumps(str(Path(home) / 'snapshots'))}\n"
        )
        env = {
            "HOME": home,
            "PAPERBRIDGE_CONFIG": str(config),
            "PAPERBRIDGE_GRIMMORY_USERNAME": USER,
            "PAPERBRIDGE_GRIMMORY_PASSWORD": accounts()["opds"],
        }

        def papers(*args):
            res = subprocess.run(
                [
                    ROOT / "target/cpp-release/paperbridge-cpp",
                    "--json",
                    "papers",
                    *args,
                ],
                check=False,
                capture_output=True,
                env=env,
                timeout=35,
            )
            if res.returncode:
                raise SystemExit(f"Candidate {args[0]} failed ({res.returncode})")
            try:
                return json.loads(res.stdout)
            except ValueError as exc:
                raise SystemExit("Invalid candidate JSON") from exc

        page = papers(
            "search", "River Ecology", "--sources", "grimmory", "--limit", "5"
        )
        if len(page["hits"]) != 1 or page["has_more"]:
            raise SystemExit("Expected one result; check library scan status")
        hit = page["hits"][0]
        if hit["title"] != TITLE or hit["authors"] != ["Fixture Author"]:
            raise SystemExit("Unexpected embedded metadata")
        if papers("search", "AbsentFixtureWord", "--sources", "grimmory")["hits"]:
            raise SystemExit("Unexpected non-match")
        opened = papers("open", "--hit-id", hit["hit_id"], "--want", "metadata")
        if (
            opened["metadata"]["title"] != TITLE
            or opened["resolved"]["hit_id"] != hit["hit_id"]
        ):
            raise SystemExit("Snapshot mismatch")
        print("PASS: live search, author, negative query, metadata reopen")
        if download:
            dest = Path(home) / "river.epub"
            receipt = papers(
                "download",
                "--grimmory-book-id",
                hit["grimmory_book_id"],
                "--output",
                str(dest),
            )
            expected = subprocess.check_output(
                [COMPOSE, "exec", "-T", "app", "sha256sum", "/books/river.epub"],
                text=True,
                timeout=10,
            ).split()[0]
            actual = dest.read_bytes()
            if (
                receipt["bytes"] != len(actual)
                or hashlib.sha256(actual).hexdigest() != expected
            ):
                raise SystemExit("Downloaded file differs from the fixture")
            print(f"PASS: {len(actual)} bytes, SHA-256 matches fixture")


if __name__ == "__main__":
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["init", "check", "check-download"])
    args = parser.parse_args()
    if (
        subprocess.check_output([COMPOSE, "port", "app", "6060"], text=True).strip()
        != "127.0.0.1:16060"
    ):
        raise SystemExit("Wrong fixture port")
    if args.action == "init":
        initialize()
    else:
        check(download=args.action == "check-download")
