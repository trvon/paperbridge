"""Synthetic publishers behind a fake DevTools endpoint or a real sandboxed Chromium.

Pages are keyed by their public URL. Nothing here leaves this machine.
"""

import base64
import hashlib
import json
import os
import re
import signal
import ssl
import struct
import subprocess
import threading
import time
import urllib.request
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from tempfile import TemporaryDirectory
from urllib.parse import unquote, urljoin, urlsplit

LOCAL_ONLY = (
    "/usr/bin/sandbox-exec",
    "-p",
    '(version 1)(allow default)(deny network-outbound)(allow network-outbound (remote ip "localhost:*"))',
)


class Web:
    """URL -> (status, type, body) or a redirect target. Also serves Crossref records."""

    def __init__(self):
        self.pages, self.works, self.requests, self.delay = {}, {}, [], {}
        self.attachments = set()  # URLs that a browser saves instead of showing.
        self.arxiv = {}  # Path -> status, type and body.
        self.checks = {}  # URL -> page that it answers with until a tab opens it.

    def html(self, url, body):
        self.pages[url] = (200, "text/html; charset=utf-8", body.encode())

    def pdf(self, url, data):
        self.pages[url] = (200, "application/pdf", data)

    def attachment(self, url, data):
        self.pdf(url, data)
        self.attachments.add(url)

    def check(self, url, body):
        self.checks[url] = (200, "text/html; charset=utf-8", body.encode())

    def redirect(self, url, target):
        self.pages[url] = target

    def get(self, url, opened=False):
        self.requests.append(url)
        time.sleep(self.delay.get(url, 0))
        if opened:
            self.checks.pop(url, None)
        elif url in self.checks:
            return self.checks[url]
        return self.pages.get(url, (404, "text/html", b"<title>Not found</title>"))

    def load(self, url, opened=False):
        """Follow redirects like a browser. Returns the final URL, response and any http:// hop."""
        insecure = False
        for _ in range(10):
            insecure |= url.startswith("http://")
            found = self.get(url, opened)
            if not isinstance(found, str):
                return url, found, insecure
            url = urljoin(url, found)
        raise AssertionError("redirect loop at " + url)


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    scheme = "http"

    def log_message(self, *_):
        pass

    def do_GET(self):
        web = self.server.web
        path, attachment = self.path, False
        if path.startswith("/crossref/works/"):
            work = web.works.get(unquote(path.removeprefix("/crossref/works/")).lower())
            found = (
                (200, "application/json", json.dumps({"message": work}).encode())
                if work
                else (404, "text/plain", b"")
            )
        elif path.startswith("/arxiv/"):
            web.requests.append(path)
            found = web.arxiv.get(path.split("?")[0], (404, "text/plain", b""))
        else:
            host = self.headers["Host"].removesuffix(":443").removesuffix(":80")
            url = f"{self.server.scheme}://{host}{path}"
            opened = self.headers.get("Sec-Fetch-Mode") == "navigate"
            found = web.get(url, opened)
            attachment = url in web.attachments and url not in web.checks
        if isinstance(found, str):
            self.send_response(302)
            self.send_header("Location", found)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        status, kind, body = found
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        if attachment:
            self.send_header("Content-Disposition", "attachment; filename=paper.pdf")
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass


@contextmanager
def listen(web, certificate=None, handler=Handler):
    server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
    server.daemon_threads = True
    server.web, server.scheme = web, "https" if certificate else "http"
    if certificate:
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(certificate)
        server.socket = context.wrap_socket(
            server.socket, server_side=True, do_handshake_on_connect=False
        )
        server.handle_error = lambda *_: None
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        yield server.server_port
    finally:
        server.shutdown()
        server.server_close()


def title(body):
    found = re.search(rb"<title>(.*?)</title>", body, re.DOTALL)
    return found[1].decode() if found else ""


