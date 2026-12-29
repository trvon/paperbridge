"""Disposable writable Zotero Web API v3 library. No forwarding or live access.

Reply shapes follow the documented API: a create returns both `successful`
objects and `success` keys, and single-object writes return 204 without a body.
"""

import json
import threading
from contextlib import contextmanager, suppress
from copy import deepcopy
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit

ITEM = {
    "key": "ABCD2345",
    "version": 7,
    "itemType": "journalArticle",
    "title": "River ecology",
    "DOI": "10.1234/example",
    "creators": [{"creatorType": "author", "firstName": "A", "lastName": "B"}],
    "tags": [{"tag": "river"}],
    "collections": ["COLL2345"],
    "extra": "keep",
}
COLLECTION = {
    "key": "SUBC2345",
    "version": 7,
    "name": "Plants",
    "parentCollection": "COLL2345",
    "relations": {"fixture": "keep"},
}


class WriteServer(ThreadingHTTPServer):
    store: dict
    version: int
    writes: list
    calls: list  # Method, path and whether a key was sent.
    # Replies used instead of the store: (status, body, headers, save first).
    replies: list
    stall: bool
    # Answer reads after a write with 500.
    unreadable: bool
    started: threading.Event
    release: threading.Event
    base: str


@contextmanager
def writable_library():
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, format, *args):
            pass

        def send(self, status, body=None, headers=None):
            api.calls.append(
                (self.command, self.path, "Zotero-API-Key" in self.headers)
            )
            data = b"" if body is None else json.dumps(body).encode()
            self.send_response(status)
            for name, value in (headers or {}).items():
                self.send_header(name, value)
            self.send_header("Last-Modified-Version", str(api.version))
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            with suppress(ConnectionError):
                self.wfile.write(data)

        def path_key(self):
            # /users/<id>/items/<key>
            path = urlsplit(self.path).path.removeprefix("/api")
            return "/".join(path.split("/")[3:])

        def do_GET(self):
            key = self.path_key()
            if api.unreadable and api.writes:
                return self.send(500, {"private": "upstream detail"})
            if key.endswith("/children"):
                return self.send(200, [])
            if key not in api.store:
                return self.send(404)
            data = api.store[key]
            return self.send(
                200, {"key": data["key"], "version": data["version"], "data": data}
            )

        def save(self, method, body):
            key = self.path_key()
            if method == "POST":
                api.version += 1
                rows = {}
                for n, new in enumerate(body):
                    name = f"NEWK{2345 + n}"
                    data = {**new, "key": name, "version": api.version}
                    api.store[f"{key}/{name}"] = data
                    rows[str(n)] = {"key": name, "version": api.version, "data": data}
                keys = {n: row["key"] for n, row in rows.items()}
                reply = {"successful": rows, "success": keys}
                return 200, {**reply, "unchanged": {}, "failed": {}}
            if key not in api.store:
                return 404, None
            given = self.headers.get("If-Unmodified-Since-Version")
            if given is None:
                return 428, None
            if int(given) != api.store[key]["version"]:
                return 412, None
            api.version += 1
            if method == "DELETE":
                del api.store[key]
                return 204, None
            old = api.store[key]
            kept = old if method == "PATCH" else {"key": old["key"]}
            api.store[key] = {**kept, **body, "version": api.version}
            return 204, None

        def write(self):
            size = int(self.headers.get("Content-Length") or 0)
            body = json.loads(self.rfile.read(size)) if size else None
            api.writes.append((self.command, self.path, body, self.headers))
            forced = api.replies.pop(0) if api.replies else None
            status, reply, headers = 0, None, None
            if not forced or forced[3]:
                status, reply = self.save(self.command, body)
            if forced:
                status, reply, headers = forced[:3]
            api.started.set()
            if api.stall:
                api.release.wait(3)
            return self.send(status, reply, headers)

        do_POST = do_PATCH = do_PUT = do_DELETE = write

    with WriteServer(("127.0.0.1", 0), Handler) as api:
        api.store = {
            "items/ABCD2345": deepcopy(ITEM),
            "collections/SUBC2345": deepcopy(COLLECTION),
        }
        api.version = 7
        api.writes = []
        api.calls = []
        api.replies = []
        api.stall = False
        api.unreadable = False
        api.started = threading.Event()
        api.release = threading.Event()
        api.base = f"http://127.0.0.1:{api.server_port}"
        worker = threading.Thread(target=api.serve_forever, args=(0.02,))
        worker.start()
        try:
            yield api
        finally:
            api.release.set()
            api.shutdown()
            worker.join()
