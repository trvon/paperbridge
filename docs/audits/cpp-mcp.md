# C++ stdio MCP subset

Run the candidate, not the installed Rust server:

```sh
target/cpp-release/paperbridge-cpp serve --profile core --corpus DIR
```

The default profile exposes `search_papers`, `open_paper`, `backend_info`,
`search_items`, `query_paper` and `resolve_doi`. Use
`serve --profile full` to add `list_collections`, `get_item`,
`get_item_fulltext`, `get_pdf_text`, `get_paper_structure`,
`prepare_paper_for_skill`, `get_citations`, `resolve_source_access`,
`prepare_vox_text`, `prepare_item_for_vox`,
`prepare_search_result_for_vox`, `validate_item` and the six
[library change](#library-changes-full-only) tools. Neither profile has Rust tool parity. Check `tools/list` for available operations.
Both profiles serve `paperbridge_skill` from the embedded `docs/skill.md`.
That guide also describes Rust operations not yet available in C++.
`--corpus` is optional. The server resolves its local corpus at startup;
tool arguments cannot change it. No Zotero account is required.

Use newline-delimited JSON-RPC 2.0 over stdin/stdout. Initialize with MCP
`2025-06-18`, send `notifications/initialized`, then use `tools/list` and
`tools/call`. Example call parameters:

```json
{"name":"search_papers","arguments":{"query":"ecology","cache":"only","limit":1}}
```

```json
{"name":"open_paper","arguments":{"hit_id":"paperseed:64cb51ec4e8d","want":["fulltext"],"max_chars":4}}
```

For local search, `q` aliases `query`; `query` takes precedence. Use
`limit_per_source` for the candidate window.
Unscoped `cache: "only"` reports the unavailable research cache under
`sources_skipped`. Specify `sources: ["paperseed"]` to request only Paperseed.

Use a returned `hit_id` or one `paper_id`. The default view is metadata.
The built-in reader reads a Paperseed PDF without usable cached text
([install](cpp-install.md#pdf-text)). `PAPERBRIDGE_PDFTOTEXT` selects a
trusted Poppler `pdftotext` by absolute path instead. Extraction runs only for text-dependent views, without a shell.
The server derives `files/HH/HASH.pdf` under the corpus, rejects symlinks
in that relative path and verifies BLAKE3 against the manifest. It never
uses the stored absolute path. Cached text takes precedence.

The PDF limit is 64 MiB; extractor output is limited to 4 MiB of UTF-8.
`open_paper.timeout_ms` bounds extraction including queue time (default
6000, range 1–60000). Cancellation or timeout terminates the helper group
and reaps the child. File reads are cooperative, not preemptible. The
helper runs with user permissions, not in a sandbox. No OCR or persistent
text cache is created. Reopening a PDF can repeat extraction.

For cached text, request `want: ["structure"]` for an outline. The heuristic
recognizes common English section headings, including numbered headings.
Unsectioned text becomes Body. Outlines show at most 80 Unicode scalars
per section within the shared structure budget. The extractor accepts up
to 256 sections. References remain section text; it does not extract
individual citations or figures.

Select from the complete structure before clipping:

```json
{"name":"open_paper","arguments":{"hit_id":"paperseed:64cb51ec4e8d","want":["structure"],"selector":"sections[0].text","max_chars":4}}
```

Pass `structure_page.next_offset` unchanged for string selections.
Object, array and numeric selections do not accept nonzero offsets.
Inspect `available_selectors` and `omitted_fields` on the structure page
for examples. Selectors are limited to 128 bytes. Supported roots are
`metadata` (title and optional DOI), `sections` (zero-based index, then
heading, id, kind, level or text), `source.kind`, `item_key` and
`attachment_key`.

For cached Paperseed and research text, request `want: ["toc"]` to list
numbered headings. Pass a positive `chapter` with `want: ["chapter"]`,
`["fulltext"]` or `["chunks"]`. The slice includes the heading and ends
before the next heading. Offsets are UTF-8 bytes relative to this slice.
A missing outline returns `toc_status: "failed"`. The parser accepts
English Chapter headings up to 512 bytes and rejects duplicate numbers
or more than 256 headings rather than silently choosing a slice.

For `want: ["chunks"]`, continue from `chunks_page.next_offset` until
null. `max_chars` bounds the raw text page and `max_chars_per_chunk`
bounds normalized chunks (1–32000 scalars, default 1200). Chunks do
not invoke Vox. Request `fulltext` too for the original whitespace.

For a Paperseed hit, `want: ["metadata", "fulltext"]` budgets each view
independently. Metadata reports scalar counts and clipped fields under
`metadata_page`. Identity fields do not consume that budget. The stored
path describes the manifest entry and is never used to load text.
For text, pass `fulltext.next_offset` unchanged as `offset` to continue.
The offset counts UTF-8 bytes; `max_chars` counts Unicode scalar values.
MCP offsets past the end return an empty page at EOF. A mid-scalar offset
returns `-32602`. Use the previous page's `next_offset`. A missing ID
requires a new search. These errors and invalid views include an executable
`backend_info` recovery action. This reports capabilities, not a retry.
Unknown view names outside the short ASCII name format are redacted.
The server returns the same object in `structuredContent` and JSON text.
Null optional arguments count as omitted. Invalid arguments produce `-32602`; execution failures set `isError`.
Tool argument errors and single-operation failures carry `error`, `reason`,
`retryable`, `try` and `recovery`. All-source search failures
(`sources_failed`) report diagnostics without `try` or `recovery`.
`retryable` is true for `timeout`, `rate_limited` and `provider_unavailable`.

## Exact cache identities

`open_paper` accepts one of `doi`, `arxiv_id`, `isbn`, `url`, `paper_id`,
`hit_id` or a Zotero key selection. External hit prefixes are `doi:`,
`arxiv:`, `isbn:` and `url:`. A `zotero:` hit requires library access.
PMID-only results are discovery-only.

The server compares normalized DOIs, versionless arXiv IDs, checksum-valid
ISBN-13s and HTTP(S) source URLs. URL comparison drops fragments and
default ports and preserves path and query case. Credentials are rejected.
An exact cache match takes precedence over provider access. The server
prefers records declaring text, then PDFs, then metadata, breaking ties
by paper ID. With no match offline, `metadata_status: "identifier_only"`
identifies an unverified identifier, not a retrieved citation.

## Request accounting

`backend_info.request_router` reports process totals. Reading the snapshot
does not send a request. Each logical HTTP operation gets a request ID
on its first attempt. Retries retain the ID. HTTP 429 and 503 increment
`rate_limited`. A curl failure, including timeout, increments
`transport_failures`; caller cancellation does not. Both retire the
in-flight attempt. A deadline exhausted before dispatch adds no attempt.

`components` lists totals and maxima by adapter in name order.
`last_event` records the last completed attempt. Its origin excludes the
path, query and credentials. Status 0 means no HTTP status was received.
Timings are integer milliseconds: library cooldown, HTTP permit wait
(`queue_ms`), and curl time to first byte or elapsed time on failure.
Queue time excludes MCP backlog. The router allows eight transfers in
total and four per origin. Waiting consumes the original deadline and
honors cancellation. The serial MCP worker normally reads the snapshot
between calls.

## Library lookup by identifier

With `PAPERBRIDGE_ALLOW_ZOTERO=1`, a cache miss or a record without
the requested text triggers one `/items` search (`qmode=everything`,
limit 50). The configured library receives the normalized identifier,
including the query string for a URL. No request goes to that URL.

The first exact DOI, ISBN, URL or arXiv URL match wins. Search is
bounded: a miss does not rule out later matches or spelling variants
the library did not return. The server checks the item again before
reading its children. A changed identifier returns `identity_changed`.
The lookup and attachment read share one deadline and cancellation token.

## Public identifier fallback

Set `PAPERBRIDGE_ALLOW_PROVIDERS=1` to allow external lookup after
a cache miss and any authorized library lookup. A missing library view
can fall through. Authorization errors and changed identities cannot.
Only the requested identifier goes to the public adapter.

- DOI: Crossref citation and notices, with the same OpenAlex check as
  `resolve_doi`. Notices do not consume the metadata character budget.
- ISBN: exact OpenLibrary edition metadata. No book download.
- arXiv: exact Atom entry, and the text of its PDF.
- URL: recognize DOI, arXiv and OpenLibrary ISBN links without a query
  string. Other URLs remain identifiers. The server never requests them.

For DOI text, OpenAlex must return the same DOI and an arXiv PDF hint.
The Atom entry must confirm the DOI before download. The server builds
`https://arxiv.org/pdf/ID` from the normalized identifier. It does not
follow provider links or redirects. This reads the latest version, not
a pinned revision. PDFs require `application/pdf`, PDF magic and at most
64 MiB. Extraction shares the call deadline. The server stores no copy.
Unsupported content returns `view_unavailable`. Request metadata instead.

## Document tools

Pass a 12-character Paperseed ID without its prefix or an eight-character
Zotero key as `item_key`. Only Zotero accepts an `attachment_key` override.

```json
{"name":"query_paper","arguments":{"item_key":"64cb51ec4e8d","selector":"sections[0].text"}}
```

`query_paper` returns `{"value": ...}` in either profile. Selectors also
include `metadata.abstract`, `metadata.authors[0]` and `metadata.year`
when available. Full mode adds `get_paper_structure` for the tree and
`prepare_paper_for_skill` for a Markdown draft. Review the untrusted
paper text before use. The server does not install or save skills.

These tools reject results exceeding the 32000-scalar structure budget
rather than silently returning snippets. Use `open_paper` with
`want: ["structure"]` for a bounded outline and paged string selectors.

## Optional Zotero reads

`backend_info` reports configured capabilities, not connectivity. It sends
no request. Reads are off unless the server starts with
`PAPERBRIDGE_ALLOW_ZOTERO=1`. Only explicit library reads contact Zotero.
Use `query` (alias `q`), `tag`, `item_type` or `qmode`. Pass
`next_offset` as `offset` (alias `start`). Page size is 1–100, default
10. A full 100-row page may require an extra request to establish EOF.
The default timeout is 6000 ms including queue time.

`search_items` treats null arguments as omitted and blank filters as
unset. `query` takes precedence over `q`, `offset` over `start`. A first
page that exhausts the results reports `count_kind: "exact"` and
`total_count`. Other pages report `unknown` and null. `timeout_ms`
(1–60000) is a C++ extension: Rust rejects it on `search_items`.

- `backend_mode = "local"` or `"hybrid"`: desktop user reads only.
  Default `local_api_base` is `http://127.0.0.1:23119/api`; default
  `user_id` is 0. No cloud key is sent.
- `backend_mode = "cloud"`: set `user_id` or set `library_type = "group"`
  and `group_id`. Use `PAPERBRIDGE_API_KEY` for the official HTTPS endpoint.
  A numeric loopback cloud mock requires a separate
  `PAPERBRIDGE_LOOPBACK_FIXTURE_KEY`; it cannot inherit the cloud key.

In full mode, use `list_collections` with `top_only: true` for roots, or
omit it for all collections. Pass a returned item key from `search_items`
to `get_item`. Use the attachment key, not its parent, for indexed text:

```json
{"name":"get_item_fulltext","arguments":{"attachment_key":"FILE2345","max_chars":8000}}
```

Keys require eight uppercase ASCII letters or digits. Item lookup reads
children in pages of 100 under one deadline and rejects more than 1000
children rather than returning incomplete attachment references. Text
pages count Unicode scalars. Resume at the UTF-8 byte `next_offset`.
`get_item_fulltext` never downloads a file.

Both profiles accept `item_key` or `attachment_key` in `open_paper`.
For text views, an item selects its first PDF attachment. Supplying
both keys checks membership before reading. The full profile also
offers `get_pdf_text` with a required attachment key.

```json
{"name":"open_paper","arguments":{"item_key":"ABCD2345","want":["metadata","fulltext"],"max_chars":8000}}
{"name":"get_pdf_text","arguments":{"attachment_key":"FILE2345","max_chars":8000}}
```

Both operations prefer indexed text. Only a missing (404) or blank
index permits
fallback to the same library's attachment file. Authorization errors
do not trigger fallback. The client accepts PDF or octet-stream replies
with PDF magic, never follows redirects, and never caches file bytes.
Storage redirect workflows and OCR are unsupported. Item lookup,
attachment discovery, text retrieval and extraction share one deadline.

The client disables proxies and caps JSON at 4 MiB and PDFs at 64 MiB.
Neither mode enables uploads. [Changes](#library-changes-full-only) need cloud
mode and a second opt-in.

### Conditional reads and throttling

One serial worker keeps up to four raw responses in memory (FIFO). A
decimal `Last-Modified-Version` enables `If-Modified-Since-Version` for
the same URL, including filters and pagination. Changing library endpoint,
mode or credential clears the pages. Only a matching conditional request
can use a 304. If the server supplies a version it must also match.
The worker applies the current text offset and character limit to the
revalidated body. A failed library operation or in-flight cancellation
discards the pages. There is no stale fallback or disk cache.

Each GET allows at most three attempts. Only 429 and 503 trigger retries.
Waits use the larger of the server delay and the local minimum (100 ms,
200 ms, then 400 ms after exhaustion). The worker honors numeric
`Backoff` even on successful responses and accepts seconds or an HTTP date
in `Retry-After` on 429 and 503. Server delays are capped at 24 hours.
The cooldown applies to subsequent library requests in this process,
including after cancellation or a mode change. If the next attempt cannot
start before the original deadline, the call returns `timeout` without
sending it. Cancelling interrupts the wait. Other tool calls queue behind
a waiting worker; control messages remain available.

## Vox text (full only)

```json
{"name":"prepare_vox_text","arguments":{"text":"Café one. Two.","max_chars_per_chunk":9}}
{"name":"prepare_vox_text","arguments":{"attachment_key":"FILE2345"}}
{"name":"prepare_item_for_vox","arguments":{"item_key":"ABCD2345"}}
{"name":"prepare_search_result_for_vox","arguments":{"q":"River","result_index":0}}
```

`prepare_vox_text` returns `source`, `chunk_count` and `chunks`. `text`
takes precedence over `attachment_key`. The default source is
`manual-text` or `attachment:KEY`; `source_label` replaces it. The default
limit is 1200 Unicode scalars; zero acts as one. The chunker collapses
whitespace, groups sentences and splits oversized words at scalar
boundaries.

`prepare_item_for_vox` accepts a Zotero item key or a cached Paperseed ID.
It uses the first PDF attachment unless `attachment_key` selects another.
The search variant uses the Paperseed cache if it has a result at
`result_index`, otherwise Zotero. `tag`, `item_type` and `qmode` apply to
Zotero only. It never searches external sources; Rust does.

Attachment and item tools chunk the complete document, not one page. A
result over 1 MiB returns `response_too_large`. Zotero reads require
`PAPERBRIDGE_ALLOW_ZOTERO=1`. No tool contacts Vox or writes files. The
core profile rejects these tools even when called by name.

## DOI resolution

Start the server with `PAPERBRIDGE_ALLOW_PROVIDERS=1` to enable
`resolve_doi` in either profile. A call passes the DOI to Crossref and,
unless Crossref lists a retraction, partial retraction, withdrawal or
removal, to OpenAlex. This setting does not enable library access.

```json
{"name":"resolve_doi","arguments":{"doi":"10.1234/river","timeout_ms":6000}}
```

Check `notices_checked` and `notices_failed`. An OpenAlex 404 appears in
neither. `openalex_only_retracted` is an unconfirmed secondary signal.
The secondary request gets at most 2500 ms of the remaining call budget.
OpenAlex receives `openalex_api_key` and `unpaywall_email` if they are set.
With `unpaywall_email`, Unpaywall is asked at the same time for the best
open-access PDF, returned as `oa_pdf_url`. A failure there only leaves it out.
The resolver does not follow publisher links or fetch PDFs.
Rust ignores `timeout_ms` on this tool. C++ validates and applies it.
Other unknown arguments are ignored in both.

## Citations (full only)

```json
{"name":"get_citations","arguments":{"hit_id":"doi:10.1234/river","direction":"cited_by","limit":10}}
```

`direction` is `refs`, `cited_by` or `related`. Lists are stored:
[citation store](cpp-citations.md) has the sources, limits and format.

## Library changes (full only)

```sh
export PAPERBRIDGE_ALLOW_ZOTERO=1
export PAPERBRIDGE_ALLOW_WRITES=1
```

```json
{"name":"update_item","arguments":{"item":{"key":"ABCD2345","version":7,"title":"River ecology"}}}
```

`create_item`, `update_item`, `delete_item` and the matching `_collection`
tools change a cloud library. `backend_info.write_basic` is true only when
both variables are set and `backend_mode` is `cloud` or `hybrid`. `local` is
refused. In `hybrid` mode reads use Zotero on this computer and changes go to
the cloud library, so a `version_conflict` can mean that Zotero has not synced.

- Updates and deletes require `version`. A stale version returns
  `version_conflict` and changes nothing.
- Keys, parents and collections must be eight-character Zotero keys.
- Updates change only the fields given. `null` means absent; `""` or `[]`
  clears a field.
- `clear_parent` wins over a parent given in the same call.
- A change is sent once.

| Error | Saved? | Next step |
| --- | --- | --- |
| `write_unknown` | Maybe | Read the library before trying again. |
| `write_saved` | Yes | Do not repeat. Only the read after it failed. |
| `version_conflict` | No | Read the object and use its new version. |
| `write_rejected`, `access_denied`, `library_locked` | No | Fix the cause. |
| `rate_limited`, `timeout` | No | Retry later. |

`validate_item` saves nothing and needs no library. `online: true` compares
the title with Crossref and requires `PAPERBRIDGE_ALLOW_PROVIDERS=1`. It
does not know Zotero's item types or fields.

## Institutional access (full only)

`resolve_source_access` takes one `doi` or `url` and returns a link through
the configured endpoint. It reads the same `institution_*` settings as Rust,
or `PAPERBRIDGE_INSTITUTION_*`. A DOI goes to the OpenURL resolver first, then the
gateway. A URL uses only the gateway.

With providers enabled, a DOI is also looked up in the library's OpenURL
resolver. `holdings_status` is `available`, `unavailable`, `unparsed` (the
answer was not understood), `error` or `not_checked`. HTML menus, Alma and SFX
answers are read. The mode `fallback` prefers an open-access PDF.

## External bibliographic search

Set `PAPERBRIDGE_ALLOW_PROVIDERS=1` to enable external sources:

```json
{"name":"search_papers","arguments":{"query":"River ecology","sources":["crossref","openalex"],"limit_per_source":20,"limit":5}}
```

Omitting `sources` searches everything enabled: Paperseed, a configured
research snapshot and, with the opt-in, all 13 providers. Sources left out
appear in `diagnostics.sources_skipped`. Naming a provider without the
opt-in fails with `provider_disabled`. Repeated names count once. An empty
list selects nothing.

| `cache` | Effect |
| --- | --- |
| `auto` (default) | Search the selected sources. If Paperseed is not among them, mark external hits already held, matched by DOI. |
| `include` | Add Paperseed to the selected sources. |
| `only` | Search Paperseed, plus research unless `sources` leaves it out. Ignore network sources. |
| `off` | Do not read Paperseed. |

Providers run concurrently under one deadline (default 8000 ms). Crossref and
OpenAlex use direct DOI lookup. Other queries use Crossref
`query.bibliographic` and OpenAlex `search`.

Additional source names: `arxiv`, `dblp`, `openreview`, `hugging_face`.
arXiv identifiers use `id_list`. Quoted titles and capitalized multiword
queries use title search. The candidate groups arXiv versions and
Hugging Face mirrors by versionless ID. DBLP and OpenReview results
prefer DOI identifiers over URLs. Hugging Face returns a provider-defined
list; the candidate caps it locally without requesting additional pages.

Catalog sources: `europe_pmc`, `pubmed`, `openlibrary`. For a numeric
PMID, PubMed requests the summary directly. Topic searches fetch the
ID window first, then request summaries in batches of at most 100 IDs.
OpenLibrary uses direct edition lookup for checksum-valid ISBNs.
ISBN-10 results use ISBN-13 identity. Other queries use book search.
Neither a PMID nor an ISBN by itself enables document opening.

### Hit fields

Compact titles stop at 240 characters and author names at 80, with at most
three authors; `truncation` reports the cut. `detail: "full"` removes these
limits and adds `cache`, `venue`, `url` and identifiers. Match kinds are
`exact_id`, `exact_title`, `phrase`, `tokens` and `weak`. A body-only match
is `weak`.

### Mixed source windows

```json
{"name":"search_papers","arguments":{"query":"River","sources":["paperseed","research","crossref"],"limit_per_source":10,"limit":5}}
```

Mixing local catalogs and providers requires a fixed prefix of 1–200
candidates per source; Grimmory returns at most 50. Grimmory still requires `--allow-grimmory`.
The server ranks each prefix independently and adds `1/(60+rank)`
once per contributing source. Stable identifiers (DOI, arXiv, PMID,
ISBN or hit ID) link rows. Matching titles alone do not. Local IDs
survive merges. Ties favor local hits, then readable research, then
hit ID. Inspect `provenance` for source ranks and access information.

The server pages the merged window, not the upstream catalogs. Use
`next_offset` with the same query, sources and prefix size. A retry
recomputes the window; changes upstream may change the order.
`sources_failed` and `sources_skipped` describe partial results.

### Research from YAMS

`research` runs the user's `yams` (`src/app/yams.cpp`). It needs `yams` on the `PATH` of the
server, which some hosts set to little more than `/usr/bin`. Without it the source is left out
with `yams_not_ready`. Each call has at most 20 seconds and 4 MiB of output.

- Search: `yams search --query=TEXT --json --show-hash --limit N --no-session`. Hits below a
  folder `research/` count if they are a PDF or in a folder `paper-NAME`. All hits of one paper
  become one result with the ID of its best readable part.
- Open: the hash must belong to such a paper. For a folder, `yams list` gives its parts, which
  are joined in the order main, abstract, introduction, design, evaluation, results, related
  work, conclusion, appendix.
- `content_state` is `stale` when `yams cat` cannot read any part.

`test_live_workspace` uses a stand-in `yams`. It is a shell script, so the test is skipped on
Windows. On the real store of one user, 7 searches took 0.1 to 0.2 s and all hits opened.

### Research from an export

`PAPERBRIDGE_RESEARCH_SNAPSHOT` replaces YAMS with a file.
Use a trusted YAMS search export from a dedicated workspace. Each
immediate child directory of the root represents one paper. Example
for an isolated fixture with an absolute root:

```sh
yams search River --path "$root/**" --json --show-hash --limit 200 --no-session |
  python3 scripts/dev/workspace_snapshot.py "$root" "$root/export.json"
PAPERBRIDGE_RESEARCH_SNAPSHOT="$root/export.json" paperbridge-cpp serve
```

The exporter reads matching hashes via `yams cat --hash` within a shared
30-second budget. It creates a new 0600 file, at most 4 MiB. Only export
trusted search results: the path filter is not a hash ownership check.
With an export the server does not run YAMS, and never opens paths from it. Select
`sources: ["research"]` (alias `yams`); the default remains Paperseed.

The first fragment in section order (main first) supplies the title and
`research:<hash>`. Only matching fragments in this export are assembled.
Changing the search window may change the anchor. Unreadable or binary
blobs do not contribute text. A project without readable text is stale.
Re-export to refresh; there is no PDF extraction.

### Provider credentials

Keyed sources require the same opt-in and a source-specific credential.
Set the environment variable or the corresponding lowercase TOML field
without the `PAPERBRIDGE_` prefix. Environment values take precedence.

| Source | Variable | Request |
| --- | --- | --- |
| `semantic_scholar` | `PAPERBRIDGE_SEMANTIC_SCHOLAR_API_KEY` | GET, X-API-Key |
| `core` | `PAPERBRIDGE_CORE_API_KEY` | POST search JSON, Bearer |
| `ads` | `PAPERBRIDGE_ADS_API_TOKEN` | GET, Bearer |
| `scholarapi` | `PAPERBRIDGE_SCHOLARAPI_KEY` | GET, X-API-Key |

Missing or malformed keys appear under `diagnostics.sources_skipped`.
HTTP 401/403 appears under `sources_failed` as `authorization_failed`.
Loopback fixtures use only `PAPERBRIDGE_FIXTURE_*` credentials and
never fall back to production environment or TOML keys.

Keep `limit_per_source` fixed across pages (1–200 for external-only searches, default 10). The
reported total counts deduplicated candidates in that window. Set
`detail: "full"` for venue, URLs, scores and abstracts when available.
`abstract_max_chars` counts Unicode scalars (default 280, 0 uncapped
within response limits). A PDF link does not mean text is cached.
Pass `ids.doi` to `resolve_doi` to check notices. URL-only results
do not yet advertise an open action.

## Remote search

Start with `serve --allow-grimmory` and configure the [OPDS account](cpp-grimmory.md).
The default search still uses Paperseed. To contact Grimmory, specify
`"sources":["grimmory"]` or `"sources":["paperseed","grimmory"]` and omit
`cache`. Use `limit_per_source` only in mixed searches. Check `diagnostics`
for partial failures. Set `timeout_ms` on `search_papers` for a shared search
budget (default 8000, range 1–60000). A catalog timeout preserves completed
local hits in a mixed search. MCP never saves snapshots, downloads books or rebuilds
indexes. Existing CLI snapshots can be opened by ID without network access.

## Tool contract

`src/cli/contract.json` holds the public Rust descriptors. The build
embeds it; `mcp.cpp` declares the differences. After a reference change:

```sh
python3 -B scripts/dev/mcp_contract.py --record target/release/paperbridge
```

The script rejects schemas or annotations that do not match
`tests/fixtures/research-contract.json`. Descriptions are not pinned there.

## Checks and limits

```sh
meson test -C target/cpp-release 'MCP stdio' 'Grimmory OPDS' --print-errorlogs
```

`tests/cpp/mcp.py` drives the real process. Local search matches C++ CLI JSON;
the first full-text page matches the Rust fixture, including the five-byte
continuation after `Café`. All tools are checked against the Rust schema
fingerprints, allowing for `timeout_ms` and `readOnlyHint`. `tests/cpp/grimmory.py` verifies source opt-in,
cache conflicts and absence of snapshot writes. A separate live check with
Grimmory 3.7.0 returned the synthetic EPUB via mixed search without creating
files in the temporary home.

## Cancellation and queueing

One worker executes tool calls in arrival order. The reader handles ping,
tool listing and cancellation without waiting for provider I/O. At most
eight calls, including the running call, can be pending. Further calls
receive `-32000`. Search budgets include queue time.

`fetch_paper` has a second worker. With `paperseed_auto_download` a third thread
(`src/app/mirror.cpp`) stores results after a search. It shares two things with the workers: the
corpus, whose lock file also excludes threads of one process, and the loaded catalog, which is
read-only behind a mutex. At most 50 results wait, each gets one try, and the thread stops with the
server. A test searches and opens papers while it stores; TSan reports nothing. The TLA+ model has
one worker and does not cover this thread.

Cancel a pending call with the same request ID and type:

```json
{"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":7}}
```

Cancellation removes the call from the queue and signals its stop token.
It produces no response. If the worker already committed the result, that
result may still arrive. A cancelled worker cannot retire a reused ID.
Use fresh IDs to avoid ambiguity if a cancellation itself arrives late.

Catalog transfers poll at most 40 ms between stop checks while waiting on
sockets. Local search, SQLite progress and UTF-8 reading check cooperatively.
On stdin EOF the worker has one second to drain before remaining calls are
cancelled. Blocking file I/O, parsing, sorting, synchronous DNS and a blocked
stdout can still delay shutdown. Input lines and serialized tool payloads
are capped at 1 MiB each before JSON-RPC wrapping. No batch or progress support.

`bash formal/tla/run.sh --mcp-only` explores 478 states with two IDs, three
call generations and two slots. TLC rejects a late reply and retirement of
a replacement by ID. This checks safety, not scheduling or time bounds.
The subprocess tests cover stalled sockets, queue overflow, mismatched IDs,
completion races, immediate reuse, shutdown and absence of snapshot writes.
