"""Library changes against a disposable loopback library only."""

import importlib
import json
import subprocess
import sys
import tempfile
import unittest
from contextlib import contextmanager
from copy import deepcopy
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/dev"))
ref = importlib.import_module("reference_contract")
fixture = importlib.import_module("write_fixture")
BINARY = ROOT / "target/cpp-debug/paperbridge-cpp"
if __name__ == "__main__" and len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    BINARY = Path(sys.argv.pop(1)).resolve()

ARTICLE = {"item_type": "journalArticle", "title": "T"}


class Writes(unittest.TestCase):
    @contextmanager
    def session(self, **extra):
        with fixture.writable_library() as api, tempfile.TemporaryDirectory() as d:
            home = Path(d)
            env = ref.sandbox(home)
            env.update(
                PAPERBRIDGE_ALLOW_ZOTERO="1",
                PAPERBRIDGE_ALLOW_WRITES="1",
                PAPERBRIDGE_LOOPBACK_FIXTURE_KEY="fixture",
                PAPERBRIDGE_CLOUD_API_BASE=api.base,
                PAPERBRIDGE_LOCAL_API_BASE=api.base + "/api",
            )
            env.update(extra)
            env = {k: v for k, v in env.items() if v is not None}
            with ref.server(BINARY, "full", home, env) as rpc:
                rpc(
                    "initialize",
                    protocolVersion="2025-06-18",
                    capabilities={},
                    clientInfo={"name": "test", "version": "1"},
                )
                rpc("notifications/initialized")

                def call(name, /, **args):
                    reply = rpc("tools/call", name=name, arguments=args)
                    if "error" in reply:
                        self.assertEqual(reply["error"]["code"], -32602)
                        return reply["error"]["message"]
                    return reply["result"]["structuredContent"]

                yield api, call

    def test_opt_in(self):
        key = {"key": "ABCD2345", "version": 7}
        for extra, code in (
            ({"PAPERBRIDGE_ALLOW_WRITES": None}, "writes_disabled"),
            ({"PAPERBRIDGE_ALLOW_WRITES": "true"}, "writes_disabled"),
            ({"PAPERBRIDGE_ALLOW_ZOTERO": "0"}, "library_disabled"),
            (
                {
                    "PAPERBRIDGE_BACKEND_MODE": "hybrid",
                    "PAPERBRIDGE_LOOPBACK_FIXTURE_KEY": None,
                },
                "library_disabled",
            ),
            ({"PAPERBRIDGE_BACKEND_MODE": "local"}, None),
        ):
            with self.subTest(extra=extra), self.session(**extra) as (api, call):
                self.assertFalse(call("backend_info")["write_basic"])
                for name, args in (
                    ("create_item", {"item": ARTICLE}),
                    ("delete_item", {"item": key}),
                    ("create_collection", {"name": "N"}),
                ):
                    out = call(name, **args)
                    if code:
                        self.assertEqual(out["error"], code)
                    else:
                        self.assertIn(f"'{name}' is not available", out)
                self.assertFalse(api.writes)
        with self.session() as (_, call):
            self.assertTrue(call("backend_info")["write_basic"])

    def test_hybrid_reads_here_and_changes_the_cloud(self):
        with self.session(PAPERBRIDGE_BACKEND_MODE="hybrid") as (api, call):
            info = call("backend_info")
            self.assertEqual((info["mode"], info["write_basic"]), ("hybrid", True))
            item = call("get_item", key="ABCD2345")
            here = {(path.startswith("/api/"), key) for _, path, key in api.calls}
            self.assertEqual(here, {(True, False)})
            api.calls.clear()
            change = {"key": item["key"], "version": 7, "title": "New"}
            self.assertEqual(call("update_item", item=change)["title"], "New")
            self.assertEqual(len(api.writes), 1)
            there = {(path.startswith("/api/"), key) for _, path, key in api.calls}
            self.assertEqual(there, {(False, True)})
            stale = call("update_item", item=change)
            self.assertEqual(stale["error"], "version_conflict")
            self.assertIn("Let Zotero sync", stale["reason"])
            call("get_item", key="ABCD2345")
            self.assertTrue(api.calls[-1][1].startswith("/api/"))

    def test_command_line(self):
        with fixture.writable_library() as api, tempfile.TemporaryDirectory() as d:
            env = ref.sandbox(Path(d)) | {
                "PAPERBRIDGE_ALLOW_ZOTERO": "1",
                "PAPERBRIDGE_ALLOW_WRITES": "1",
                "PAPERBRIDGE_LOOPBACK_FIXTURE_KEY": "fixture",
                "PAPERBRIDGE_CLOUD_API_BASE": api.base,
            }

            def cli(*args, code=0, stdin=""):
                out = subprocess.run(
                    [BINARY, *args, "--json"],
                    check=False,
                    env=env,
                    cwd=d,
                    input=stdin,
                    capture_output=True,
                    text=True,
                    timeout=30,
                )
                self.assertEqual(out.returncode, code, out.stderr)
                return json.loads(out.stderr if code else out.stdout)

            made = cli("item", "create", "--type", "journalArticle", "--title", "T")
            self.assertEqual(made["key"], "NEWK2345")
            # The version is read first, and only the given field is sent.
            self.assertEqual(
                cli("item", "update", "ABCD2345", "--title", "New")["extra"], "keep"
            )
            self.assertEqual(api.writes[-1][0], "PATCH")
            self.assertEqual(api.writes[-1][2], {"title": "New"})
            payload = json.dumps({"key": "ABCD2345", "title": "File", "date": "2020"})
            cli("item", "update", "--file", "-", "--title", "Option", stdin=payload)
            self.assertEqual(api.writes[-1][2], {"title": "Option", "date": "2020"})
            self.assertEqual(cli("collection", "create", "Rivers")["name"], "Rivers")
            sent = len(api.writes)
            for args, text in (
                (("item", "create", "--title", "T"), "--type"),
                (("item", "update", "--title", "T"), "KEY"),
                (("item", "delete", "ABCD2345"), "papers open"),
                (("collection", "create"), "NAME"),
                (("collection", "delete", "COLL2345"), "library collections"),
            ):
                with self.subTest(args):
                    self.assertIn(text, cli(*args, code=1)["reason"])
            self.assertEqual(len(api.writes), sent)
            stale = cli("item", "delete", "ABCD2345", "--version", "3", code=1)
            self.assertEqual(stale["error"], "version_conflict")
            self.assertEqual(stale["try"][0], "paperbridge papers open KEY")

    def test_create(self):
        item = {
            **ARTICLE,
            "doi": "10.1234/new",
            "creators": [
                {"creator_type": "author", "first_name": "F", "last_name": "L"},
                {"creator_type": "editor", "name": "Group"},
            ],
            "tags": [{"tag": "a"}, {"tag": "b", "type": 1}],
            "collections": ["COLL2345"],
            "url": None,
        }
        with self.session() as (api, call):
            out = call("create_item", item=item)
            self.assertEqual((out["key"], out["version"]), ("NEWK2345", 8))
            self.assertEqual(out["creators"], ["F L", "Group"])
            ((method, path, body, headers),) = api.writes
            self.assertEqual((method, path), ("POST", "/users/123/items"))
            # Absent fields are not sent as empty strings.
            self.assertEqual(
                body,
                [
                    {
                        "itemType": "journalArticle",
                        "title": "T",
                        "DOI": "10.1234/new",
                        "creators": [
                            {
                                "creatorType": "author",
                                "firstName": "F",
                                "lastName": "L",
                            },
                            {"creatorType": "editor", "name": "Group"},
                        ],
                        "tags": [{"tag": "a"}, {"tag": "b", "type": 1}],
                        "collections": ["COLL2345"],
                    }
                ],
            )
            self.assertRegex(headers["Zotero-Write-Token"], "^[0-9a-f]{32}$")
            self.assertIsNone(headers["If-Unmodified-Since-Version"])
            out = call("create_collection", name="New", parent_collection="COLL2345")
            self.assertEqual(
                out,
                {
                    "key": "NEWK2345",
                    "version": 9,
                    "name": "New",
                    "parent_collection": "COLL2345",
                },
            )
            tokens = {w[3]["Zotero-Write-Token"] for w in api.writes}
            self.assertEqual(len(tokens), 2)

    def test_update_item_keeps_other_fields(self):
        with self.session() as (api, call):
            # A page cached before the change must not be returned after it.
            self.assertEqual(call("get_item", key="ABCD2345")["title"], "River ecology")
            change = {"key": "ABCD2345", "version": 7, "title": "New", "tags": []}
            out = call("update_item", item=change)
            self.assertEqual((out["title"], out["version"]), ("New", 8))
            self.assertEqual(api.writes[0][0], "PATCH")
            self.assertEqual(api.writes[0][2], {"title": "New", "tags": []})
            self.assertEqual(
                api.store["items/ABCD2345"],
                {**fixture.ITEM, "title": "New", "tags": [], "version": 8},
            )
            again = call("update_item", item=change)
            self.assertEqual(again["error"], "version_conflict")
            self.assertFalse(again["retryable"])
            self.assertEqual(api.store["items/ABCD2345"]["version"], 8)

    def test_update_collection_keeps_other_fields(self):
        with self.session() as (api, call):
            out = call(
                "update_collection",
                collection={"key": "SUBC2345", "version": 7, "name": "Trees"},
            )
            self.assertEqual(out["parent_collection"], "COLL2345")
            self.assertEqual(
                api.store["collections/SUBC2345"],
                {**fixture.COLLECTION, "name": "Trees", "version": 8},
            )
            out = call(
                "update_collection",
                collection={"key": "SUBC2345", "version": 7, "name": "Old"},
            )
            self.assertEqual(out["error"], "version_conflict")
            self.assertEqual(len(api.writes), 1)
            out = call(
                "update_collection",
                collection={"key": "SUBC2345", "version": 8, "clear_parent": True},
            )
            self.assertNotIn("parent_collection", out)
            self.assertIs(api.store["collections/SUBC2345"]["parentCollection"], False)

    def test_delete(self):
        with self.session() as (api, call):
            for name, field, key in (
                ("delete_item", "item", "ABCD2345"),
                ("delete_collection", "collection", "SUBC2345"),
            ):
                stale = call(name, **{field: {"key": key, "version": 3}})
                self.assertEqual(stale["error"], "version_conflict")
                out = call(name, **{field: {"key": key, "version": 7}})
                self.assertEqual(out, {"deleted": True})
                gone = call(name, **{field: {"key": key, "version": 7}})
                self.assertEqual(gone["error"], "not_found")
            self.assertFalse(api.store)

    def test_rejected_before_dispatch(self):
        key = {"key": "ABCD2345", "version": 7}
        cases = [
            ("create_item", {"item": {"item_type": "book", "parent_item": "../x"}}),
            ("create_item", {"item": {**ARTICLE, "collections": ["bad"]}}),
            ("create_item", {"item": {**ARTICLE, "title": " "}}),
            ("create_item", {"item": {}}),
            ("update_item", {"item": {"key": "ABCD2345", "title": "New"}}),
            ("update_item", {"item": key}),
            ("update_item", {"item": {**key, "clear_parent": False}}),
            ("update_item", {"item": {**key, "isbn": "123"}}),
            ("update_item", {"item": {**key, "version": -1, "title": "New"}}),
            ("delete_item", {"item": {"key": "ABCD2345"}}),
            ("delete_item", {"item": {"key": "../collections/SUBC2345", "version": 7}}),
            ("delete_item", {"item": {"key": "?itemKey=ABCD2345", "version": 7}}),
            ("create_collection", {"name": "N", "parent_collection": "bad"}),
            ("update_collection", {"collection": {**key, "name": " "}}),
            ("delete_collection", {"collection": {"key": "abcd2345", "version": 7}}),
        ]
        with self.session() as (api, call):
            before = deepcopy(api.store)
            for name, args in cases:
                with self.subTest(name=name, args=args):
                    out = call(name, **args)
                    self.assertIsInstance(out, str)
                    self.assertNotIn("../", out)
                    self.assertNotIn("itemKey", out)
            self.assertFalse(api.writes)
            self.assertEqual(api.store, before)

    def test_refusals(self):
        private = {"private": "upstream detail"}
        failed = {"successful": {}, "success": {}, "unchanged": {}}
        failed["failed"] = {"0": {"code": 400, "message": "private upstream"}}
        for status, reply, code in (
            (400, private, "write_rejected"),
            (403, private, "access_denied"),
            (409, private, "library_locked"),
            (413, private, "write_rejected"),
            (200, failed, "write_rejected"),
        ):
            with self.subTest(status=status), self.session() as (api, call):
                api.replies.append((status, reply, {}, False))
                out = call("create_item", item=ARTICLE)
                self.assertEqual(out["error"], code)
                self.assertFalse(out["retryable"])
                self.assertNotIn("private", json.dumps(out))
                self.assertEqual(len(api.writes), 1)

    def test_uncertain_outcomes_are_not_retryable(self):
        """The change was saved, but the reply was lost or unusable."""
        for status, reply in ((500, {}), (503, {}), (200, {}), (200, []), (302, {})):
            with self.subTest(status=status), self.session() as (api, call):
                api.replies.append((status, reply, {}, True))
                out = call("create_item", item=ARTICLE)
                self.assertEqual(out["error"], "write_unknown")
                self.assertFalse(out["retryable"])
                self.assertEqual(len(api.writes), 1)
        with self.session() as (api, call):
            api.stall = True
            out = call("create_item", item=ARTICLE, timeout_ms=1000)
            self.assertEqual((out["error"], out["retryable"]), ("write_unknown", False))
            self.assertIn("items/NEWK2345", api.store)
            self.assertEqual(len(api.writes), 1)
        with self.session() as (api, call):
            api.unreadable = True
            change = {"key": "ABCD2345", "version": 7, "title": "New"}
            out = call("update_item", item=change)
            self.assertEqual((out["error"], out["retryable"]), ("write_saved", False))
            self.assertEqual(api.store["items/ABCD2345"]["title"], "New")

    def test_unsent_changes_are_retryable_or_unavailable(self):
        with self.session(PAPERBRIDGE_CLOUD_API_BASE="http://127.0.0.1:1") as (_, call):
            out = call("create_item", item=ARTICLE)
            self.assertEqual(out["error"], "library_unavailable")
        with self.session() as (api, call):
            api.replies.append((429, {}, {"Retry-After": "30"}, False))
            out = call("create_item", item=ARTICLE)
            self.assertEqual((out["error"], out["retryable"]), ("rate_limited", True))
            # The next change waits for the server, so it is never sent.
            out = call("create_item", item=ARTICLE, timeout_ms=200)
            self.assertEqual((out["error"], out["retryable"]), ("timeout", True))
            self.assertEqual(len(api.writes), 1)

    def test_validate(self):
        with self.session(PAPERBRIDGE_ALLOW_ZOTERO="0") as (api, call):
            self.assertEqual(
                call("validate_item", item=ARTICLE), {"valid": True, "issues": []}
            )
            bad = {
                "item_type": "journalArticle",
                "doi": "bad",
                "isbn": "123",
                "creators": [{"creator_type": "author"}],
                "collections": ["secret"],
            }
            out = call("validate_item", item=bad)
            self.assertFalse(out["valid"])
            self.assertEqual(
                [(i["field"], i["level"]) for i in out["issues"]],
                [
                    ("title", "Error"),
                    ("creators[0]", "Error"),
                    ("doi", "Warning"),
                    ("isbn", "Warning"),
                    ("collections[0]", "Error"),
                ],
            )
            self.assertNotIn("secret", json.dumps(out))
            # Online checks need the provider opt-in and never block a payload.
            out = call(
                "validate_item", item={**ARTICLE, "doi": "10.1234/x"}, online=True
            )
            self.assertTrue(out["valid"])
            self.assertIn("allow_providers", out["issues"][0]["message"])
            self.assertFalse(api.writes)


if __name__ == "__main__":
    unittest.main()
