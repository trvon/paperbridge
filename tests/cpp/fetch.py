"""fetch_paper against synthetic publishers. Set PAPERBRIDGE_TEST_CHROME to a Chromium or
headless-shell binary to repeat the scenarios in a real, sandboxed browser."""

import importlib
import json
import os
import queue
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/dev"))
fixture = importlib.import_module("browser_fixture")
BINARY = ROOT / "target/cpp-debug/paperbridge-cpp"
if __name__ == "__main__" and len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    BINARY = Path(sys.argv.pop(1)).resolve()

SAMPLES = ROOT / "crates/paperseed/tests/fixtures"
PDF = (SAMPLES / "arxiv_1408_5939_planar_subgraphs.pdf").read_bytes()
DOI = "10.1145/3460120.3484766"
PROXY = "uccs.idm.oclc.org"
GATEWAY = f"https://{PROXY}/login?url="
RESOLVER = "https://example.search.serialssolutions.com/"
MENU_URL = RESOLVER + "?url_ver=Z39.88-2004&rft_id=info%3Adoi%2F"
DATABASE_MENU = "https://login.uccs.idm.oclc.org/menu"
EMPTY_MENU = "<html><body>No direct link.</body></html>"


def page(name):
    return (ROOT / "tests/fixtures/fetch" / (name + ".html")).read_text()


def work(doi=DOI, url=None, **extra):
    record = {
        "DOI": doi,
        "title": ["Synthetic ACM landing fixture"],
        "author": [{"given": "Ada", "family": "Lovelace"}],
        "container-title": ["Fixture Conference"],
        "published-print": {"date-parts": [[2021, 11, 12]]},
        "URL": "https://doi.org/" + doi,
        "type": "proceedings-article",
    }
    if url:
        record["resource"] = {"primary": {"URL": url}}
    return record | extra


class Server:
    """An MCP session that can have several calls in flight."""

    def __init__(self, home, env):
        wrap = fixture.LOCAL_ONLY if Path(fixture.LOCAL_ONLY[0]).exists() else ()
        self.process = subprocess.Popen(
            [*wrap, BINARY, "serve", "--profile", "full"],
            cwd=home,
            env=env,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
        )
        self.replies, self.next = queue.Queue(), 0
        threading.Thread(target=self.read, daemon=True).start()
        client = {"name": "test", "version": "1"}
        self.request(
            "initialize",
            protocolVersion="2025-06-18",
            capabilities={},
            clientInfo=client,
        )
        self.replies.get(timeout=10)
        self.send({"method": "notifications/initialized"})

    def read(self):
        for line in self.process.stdout:
            self.replies.put(json.loads(line))

    def send(self, message):
        self.process.stdin.write(
            json.dumps({"jsonrpc": "2.0"} | message).encode() + b"\n"
        )
        self.process.stdin.flush()

    def request(self, method, **params):
        self.next += 1
        self.send({"id": self.next, "method": method, "params": params})
        return self.next

    def start(self, name, **arguments):
        return self.request("tools/call", name=name, arguments=arguments)

    def call(self, name, **arguments):
        key = self.start(name, **arguments)
        reply = self.replies.get(timeout=90)
        assert reply["id"] == key
        if "error" in reply:
            return {
                "error": reply["error"]["code"],
                "reason": reply["error"]["message"],
            }
        return reply["result"]["structuredContent"]

    def close(self):
        self.process.stdin.close()
        self.process.wait(10)
        self.process.stdout.close()


