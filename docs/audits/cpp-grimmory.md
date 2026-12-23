# Grimmory OPDS contract

[Grimmory's OPDS guide](https://grimmory.org/docs/integration/opds/) documents
separate OPDS users, HTTP Basic authentication, `/api/v1/opds/catalog?q=...`
and one-based `page` with `size` up to 100. The [catalog API](https://grimmory.org/api/operations/getcatalog/)
specifies an Atom acquisition feed. The [OPDS operations](https://grimmory.org/api/operations/tags/opds/)
list downloads and covers, but not a single-book metadata lookup. Do not
substitute the main account API or follow acquisition links for metadata.

| Seam | Candidate contract |
| --- | --- |
| Lifetime | One explicit Grimmory search owns bounded HTTP responses and XML trees. Return owned title, authors and source-scoped IDs. |
| Ownership | No writes by default. A configured private snapshot directory opts into retaining selected metadata. Never store feed XML, links, queries or credentials. |
| Dependencies | Only explicit source lists containing `grimmory` enable remote search. Reject `--cache only` on those routes. No automatic fallback. |
| Callbacks | Bound transfer time and bytes. No redirects or traversal of untrusted feed links. Send credentials only to the configured HTTPS origin, allowing HTTP only on numeric loopback for local use. |
| Accounting | Map zero-based offsets to bounded one-based pages. Honor next-page signals without requesting arbitrary URLs. Distinguish empty success, bad auth and invalid feeds. |

## Configure the C++ candidate

Enable OPDS in Grimmory and create a dedicated OPDS user. Put the catalog
root in the TOML file selected by `PAPERBRIDGE_CONFIG` or the [default config
path](cpp-core.md#local-policy). Do not append `/catalog` or include credentials.

```toml
grimmory_opds_url = "https://books.example.org/api/v1/opds"
# Optional: retain metadata for offline opening. Use a private absolute path.
# grimmory_snapshot_dir = "/absolute/private/path/grimmory"
```

Supply `PAPERBRIDGE_GRIMMORY_USERNAME` and `PAPERBRIDGE_GRIMMORY_PASSWORD`
through the process environment, not command arguments. Use the OPDS account,
not the main Grimmory login.

```sh
pb=target/cpp-release/paperbridge-cpp
"$pb" --json papers search 'river ecology' --sources grimmory --limit 10
```

Repeat the query with the same `--limit` and `--offset N` using `next_offset`
when present. The client requests one page at a time. `total_count` is null
because the client does not establish a catalog-wide count. Omit `--sources` to stay local. The catalog request has a six-second timeout and
2 MiB response cap. It does not follow redirects or use environment proxies.

## Mixed search

```sh
"$pb" --json papers search 'river ecology' --sources paperseed,grimmory \
  --per-source 25 --limit 50
```

Both source orders use the same fixed prefix (default 10, maximum 50 per
source). Each request starts at rank one. Keep `--per-source` fixed when
using `next_offset`. The count covers the merged window, not the catalogs.
Changes upstream or a failed source can change subsequent pages.

`src/app/research.cpp` sums `1 / (60 + rank)` once per source, then breaks
score ties by local availability and hit ID. Local IDs take precedence for
opening. `provenance` retains provider ranks, IDs, access and download IDs.
Repeated provider IDs and shared normalized DOIs merge. Grimmory DOI matching
requires `dc:identifier` in the Dublin Core elements namespace. Titles alone
never merge. The live EPUB had no DOI; overlap tests use synthetic feeds.

Inspect `diagnostics.sources_failed` even on success. If both sources fail,
the command exits 1 with `sources_failed`. Requests run sequentially. CLI `--timeout-ms` and MCP `timeout_ms` set one
monotonic search budget (1–60000 ms, default 6000). Unlike the Rust per-source
timeout, the catalog receives only the time left after local search. A stalled
catalog returns `timeout` or a partial page with a failed source. Local work
checks the deadline cooperatively; blocking filesystem operations can overrun
it. Downloads retain their separate 30-second timeout.

### Optional title reranking

The default binary neither links nor runs Simeon. Its GPLv3 library links
only into a separate local filter. Do not distribute that executable as MIT.
From a configured build environment, with the normal dependencies available:

```sh
gh repo clone trvon/simeon target/simeon
git -C target/simeon checkout --detach 2a27915e0dc875aee309b7b30b82bc74acac515b
meson setup target/simeon-build target/simeon --buildtype=release \
  -Denable_tests=false -Denable_benchmarks=false
meson compile -C target/simeon-build
meson setup target/cpp-rank --buildtype=release -Dsimeon_title=true
meson compile -C target/cpp-rank simeon-title
rank=target/cpp-rank/tools/simeon-title/simeon-title
"$pb" --json papers search river --sources paperseed,grimmory \
  --per-source 25 --limit 50 | "$rank"
python3 -B scripts/dev/benchmark_federation.py "$rank"
```

The filter accepts a complete merged window, not a page. It scores titles
with BM25 and keeps fusion order on ties. Six alternating Release pairs on
macOS arm64 took median 19.01 ms for search and 25.85 ms with the filter.
These three-work loopback timings include process startup and Python JSON
handling. The filter changed the top result without changing membership.
This checks the integration, not relevance quality or production throughput.

## Offline metadata

`grimmory_opds_url` (OPDS root) and `grimmory_snapshot_dir`
are separate settings. Only the latter enables snapshots. Each `grimmory:` ID
is a digest of the catalog root, OPDS username and Atom entry ID. Only saved
hits advertise `open_paper`. To reopen one, use its complete `hit_id`:

```sh
"$pb" --json papers open --hit-id "$HIT_ID" --want metadata
```

Opening reads local title and author metadata without contacting the server.
A snapshot can outlive server access. Protect the directory, use a separate
one per account and remove snapshots when no longer needed.

## Explicit download

For Atom IDs of the form `urn:booklore:book:N`, search returns
`grimmory_book_id` (a decimal string) or displays `book:N`. Use the number
with the same configured server and account, not the hashed snapshot ID:

```sh
"$pb" --json papers download --grimmory-book-id 1 --output ./river.epub
```

The client constructs the [book endpoint](https://grimmory.org/api/operations/downloadbook_1/)
under the configured OPDS root. It ignores feed URLs and server filenames.
The GET has a 30-second timeout, no redirects and no proxy. The response
must be nonempty and labeled octet-stream, PDF or EPUB. The client buffers
up to 64 MiB in memory. Use `--max-bytes` to lower that limit. MIME labels
do not verify file contents.

Use an existing private directory that supports hard links. The client
writes a private temporary file there, links it to the requested name
only after a complete write and close, then removes the temporary name.
Existing destinations, including symlinks, are not replaced. A crash can
leave a private `.paperbridge-*` file. Search and open do not fetch books.

## Verification

The initial four loopback checks failed at source validation (exit 105).
The initial eight passing cases cover query encoding and pagination, offline metadata,
local-only defaults, account-scoped identity, HTTPS policy, redirects,
empty feeds, and authentication and parsing errors. No live instance was used.

```sh
meson test -C target/cpp-debug --print-errorlogs
meson test -C target/cpp-release --print-errorlogs
python3 scripts/dev/check_rewrite.py --cli target/release/paperbridge --candidate target/cpp-release/paperbridge-cpp
python3 -B scripts/dev/compare_open.py --search target/release/paperbridge target/cpp-release/paperbridge-cpp
```

Both builds passed 23 Python and seven Catch2 cases on macOS arm64. Room
checked seven translation units. The cold-start checks, five paired local
search/read comparisons and isolated full-text index replay passed. These
are local regressions, not remote performance measurements.

Two additional download tests failed before implementation (CLI exit 106).
All ten OPDS cases now pass, including no-clobber, byte limits, redirects,
invalid IDs and authentication errors. The [Grimmory 3.7.0 fixture](../../tests/grimmory/README.md)
returned one matching entry and zero for the negative query. The Release
candidate downloaded 1,546 bytes as application/octet-stream. SHA-256 matched
the original synthetic EPUB. Multi-page behavior remains fixture-only;
download does not import or extract text.