class FakeChrome:
    """Enough of DevTools for one client. Runs no page scripts: it answers known markers."""

    def __init__(self, web):
        self.web, self.tabs, self.commands, self.activated = web, {}, [], []
        self.blob, self.at, self.origins, self.chunks = b"", 0, [], 0
        self.break_after = None  # Drop the connection at this command.
        self.socket_url = None
        self.process = {"type": "browser", "id": os.getpid()}
        self.cookies, self.closing = [], lambda: None
        self.fragment = self.deny = False
        self.scripts, self.lie, self.downloads = [], None, []
        self.refuse = self.slow = None  # Fail this command, or answer it after 3 s.

    def open_pages(self):
        return [tab["url"] for tab in self.tabs.values()]

    def run(self, method, params, session):
        tab = self.tabs.get(session)
        if method == self.slow:
            time.sleep(3)
        if method == self.refuse:
            raise KeyError(method)
        if method == "SystemInfo.getProcessInfo":
            return {"processInfo": [{"type": "GPU", "id": 1}, self.process]}
        if method == "Storage.getCookies":
            return {"cookies": self.cookies}
        if method == "Browser.close":
            self.closing()
            return {}
        if method == "Target.createTarget":
            assert params["url"] == "about:blank"
            key = f"TAB{len(self.commands)}"
            self.tabs[key] = {"url": "about:blank", "type": "", "title": "", "html": ""}
            return {"targetId": key}
        if method == "Target.attachToTarget":
            assert params["flatten"] is True
            return {"sessionId": params["targetId"]}
        if method == "Target.getTargetInfo":
            page = self.tabs[params["targetId"]]
            return {"targetInfo": {"url": page["url"], "title": page["title"]}}
        if method == "Target.closeTarget":
            del self.tabs[params["targetId"]]
            return {"success": True}
        if method == "Target.activateTarget":
            self.activated.append(params["targetId"])
            return {}
        if method in (
            "Target.detachFromTarget",
            "Runtime.releaseObjectGroup",
            "IO.close",
        ):
            return {}
        assert tab is not None, method
        if method == "Page.navigate":
            url, (_, kind, body), insecure = self.web.load(params["url"], True)
            if insecure:
                return {"frameId": "F", "errorText": "net::ERR_BLOCKED_BY_CLIENT"}
            if url in self.web.attachments:
                if not self.deny:
                    self.downloads.append(url)
                return {"frameId": "F", "errorText": "net::ERR_ABORTED"}
            page = "html" in kind
            tab.update(
                url=url,
                type=kind.split(";")[0],
                title=title(body) if page else "",
                html=body.decode() if page else "",
            )
            return {"frameId": "F"}
        if method == "Page.setDownloadBehavior":
            self.deny = params["behavior"] == "deny"
            return {}
        if method == "Network.loadNetworkResource":
            assert params["frameId"] == "F" and params["options"]["includeCredentials"]
            _, (status, kind, self.blob), _ = self.web.load(params["url"])
            self.at = 0
            return {
                "resource": {
                    "success": status == 200,
                    "httpStatusCode": status,
                    "headers": {"Content-Type": kind},
                }
                | ({"stream": "blob:U"} if status == 200 else {})
            }
        if method == "Page.createIsolatedWorld":
            return {"executionContextId": 7}
        if method == "Runtime.evaluate":
            return self.evaluate(tab, params)
        if method == "Runtime.callFunctionOn":
            assert params["objectId"] == "RESULT"
            if "info" in params["functionDeclaration"]:
                return {"result": {"type": "string", "value": self.info}}
            return {"result": {"type": "object", "objectId": "BLOB"}}
        if method == "IO.resolveBlob":
            assert params["objectId"] == "BLOB"
            self.at = 0
            return {"uuid": "U"}
        if method == "IO.read":
            assert params["handle"] == "blob:U"
            data = self.blob[self.at : self.at + params["size"]]
            self.at += len(data)
            self.chunks += 1
            return {
                "base64Encoded": True,
                "data": base64.b64encode(data).decode(),
                "eof": self.at == len(self.blob),
            }
        raise AssertionError("unexpected command " + method)

    def evaluate(self, tab, params):
        script = params["expression"]
        self.scripts.append(re.match(r"/\*paperbridge:(\w+)\*/", script)[1])
        if script.startswith("/*paperbridge:state*/"):
            state = {k: tab[k] for k in ("url", "type", "title")} | {
                "ready": "complete"
            }
            state["url"] = self.lie or state["url"]
            return {"result": {"type": "string", "value": json.dumps(state)}}
        if script.startswith("/*paperbridge:html*/"):
            return {"result": {"type": "string", "value": tab["html"]}}
        assert script.startswith("/*paperbridge:fetch*/"), script
        assert params["contextId"] == 7 and params["awaitPromise"] is True
        link = json.loads(re.search(r'fetch\(("(?:[^"\\]|\\.)*")', script)[1])
        final, (status, _, body), _ = self.web.load(urljoin(tab["url"], link))
        if urlsplit(final)[:2] != urlsplit(tab["url"])[:2]:
            return {
                "result": {"type": "object"},
                "exceptionDetails": {"text": "failed"},
            }
        pdf = body.startswith(b"%PDF-")
        self.blob = body
        self.info = json.dumps(
            {"status": status, "url": final, "size": len(body), "pdf": pdf}
        )
        return {"result": {"type": "object", "objectId": "RESULT"}}