class Scenarios:
    """Shared by the fake and the real browser."""

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.home = Path(temp.name)
        self.web = fixture.Web()
        stack = self.enterContext(self.browser())
        self.chrome = stack
        port = self.enterContext(fixture.listen(self.web))
        self.env = {
            "HOME": temp.name,
            "PATH": os.defpath,
            "XDG_CONFIG_HOME": temp.name,
            "XDG_DATA_HOME": temp.name,
            "PAPERBRIDGE_PAPERSEED_CORPUS_ROOT": str(self.home / "corpus"),
            "PAPERBRIDGE_ALLOW_BROWSER": "1",
            "PAPERBRIDGE_ALLOW_PROVIDERS": "1",
            "PAPERBRIDGE_PROVIDER_FIXTURE_PORT": str(port),
        }

    def institution(self, resolver=True):
        self.env["PAPERBRIDGE_INSTITUTION_ACCESS_MODE"] = "fallback"
        self.env["PAPERBRIDGE_INSTITUTION_GATEWAY_URL"] = GATEWAY
        if resolver:
            self.env["PAPERBRIDGE_INSTITUTION_RESOLVER_URL"] = RESOLVER

    @contextmanager
    def serve(self):
        server = Server(self.home, self.env)
        try:
            yield server
        finally:
            server.close()

    def fetch(self, doi=DOI, **args):
        with self.serve() as server:
            return server.call("fetch_paper", doi=doi, cdp_url=self.chrome.url, **args)

    def menu(self, body, doi=DOI):
        self.web.html(MENU_URL + doi.replace("/", "%2F"), body)

    def proxied_acm(self):
        base = "https://dl-acm-org." + PROXY
        self.web.html(f"{base}/doi/{DOI}", page("acm_landing"))
        self.web.pdf(f"{base}/doi/pdf/{DOI}?download=true", PDF)
        return f"{base}/doi/{DOI}"

    def papers(self):
        path = self.home / "corpus/corpus.json"
        return json.loads(path.read_text())["papers"] if path.exists() else []

    def expect(self, result, **fields):
        self.assertEqual({k: result.get(k) for k in fields}, fields, result)

    def closed(self):
        # Chrome answers closeTarget before the tab is gone.
        deadline = time.monotonic() + 5
        while (pages := self.chrome.open_pages()) and time.monotonic() < deadline:
            time.sleep(0.05)
        self.assertEqual(pages, [])

    def test_fetch_import_and_cache(self):
        self.web.works[DOI] = work()
        landing = f"https://dl.acm.org/doi/{DOI}"
        self.web.redirect("https://doi.org/" + DOI, landing)
        self.web.html(landing, page("acm_landing"))
        self.web.pdf(f"https://dl.acm.org/doi/pdf/{DOI}?download=true", PDF)
        with self.serve() as server:
            args = {"cdp_url": self.chrome.url}
            result = server.call("fetch_paper", doi="https://doi.org/" + DOI, **args)
            self.expect(
                result,
                doi=DOI,
                status="ok",
                provider="acm",
                rule="acm_doi_pdf",
                route="direct",
                landing_url=landing,
                bytes=len(PDF),
                ingested=True,
                cached=False,
                title="Synthetic ACM landing fixture",
            )
            self.closed()
            [row] = self.papers()
            metadata = row["paper"]["metadata"]
            self.assertEqual(metadata["id"], result["paper_id"])
            self.assertEqual(metadata["doi"], DOI)
            self.assertEqual(metadata["authors"], ["Lovelace, Ada"])
            self.assertEqual(metadata["year"], 2021)
            self.assertEqual(metadata["venue"], "Fixture Conference")
            self.assertEqual(metadata["license"], "user-owned-private")
            self.assertEqual(Path(row["paper"]["file"]["path"]).read_bytes(), PDF)
            self.assertEqual(result["extractor"], "builtin")
            opened = server.call("open_paper", doi=DOI, want=["fulltext"])
            self.assertGreater(opened["fulltext"]["total_chars"], 10_000)
            before = len(self.web.requests)
            again = server.call("fetch_paper", doi=DOI, **args)
            self.expect(again, status="ok", cached=True, paper_id=result["paper_id"])
            self.assertEqual(len(self.web.requests), before)
            forced = server.call("fetch_paper", doi=DOI, force=True, **args)
            self.expect(forced, status="ok", cached=False, extractor=None)
            self.assertEqual(len(self.papers()), 1)

    def test_sign_in_leaves_the_tab_open(self):
        self.web.works[DOI] = work()
        login = "https://login.microsoftonline.com/common/oauth2/authorize"
        self.web.redirect("https://doi.org/" + DOI, login + "?state=secret")
        self.web.html(login + "?state=secret", page("microsoft_login"))
        result = self.fetch()
        self.expect(
            result,
            status="auth_required",
            landing_url=login,
            ingested=False,
            route="direct",
        )
        self.assertNotIn("secret", json.dumps(result))
        self.assertIn("Sign in", result["next"])
        self.assertEqual(len(self.chrome.open_pages()), 1)
        self.assertEqual(self.papers(), [])

    def test_gateway_login_form(self):
        self.institution(resolver=False)
        self.web.works[DOI] = work()
        self.web.html(GATEWAY + "https://doi.org/" + DOI, page("ezproxy_login"))
        result = self.fetch()
        self.expect(result, status="auth_required")
        self.assertTrue(result["landing_url"].startswith(GATEWAY))
        self.assertEqual(len(self.chrome.open_pages()), 1)

    def test_link_on_another_host(self):
        doi = "10.1016/j.cose.2024.103747"
        landing = "https://www.sciencedirect.com/science/article/pii/S0167404824000579"
        asset = "https://pdf.sciencedirectassets.com/main.pdf?token=1"
        self.web.works[doi] = work(doi)
        self.web.redirect("https://doi.org/" + doi, landing)
        self.web.html(landing, page("sciencedirect_landing"))
        link = (
            landing
            + "/pdfft?md5=0123456789abcdef&pid=1-s2.0-S0167404824000579-main.pdf"
        )
        self.web.redirect(link, asset)
        self.web.pdf(asset, PDF)
        self.expect(
            self.fetch(doi),
            status="ok",
            provider="science_direct",
            rule="sciencedirect_pdfft",
            pdf_url=link,
        )
        self.closed()

    def test_paywall_missing_link_and_stub(self):
        landing = f"https://dl.acm.org/doi/{DOI}"
        link = f"https://dl.acm.org/doi/pdf/{DOI}?download=true"
        self.web.works[DOI] = work()
        self.web.redirect("https://doi.org/" + DOI, landing)
        self.web.html(landing, page("acm_landing"))
        self.web.html(link, "<title>Get access</title>")
        result = self.fetch()
        self.expect(result, status="no_pdf", rule="acm_doi_pdf")
        self.assertIn("does not start with %PDF-", result["reason"])
        for data, reason in (
            (b"%PDF-1.4\n%%EOF", "below the 8192-byte floor"),
            (PDF[:-3000], "incomplete"),
        ):
            self.web.pdf(link, data)
            result = self.fetch()
            self.expect(result, status="no_pdf")
            self.assertIn(reason, result["reason"])
        self.web.html(landing, "<title>x</title>")
        self.web.works["10.5555/two"] = work("10.5555/two")
        self.web.html("https://doi.org/10.5555/two", "<html>no link here</html>")
        result = self.fetch("10.5555/two")
        self.expect(result, status="no_pdf", provider="generic")
        self.assertIn("no PDF rule matched", result["reason"])
        self.closed()
        self.assertEqual(self.papers(), [])

    def test_large_pdf_and_direct_pdf(self):
        big = PDF[:-6] + b"\n" + os.urandom(1_300_000) + b"\n%%EOF\n"
        self.web.works[DOI] = work()
        self.web.html(
            "https://doi.org/" + DOI,
            '<meta name="citation_pdf_url" content="https://doi.org/files/one.pdf">',
        )
        self.web.pdf("https://doi.org/files/one.pdf", big)
        result = self.fetch()
        self.expect(result, status="ok", provider="generic", rule="citation_pdf_url")
        [row] = self.papers()
        self.assertEqual(Path(row["paper"]["file"]["path"]).read_bytes(), big)

    def test_refetch_replaces_an_older_copy(self):
        self.web.works[DOI] = work()
        url = "https://doi.org/files/one.pdf"
        self.web.html(
            "https://doi.org/" + DOI, f'<meta name="citation_pdf_url" content="{url}">'
        )
        self.web.pdf(url, PDF)
        first = self.fetch()
        self.web.pdf(url, PDF + b"\n")
        second = self.fetch(force=True)
        self.expect(second, status="ok", replaced=[first["paper_id"]])
        self.assertEqual(len(self.papers()), 1)

    def test_resolver_menu_link(self):
        self.institution()
        self.web.works[DOI] = work()
        self.menu(page("resolver_menu"))
        landing = self.proxied_acm()
        self.web.redirect(f"{GATEWAY}https://dl.acm.org/doi/{DOI}", landing)
        self.expect(
            self.fetch(),
            status="ok",
            route="resolver_menu",
            route_url=MENU_URL + DOI.replace("/", "%2F"),
            landing_url=landing,
            provider="acm",
        )
        logins = [url for url in self.web.requests if url.startswith(GATEWAY)]
        self.assertEqual(len(logins), 1, "the first link was enough")
        self.closed()

    def test_menu_without_links_uses_the_gateway(self):
        self.institution()
        doi = "10.1007/s10207-023-00803-x"
        host = "https://link-springer-com." + PROXY
        self.web.works[doi] = work(doi, "http://link.springer.com/" + doi)
        self.menu(EMPTY_MENU, doi)
        self.web.redirect(
            f"{GATEWAY}https://link.springer.com/{doi}", f"{host}/article/{doi}"
        )
        self.web.html(f"{host}/article/{doi}", page("springer_landing"))
        self.web.pdf(f"{host}/content/pdf/{doi}.pdf", PDF)
        self.expect(
            self.fetch(doi),
            status="ok",
            route="gateway_publisher",
            provider="springer",
            rule="springer_content_pdf",
            pdf_url=f"{host}/content/pdf/{doi}.pdf",
        )

    def test_menu_links_without_a_pdf_then_doi_route(self):
        self.institution()
        self.web.works[DOI] = work()
        self.menu(page("resolver_menu"))
        dead = "https://portal.example.test/unavailable"
        for path in (f"doi/{DOI}", f"doi/abs/{DOI}", "conference/ccs"):
            self.web.redirect(f"{GATEWAY}https://dl.acm.org/{path}", dead)
        self.web.html(dead, "<html>Not in your subscription</html>")
        self.web.redirect(GATEWAY + "https://doi.org/" + DOI, self.proxied_acm())
        self.expect(self.fetch(), status="ok", route="gateway_doi", provider="acm")

    def test_ieee_through_the_gateway(self):
        self.institution()
        doi = "10.1109/cns.2015.7346912"
        host = "https://ieeexplore-ieee-org." + PROXY
        self.web.works[doi] = work(doi, "http://ieeexplore.ieee.org/document/7346912/")
        self.menu(EMPTY_MENU, doi)
        self.web.redirect(
            f"{GATEWAY}https://ieeexplore.ieee.org/document/7346912/",
            host + "/document/7346912/",
        )
        self.web.html(host + "/document/7346912/", page("ieee_landing"))
        self.web.pdf(host + "/stampPDF/getPDF.jsp?tp=&arnumber=7346912&ref=", PDF)
        self.expect(
            self.fetch(doi), status="ok", rule="ieee_stamp_pdf", provider="ieee"
        )

    def test_preview_is_not_entitled(self):
        self.institution()
        doi = "10.1007/978-3-540-45248-5_13"
        chapter = f"https://link-springer-com.{PROXY}/chapter/{doi}"
        self.web.works[doi] = work(doi, "http://link.springer.com/" + doi)
        self.menu(EMPTY_MENU, doi)
        self.web.redirect(f"{GATEWAY}https://link.springer.com/{doi}", chapter)
        self.web.html(chapter, page("springer_preview"))
        self.web.redirect(
            f"https://link-springer-com.{PROXY}/content/pdf/{doi}.pdf", chapter
        )
        result = self.fetch(doi)
        self.expect(result, status="not_entitled", route="gateway_publisher")
        self.assertIn("preview only", result["reason"])
        self.assertIn("not entitled", result["reason"])
        self.assertIn("signing in again changes nothing", result["next"])
        self.assertFalse([url for url in self.web.requests if "doi.org" in url])
        self.closed()

    def test_database_menu(self):
        self.institution()
        self.web.works[DOI] = work()
        self.menu(EMPTY_MENU)
        self.web.redirect(GATEWAY + "https://doi.org/" + DOI, DATABASE_MENU)
        self.web.html(DATABASE_MENU, page("ezproxy_database_menu"))
        result = self.fetch()
        self.expect(
            result,
            status="gateway_menu",
            route="gateway_doi",
            landing_url=DATABASE_MENU,
        )
        self.assertTrue(result["reason"].startswith("EZproxy did not recognise"))
        self.assertNotIn("sign-in", result["reason"])
        self.closed()

    def journal(self, publisher):
        """The resolver knows only the journal and forwards to its contents page."""
        self.institution()
        doi = "10.3390/app11177868"
        toc = "https://doaj.org/toc/06b1b003af9c4e6e9323930c4fd7279a"
        self.web.works[doi] = work(doi, publisher)
        self.web.redirect(MENU_URL + doi.replace("/", "%2F"), toc)
        self.web.html(toc, page("doaj_toc"))
        for target in (publisher, "https://doi.org/" + doi):
            self.web.redirect(GATEWAY + target, DATABASE_MENU)
        self.web.html(DATABASE_MENU, page("ezproxy_database_menu"))
        return doi

    def test_open_copy_after_a_journal_page(self):
        publisher = "https://www.mdpi.com/2076-3417/11/17/7868"
        doi = self.journal(publisher)
        self.web.html(publisher, page("mdpi_landing"))
        self.web.pdf(publisher + "/pdf?version=1630920013", PDF)
        self.expect(
            self.fetch(doi), status="ok", route="publisher", landing_url=publisher
        )
        self.closed()

    def test_open_routes_never_change_the_outcome(self):
        publisher = "https://www.mdpi.com/2076-3417/11/17/7868"
        doi = self.journal(publisher)
        empty = f"https://www-mdpi-com.{PROXY}/empty"
        self.web.redirect(GATEWAY + publisher, empty)
        self.web.html(empty, "<title>Article</title>No files.")
        link = "https://files.example.org/7868.pdf"
        self.web.html(publisher, f'<meta name="citation_pdf_url" content="{link}">')
        login = "https://login.microsoftonline.com/common/oauth2/authorize?x=1"
        self.web.redirect(link, login)
        self.web.html(login, page("microsoft_login"))
        result = self.fetch(doi)
        self.expect(result, status="no_pdf", route="gateway_publisher")
        self.assertIn("asks for sign-in", result["reason"])
        self.assertIn("is a journal-level page, not the article", result["reason"])
        self.closed()

    def test_lookalike_hosts_get_no_publisher_rule(self):
        self.institution(resolver=False)
        self.web.works[DOI] = work()
        for host in ("evil.dl.acm.org.attacker.test", "dl-acm-org.attacker.test"):
            landing = f"https://{host}/doi/{DOI}"
            self.web.redirect(GATEWAY + "https://doi.org/" + DOI, landing)
            self.web.html(landing, "<title>Article</title>")
            self.expect(
                self.fetch(), status="no_pdf", provider="generic", landing_url=landing
            )
        self.assertFalse([url for url in self.web.requests if "/doi/pdf/" in url])

    def test_proxied_page_keeps_the_session_host(self):
        self.institution(resolver=False)
        doi = "10.1002/spe.3200"
        host = "https://onlinelibrary-wiley-com." + PROXY
        self.web.works[doi] = work(doi)
        self.web.redirect(GATEWAY + "https://doi.org/" + doi, f"{host}/doi/{doi}")
        self.web.html(f"{host}/doi/{doi}", page("wiley_landing"))
        self.web.html(f"{host}/doi/pdfdirect/{doi}?download=true", "<title>x</title>")
        self.web.pdf(f"{host}/doi/pdf/{doi}", PDF)
        self.expect(
            self.fetch(doi),
            status="ok",
            provider="wiley",
            rule="citation_pdf_url",
            pdf_url=f"{host}/doi/pdf/{doi}",
        )

    def test_slow_page_is_cancelled_and_does_not_block_other_calls(self):
        self.web.works[DOI] = work()
        slow = "https://doi.org/" + DOI
        self.web.html(slow, "<title>Slow</title>")
        # The fake browser is busy for this long, and a cancelled call waits 2 s for the tab to close.
        self.web.delay[slow] = 1.5
        with self.serve() as server:
            fetch = server.start("fetch_paper", doi=DOI, cdp_url=self.chrome.url)
            started = time.monotonic()
            while slow not in self.web.requests:
                self.assertLess(time.monotonic() - started, 30, "the page never opened")
                time.sleep(0.05)
            self.assertEqual(server.call("backend_info")["mode"], "offline")
            server.send(
                {"method": "notifications/cancelled", "params": {"requestId": fetch}}
            )
            deadline = time.monotonic() + 10
            while self.chrome.open_pages() and time.monotonic() < deadline:
                time.sleep(0.1)
            self.closed()
            self.web.delay[slow] = 3
            self.expect(
                server.call(
                    "fetch_paper", doi=DOI, cdp_url=self.chrome.url, timeout_ms=1500
                ),
                error="timeout",
            )
            self.closed()
            self.assertTrue(server.replies.empty())


