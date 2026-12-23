"""Disposable Zotero Web API v3 fixture. No forwarding or live library access."""

import json
import threading
from contextlib import contextmanager, suppress
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

from pdf_fixture import river_pdf

ITEM = {
    "key": "ABCD2345",
    "version": 7,
    "data": {
        "key": "ABCD2345",
        "version": 7,
        "itemType": "journalArticle",
        "title": "River ecology",
        "date": "2020-01",
        "creators": [
            {"creatorType": "author", "firstName": "Fixture", "lastName": "Author"}
        ],
        "DOI": "10.1234/example",
        "url": "https://example.org",
        "tags": [{"tag": "river"}],
        "abstractNote": "A study.",
    },
}


class LibraryServer(ThreadingHTTPServer):
    responses: list[tuple[int, dict[str, str]]]
    identity_data: dict | None = None
    changed: bool = False
    leading_notes: int = 0
    no_index: bool = False
    stall_file: bool = False
    file_mime: str = "application/pdf"
    file_body: bytes = river_pdf()
    file_started: threading.Event
    calls: list
    started: threading.Event
    release: threading.Event
    status: int
    base: str


@contextmanager
def library():
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, format, *args):
            pass

        def do_GET(self):
            url = urlsplit(self.path)
            params = parse_qs(url.query)
            api.calls.append((url.path, params, self.headers))
            api.started.set()
            file_request = url.path.endswith("/items/FILE2345/file")
            if file_request:
                api.file_started.set()
                if api.stall_file:
                    api.release.wait(3)
            if params.get("q") == ["slow"]:
                api.release.wait(3)
            start = int(params.get("start", ["0"])[0])
            rows = [
                ITEM,
                {
                    **ITEM,
                    "key": "TEST2345",
                    "data": {
                        **ITEM["data"],
                        "key": "TEST2345",
                        "title": "River plants",
                    },
                },
            ]
            if api.identity_data is not None:
                rows = [{**ITEM, "data": {**ITEM["data"], **api.identity_data}}]
            status = api.status
            if url.path.endswith(("/collections", "/collections/top")):
                rows = [
                    {
                        "key": "COLL2345",
                        "version": 7,
                        "data": {"name": "River", "parentCollection": False},
                    },
                    {
                        "key": "SUBC2345",
                        "version": 7,
                        "data": {"name": "Plants", "parentCollection": "COLL2345"},
                    },
                ]
                if url.path.endswith("/top"):
                    rows = rows[:1]
            elif url.path.endswith("/children"):
                rows = [
                    {
                        "key": "FILE2345",
                        "version": 7,
                        "data": {
                            "parentItem": "ABCD2345",
                            "itemType": "attachment",
                            "contentType": "application/pdf",
                            "title": "River PDF",
                            "filename": "doc.pdf",
                            "linkMode": "imported_file",
                        },
                    },
                    {
                        "key": "NOTE2345",
                        "version": 7,
                        "data": {"itemType": "note", "note": "A note."},
                    },
                ]
                rows = [rows[1]] * api.leading_notes + rows
            payload = rows[start : start + int(params.get("limit", ["10"])[0])]
            if url.path.endswith("/items/ABCD2345"):
                payload = ITEM if api.changed else rows[0]
            elif url.path.endswith("/items/FILE2345"):
                payload = {
                    "key": "FILE2345",
                    "version": 7,
                    "data": {
                        "key": "FILE2345",
                        "version": 7,
                        "title": "River PDF",
                        "parentItem": "ABCD2345",
                        "itemType": "attachment",
                        "contentType": "application/pdf",
                        "linkMode": "imported_file",
                        "filename": "doc.pdf",
                    },
                }
            elif url.path.endswith("/items/FILE2345/fulltext"):
                if api.no_index:
                    status = 404
                payload = {
                    "content": "Café ecology 🐟",
                    "indexedPages": 1,
                    "totalPages": 2,
                }
            elif url.path.endswith("/items/TEST2345"):
                payload = rows[-1]
            elif not file_request and not url.path.endswith(
                (
                    *("/items", "/collections", "/collections/top"),
                    "/items/ABCD2345/children",
                )
            ):
                # Unknown objects are missing, and other items have no children.
                payload = []
                status = 200 if url.path.endswith("/TEST2345/children") else 404
            status, headers = (
                api.responses.pop(0)
                if api.responses
                else (status, {"Last-Modified-Version": "7"})
            )
            body = b"" if status == 304 else json.dumps(payload).encode()
            if file_request and status == 200:
                body = api.file_body
            self.send_response(status)
            self.send_header("Total-Results", "2")
            for name, value in headers.items():
                self.send_header(name, value)
            self.send_header(
                "Content-Type", api.file_mime if file_request else "application/json"
            )
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            with suppress(ConnectionError):
                self.wfile.write(body)

    with LibraryServer(("127.0.0.1", 0), Handler) as api:
        api.calls = []
        api.responses = []
        api.started = threading.Event()
        api.file_started = threading.Event()
        api.release = threading.Event()
        api.status = 200
        api.base = f"http://127.0.0.1:{api.server_port}"
        worker = threading.Thread(target=api.serve_forever, args=(0.02,))
        worker.start()
        try:
            yield api
        finally:
            api.release.set()
            api.shutdown()
            worker.join()