class Socket(Handler):
    """The DevTools side of RFC 6455, strict about what a client must send."""

    def do_GET(self):
        chrome = self.server.web
        if self.path == "/json/version":
            url = (
                chrome.socket_url
                or f"ws://127.0.0.1:{self.server.server_port}/devtools/x"
            )
            body = json.dumps({"Browser": "Fake", "webSocketDebuggerUrl": url}).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        assert self.path == "/devtools/x"
        if self.headers["Origin"]:
            self.send_error(403)
            return
        key = self.headers["Sec-WebSocket-Key"]
        assert len(base64.b64decode(key)) == 16
        accept = hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode())
        self.send_response(101)
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header(
            "Sec-WebSocket-Accept", base64.b64encode(accept.digest()).decode()
        )
        self.end_headers()
        self.close_connection = True
        try:
            while self.exchange(chrome):
                pass
        except (ConnectionError, struct.error):
            pass

    def frame(self, data, opcode=1, final=True):
        size = len(data)
        head = bytes([(0x80 if final else 0) | opcode])
        head += (
            bytes([size])
            if size < 126
            else struct.pack(">BH", 126, size)
            if size < 65536
            else struct.pack(">BQ", 127, size)
        )
        self.wfile.write(head + data)
        self.wfile.flush()

    def exchange(self, chrome):
        first, second = struct.unpack("BB", self.rfile.read(2))
        assert second & 0x80, "client frames must be masked"
        size = second & 0x7F
        if size == 126:
            size = struct.unpack(">H", self.rfile.read(2))[0]
        elif size == 127:
            size = struct.unpack(">Q", self.rfile.read(8))[0]
        mask = self.rfile.read(4)
        data = bytes(c ^ mask[i % 4] for i, c in enumerate(self.rfile.read(size)))
        if first & 0x0F == 10:
            assert data == b"beat"
            return True
        assert first == 0x81
        command = json.loads(data)
        method = command["method"]
        chrome.commands.append(method)
        if chrome.break_after == method:
            return False
        reply = {"id": command["id"]}
        try:
            reply["result"] = chrome.run(
                method, command["params"], command.get("sessionId")
            )
        except KeyError:
            reply["error"] = {"code": -32000, "message": "synthetic"}
        # Events and pings arrive between replies.
        self.frame(
            json.dumps({"method": "Target.targetInfoChanged", "params": {}}).encode()
        )
        self.frame(b"beat", opcode=9)
        text = json.dumps(reply).encode()
        if chrome.fragment and len(text) > 10:
            self.frame(text[:5], final=False)
            self.frame(text[5:], opcode=0)
        else:
            self.frame(text)
        return True