class FakeBrowser(Scenarios, unittest.TestCase):
    def browser(self):
        return fixture.fake_chrome(self.web)

    def test_split_messages(self):
        self.chrome.fragment = True
        self.web.works[DOI] = work()
        self.web.html("https://doi.org/" + DOI, "<title>x</title>")
        self.expect(self.fetch(), status="no_pdf")

    def test_blocked_http_form_is_named(self):
        self.institution()
        self.web.works[DOI] = work()
        self.menu(EMPTY_MENU)
        self.web.redirect(
            GATEWAY + "https://doi.org/" + DOI, f"http://dl.acm.org.{PROXY}/doi/x"
        )
        result = self.fetch()
        self.expect(result, status="no_pdf")
        self.assertIn(
            "gateway DOI route: navigation failed: net::ERR_BLOCKED_BY_CLIENT",
            result["reason"],
        )
        self.assertIn("http:// publisher URL", result["reason"])

    def test_commands_are_few(self):
        """No typing, no cookies, no storage: only these commands are ever sent."""
        self.test_fetch_import_and_cache()
        self.assertLessEqual(
            set(self.chrome.commands),
            {
                "Target.createTarget",
                "Target.attachToTarget",
                "Target.getTargetInfo",
                "Target.closeTarget",
                "Page.navigate",
                "Page.createIsolatedWorld",
                "Runtime.evaluate",
                "Runtime.callFunctionOn",
                "Runtime.releaseObjectGroup",
                "IO.resolveBlob",
                "IO.read",
                "IO.close",
            },
        )
        self.assertEqual(self.chrome.activated, [])

    def test_identity_page_is_not_read(self):
        self.test_sign_in_leaves_the_tab_open()
        self.assertEqual(set(self.chrome.scripts), {"state"})
        self.assertEqual(len(self.chrome.activated), 1)
        self.assertLessEqual(
            set(self.chrome.commands),
            {
                "Target.createTarget",
                "Target.attachToTarget",
                "Target.getTargetInfo",
                "Page.navigate",
                "Runtime.evaluate",
                "Target.activateTarget",
                "Target.detachFromTarget",
            },
        )

    def test_page_cannot_claim_another_address(self):
        self.web.works[DOI] = work()
        self.web.html("https://doi.org/" + DOI, "<title>x</title>")
        self.chrome.lie = f"https://dl.acm.org/doi/{DOI}"
        self.expect(
            self.fetch(), provider="generic", landing_url="https://doi.org/" + DOI
        )

    def test_lost_browser(self):
        self.web.works[DOI] = work()
        self.web.html("https://doi.org/" + DOI, "<title>x</title>")
        for command in ("Target.createTarget", "Page.navigate", "Runtime.evaluate"):
            with self.subTest(command):
                self.chrome.break_after = command
                result = self.fetch()
                self.expect(result, status="failed", ingested=False)
                self.assertIn("DevTools connection", result["reason"])

    def test_no_browser_or_foreign_socket(self):
        self.web.works[DOI] = work()
        for url in ("ws://10.0.0.5:9222/devtools/x", "wss://127.0.0.1/x", "junk"):
            self.chrome.socket_url = url
            result = self.fetch()
            self.expect(result, status="failed")
            self.assertIn("paperbridge browser start", result["reason"])
        with socket.socket() as unused:
            unused.bind(("127.0.0.1", 0))
            url = f"http://127.0.0.1:{unused.getsockname()[1]}"
            with self.serve() as server:
                result = server.call("fetch_paper", doi=DOI, cdp_url=url)
        self.assertIn("No Chrome DevTools endpoint answered", result["reason"])

    def test_arguments_and_opt_in(self):
        with self.serve() as server:
            for url in (
                "http://10.0.0.5:9222",
                "https://127.0.0.1:1",
                "http://127.0.0.1.evil.test:1",
                "http://2130706434.evil.test:1",
                "http://u:p@127.0.0.1:1",
                "",
            ):
                result = server.call("fetch_paper", doi=DOI, cdp_url=url)
                self.assertEqual(result["error"], -32602, url)
            dead = "http://127.0.0.1:1"
            result = server.call("fetch_paper", doi="nope", cdp_url=dead)
            self.expect(result, status="failed", doi="nope")
            self.assertIn("not a DOI", result["reason"])
            result = server.call("fetch_paper", doi="é🐟" * 100, cdp_url=dead)
            self.expect(result, status="failed", doi="é🐟" * 42 + "é")
            result = server.call("fetch_paper", doi="10.5555/none", cdp_url=dead)
            self.expect(result, status="failed", reason="DOI not found in Crossref")
        for name, code in (
            ("PAPERBRIDGE_ALLOW_BROWSER", "browser_disabled"),
            ("PAPERBRIDGE_ALLOW_PROVIDERS", "provider_disabled"),
        ):
            self.env[name] = "0"
            self.expect(self.fetch(), error=code)
            self.env[name] = "1"
        self.assertEqual(self.chrome.commands, [])

    def test_a_tab_that_cannot_be_attached_is_closed(self):
        self.web.works[DOI] = work()
        self.chrome.refuse = "Target.attachToTarget"
        self.expect(self.fetch(), status="failed")
        self.assertIn("Target.createTarget", self.chrome.commands)
        self.closed()

    def test_stopping_while_a_tab_opens_closes_it(self):
        self.web.works[DOI] = work()
        self.chrome.slow = "Target.createTarget"
        for cancel in (False, True):
            with self.subTest(cancel=cancel), self.serve() as server:
                self.chrome.commands.clear()
                # Enough to reach the browser on a busy machine, and less than its 3 s.
                limit = 60000 if cancel else 2000
                call = server.start(
                    "fetch_paper", doi=DOI, cdp_url=self.chrome.url, timeout_ms=limit
                )
                started = time.monotonic()
                while "Target.closeTarget" not in self.chrome.commands:
                    self.assertLess(
                        time.monotonic() - started, 10, self.chrome.commands
                    )
                    if cancel and "Target.createTarget" in self.chrome.commands:
                        params = {"requestId": call}
                        server.send(
                            {"method": "notifications/cancelled", "params": params}
                        )
                        cancel = False
                    time.sleep(0.02)
                time.sleep(0.1)
                self.closed()
                self.assertNotIn("Page.navigate", self.chrome.commands)

    def test_damaged_corpus_stops_before_the_browser(self):
        (self.home / "corpus").mkdir()
        (self.home / "corpus/corpus.json").write_text("junk")
        self.expect(self.fetch(), error="invalid_corpus")
        self.assertEqual(self.chrome.commands, [])

    def test_no_extractor_keeps_the_pdf(self):
        self.env["PAPERBRIDGE_PDFTOTEXT"] = "/missing"
        self.web.works[DOI] = work()
        self.web.pdf("https://doi.org/" + DOI, PDF)
        result = self.fetch()
        self.expect(
            result, status="ok", rule="direct_pdf", ingested=True, extractor="none"
        )
        self.assertIn("without full text", result["reason"])
        self.assertEqual(len(self.papers()), 1)