@contextmanager
def fake_chrome(web):
    chrome = FakeChrome(web)
    with listen(chrome, handler=Socket) as port:
        chrome.url = f"http://127.0.0.1:{port}"
        yield chrome


class RealChrome:
    activated = None

    def __init__(self, port):
        self.url = f"http://127.0.0.1:{port}"
        self.first = {page["id"] for page in self.pages()}

    def pages(self):
        with urllib.request.urlopen(self.url + "/json/list", timeout=10) as reply:
            return [page for page in json.load(reply) if page["type"] == "page"]

    @property
    def downloads(self):
        return [file.name for file in self.saved.iterdir()]

    def open_pages(self):
        return [page["url"] for page in self.pages() if page["id"] not in self.first]


@contextmanager
def real_chrome(web, binary):
    """A throwaway profile, no network beyond loopback, every public host mapped here."""
    # Chrome's helpers can still be writing the profile when it is removed.
    with TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
        home = Path(tmp)
        subject = [
            "-subj",
            "/CN=fixture",
            "-days",
            "2",
            "-nodes",
            "-newkey",
            "rsa:2048",
        ]
        files = ["-keyout", str(home / "key"), "-out", str(home / "cert")]
        subprocess.run(
            ["openssl", "req", "-x509", *subject, *files],
            check=True,
            capture_output=True,
        )
        both = home / "both.pem"
        both.write_bytes((home / "key").read_bytes() + (home / "cert").read_bytes())
        with listen(web, both) as secure, listen(web) as plain:
            saved = home / "downloads"
            saved.mkdir()
            (home / "profile/Default").mkdir(parents=True)
            settings = {"download": {"default_directory": str(saved)}}
            (home / "profile/Default/Preferences").write_text(json.dumps(settings))
            rules = f"MAP *:443 127.0.0.1:{secure},MAP *:80 127.0.0.1:{plain}"
            words = [
                *LOCAL_ONLY,
                binary,
                # The outer sandbox stays; Chromium cannot nest its own inside it.
                "--no-sandbox",
                # HOME is temporary and has no keychain, so macOS would show a dialog.
                "--use-mock-keychain",
                # Chrome copies itself for every start into a folder that the user's own
                # Chrome shares. A killed Chrome never removes its copy.
                "--disable-features=MacAppCodeSignClone",
                "--password-store=basic",
                "--disable-background-networking",
                "--ignore-certificate-errors",
                "--host-resolver-rules=" + rules,
            ]
            process = subprocess.Popen(
                [
                    *words,
                    "--headless=new",
                    "--remote-debugging-port=0",
                    "--no-first-run",
                    f"--user-data-dir={home / 'profile'}",
                    "about:blank",
                ],
                env={"HOME": tmp, "PATH": "/usr/bin:/bin", "TMPDIR": tmp},
                stdout=subprocess.DEVNULL,
                stderr=(home / "log").open("wb"),
                start_new_session=True,
            )
            try:
                ready = home / "profile/DevToolsActivePort"
                for _ in range(200):
                    if ready.exists() and "\n" in ready.read_text():
                        break
                    if process.poll() is not None:
                        raise RuntimeError("Chromium did not start")
                    time.sleep(0.1)
                if not ready.exists():
                    raise RuntimeError(
                        "Chromium is not ready after 20 s: "
                        + (home / "log").read_text(errors="replace")[-1500:]
                    )
                chrome = RealChrome(int(ready.read_text().split()[0]))
                chrome.words = words  # Starts another one like it.
                chrome.saved = saved
                yield chrome
            finally:
                # The profile is disposable, and a clean exit takes seconds.
                os.killpg(process.pid, signal.SIGKILL)
                process.wait(10)


def test_browser():
    return os.environ.get("PAPERBRIDGE_TEST_CHROME")