@unittest.skipUnless(fixture.test_browser(), "set PAPERBRIDGE_TEST_CHROME")
class RealBrowser(Scenarios, unittest.TestCase):
    def browser(self):
        return fixture.real_chrome(self.web, fixture.test_browser())


def main():
    """Each scenario has its own server, browser and home, so several can run at once."""
    loader, names = unittest.defaultTestLoader, sys.argv[1:]
    module = sys.modules["__main__"]
    suite = loader.loadTestsFromNames(names, module) if names else None
    stack, cases = [suite or loader.loadTestsFromModule(module)], []
    while stack:
        item = stack.pop()
        stack.extend(item) if isinstance(item, unittest.TestSuite) else cases.append(
            item
        )

    def run(case):
        result = unittest.TestResult()
        case.run(result)
        return result

    # A real browser is heavy; a fake one mostly waits.
    with ThreadPoolExecutor(3 if fixture.test_browser() else 8) as pool:
        results = list(pool.map(run, cases))
    bad = [entry for result in results for entry in result.failures + result.errors]
    for case, text in bad:
        print(f"{case}\n{text}", file=sys.stderr)
    skipped = sum(len(result.skipped) for result in results)
    print(
        f"Ran {len(cases)} tests, {len(bad)} failed, {skipped} skipped", file=sys.stderr
    )
    sys.exit(bool(bad))


if __name__ == "__main__":
    main()
