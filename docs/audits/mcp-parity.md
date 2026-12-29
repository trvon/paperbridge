# MCP parity checks

Run from the repository root after building both binaries. Use the Rust
2.5.0 release build at `eb22219`, not an installed `paperbridge`.

```sh
ref=target/release/paperbridge
cpp=target/cpp-release/paperbridge-cpp
python3 -B scripts/dev/mcp_parity.py "$ref" "$ref"
python3 -B scripts/dev/mcp_parity.py "$ref" "$cpp" --json
```

The first command is a positive control. The second exits 1 on any observed
difference, including an unavailable profile. Reference drift or a failed
fixture import aborts the check. The checker creates a fresh temporary home
per profile and seeds it through the Rust CLI. Both processes use the same
path so metadata paths and character budgets are comparable. The fixture
points cloud requests at loopback and disables YAMS and automatic downloads.
No personal config, real account, or installed server is required.

The checker compares the negotiated protocol, capabilities, all advertised
tool descriptors, prompt descriptors and `prompts/get` replies. The Rust
schema fingerprints must match `tests/fixtures/research-contract.json` and
`paperbridge_skill` must contain `docs/skill.md`. A structured result must
agree with its JSON text fallback. The checker compares parsed payloads,
including error envelopes, not request IDs or JSON formatting.

## Initial measurement after cancellation support

| Probe | Rust 2.5.0 | C++ candidate |
| --- | --- | --- |
| Core protocol | `2025-06-18` | Match |
| Core capabilities | Tools and prompts | Tools only |
| Core tool count | 6 | 2; both differ in description, annotations and input/output schemas |
| Full profile | 25 tools, including the 6 core tools | `serve --profile full` exits 105 |
| Operating guide | `paperbridge_skill` in both profiles | Missing |
| Core first page and continuation | `Café`, then resume at byte 5 | Both match |
| Other core calls | Backend info, search, alias, empty, metadata, invalid view, missing hit, rejected Vox call | All eight differ |

Rust against itself matched both profiles. A different error envelope counts
as a difference even when both servers reject the request. A missing profile
has no measured call results. A passing comparison covers only the probes
listed in `scripts/dev/mcp_parity.py`, not all tool behaviors or CLI import.

## After profile routing

Both sessions now match the reference protocol, capabilities and prompt
descriptor and body. Core exposes 2 of 6 tools and matches 2 of 10 calls.
Full exposes 3 of 25 tools and matches 3 of 10 calls (first page,
continuation and manual Vox text). All exposed tool descriptors still
differ. The core profile rejects Vox as expected, but its error data lacks
the Rust recovery hints. Do not direct clients to unavailable tools.

A separate differential run against Rust used 400 generated inputs with
Python seed 7, limits 1 through 18, punctuation, Unicode and whitespace.
All chunk arrays matched. The committed tests cover representative cases,
the default limit, zero, empty text and invalid arguments. Attachment-based
chunking remains outside the advertised input schema.

## Local cache contract check

The matrix now includes five more probes: a scoped page past the candidate
window, bounded metadata, combined metadata and text, a mid-scalar offset
and a past-end offset. Both Rust self-comparisons pass all 15. C++ matches
8 of 15 in core and 9 of 15 in full. Both profiles match the prompt and
session. The strict check still exits 1.

- The positive search and alias probes differ only in `next` on this fixture.
  C++ omits `get_paper_structure` until a usable handler exists.
- Missing-paper and mid-scalar messages match. Recovery differs: Rust points
  to `backend_info`, which C++ does not yet expose. Invalid-view errors name
  only implemented views. Core still differs on the rejected Vox call.
- Backend info, broader view support, complete schemas, full-detail ranking
  and YAMS retrieval remain open. These probes do not establish general
  ranking or multi-provider parity.

## Library search checkpoint

The loopback fixture adds first, continuation and empty pages to both
profiles. Rust self-comparison matches 18/18. C++ matches all three added
calls: 11/18 core and 12/18 full overall. The strict matrix still exits 1.
C++ does not advertise cloud writes or return Rust router metrics in
`backend_info`. Desktop requests omit the key even when cloud credentials
are configured. No live Zotero calls were tested.

Debug and Release each passed 49 cases, including an in-flight cancellation
followed by a second library request before the stalled response was released.
Full-profile item and collection reads, conditional reuse and retry behavior
remain separate gates.

## Library detail checkpoint

Nine additional probes cover collection pages and roots, item metadata
with one attachment and a note, UTF-8 indexed text, EOF and errors.
Rust self-comparison matches 27/27 per profile. C++ matches 21/27 core
and 20/27 full. The nine new core matches are rejections, not successful
reads. In full mode eight new probes match. C++ returns `not_found` for
the missing attachment instead of echoing the upstream 404 body.
The strict matrix still exits 1.

A separate fixture places an attachment after 100 notes. The client reads
both child pages, ignores notes and opens the attachment. Debug and Release
each passed 50 cases serially. One parallel Debug run saw only one of two
expected Grimmory requests in the deadline test; isolated deadline reruns
passed without changing the assertion.

## Library version and retry checkpoint

Repeated Rust 2.5.0 calls to the loopback fixture for search, item,
children, indexed text and collections sent no `If-Modified-Since-Version`
header in ten GETs. Conditional reuse is a C++ transport change, not a
claim about Rust cache internals. The unchanged strict calls still match
21/27 core and 20/27 full (Rust controls 27/27 each).

Both builds passed 53 cases serially. Local and cloud fixtures exercise
304 reuse, changed versions, scope switches, retry exhaustion, deadlines
and cancellation. A failed child read discards its tentative parent. The
tests do not assert account permissions, real server throttling or
cross-process coordination.

`bash formal/tla/run.sh --library-only` explored 76 distinct states and
rejected three mutations: cross-scope reuse, admission after abort and
a mismatched 304 version. The model abstracts one cache slot and serial
admission. Timing, HTTP parsing and FIFO eviction use process tests.

## DOI replay checkpoint

`tests/cpp/providers.py` runs the real candidate with a numeric loopback
fixture port. Both providers use that port or fail closed. The Rust
comparison used the public `CrossrefClient::new(Some(loopback_base))`
and `resolve_doi` from the release library, not a live MCP resolver.
All citation and Crossref notice fields matched for journal, proceedings,
chapter and other synthetic records. The MCP-level source checks and
OpenAlex signal were tested separately. A notice overflow comparison
caught and corrected loss of the earliest correction.

Debug and Release each passed 58 cases. The strict matrix remains at
21/27 core and 20/27 full; these counts exclude DOI replay. The
`resolve_doi` annotations match, but description and schemas differ.
The candidate adds `timeout_ms`, disallows unknown arguments and reports
the provider opt-in. Live service compatibility, OA enrichment and
external search ranking are not established by DOI resolution.

## Bibliographic replay checkpoint

The isolated public Rust Crossref and OpenAlex search clients returned
three and two synthetic rows respectively. All returned fields matched
their counterparts in C++ full hits (DOI under `ids`). This compares
adapter fields, not complete MCP response equivalence. Rust Crossref
sent `query`; C++ sent `query.bibliographic` and ranked both exact titles
ahead of the more cited overview. OpenAlex sent `search` and `per_page`
in both runs. C++ also retains relevance and a URL identity.

Both builds passed 63 cases. The replay covers alias collisions, a
101-candidate OpenAlex prefix, source-order reversal, DOI merging,
partial timeouts, all-source errors and disabled network access.
The strict offline matrix stays at 21/27 core and 20/27 full.
Search descriptors still differ. Mixed external and library discovery
and the remaining source families are separate gates.

## Scholarly replay checkpoint

Four public Rust clients and the C++ candidate read the same synthetic
Atom and JSON responses. DBLP, OpenReview and Hugging Face used matching
query parameters. For `River ecology` C++ sent an arXiv title query
instead of the Rust client's all-fields query. The candidate retains the
Atom DOI, normalizes DBLP DOI case, nests identifiers under `ids` and
uses public OpenReview links rather than fixture-host URLs.

Both builds passed 66 cases. Checks cover versionless arXiv identity,
cross-provider deduplication, page continuation, one-row prefixes,
malformed XML and a stalled OpenReview request alongside successful
DBLP results. No live service or token was used. Strict offline probes
remain 21/27 core and 20/27 full.

## Catalog replay checkpoint

Five synthetic records from the public Rust Europe PMC, PubMed and
OpenLibrary clients matched the corresponding C++ fields, including
direct ISBN lookup. The comparison maps DOI, ISBN and PMID into `ids`;
it does not equate ordering or full envelopes. The Rust PubMed client
returned summary order. C++ selects requested IDs in search order
before ranking and ignores unrequested rows.

Debug and Release each passed 71 cases. Tests include a 101-ID window,
a reversed summary response, ISBN-10 with an X check digit, mismatched
editions, source aliases, timeout isolation and opt-in enforcement.
No live calls were made. OpenLibrary redirects are not followed.
The strict offline matrix remains 21/27 core and 20/27 full.

## Keyed discovery checkpoint

Rust public clients and the C++ server sent matching request paths,
query parameters and CORE search bodies to disposable fixtures for
Semantic Scholar, CORE, ADS and ScholarAPI. Projected Rust fields
matched except for Semantic Scholar's versioned `arxiv_id`, represented
by the versionless `ids.arxiv` in C++. This is not a live API check.

Both builds passed 75 cases. Synthetic credentials verified provider
header isolation, missing and malformed configuration, disabled access,
redirect refusal, 401 diagnostics and suppression of a credential echoed
in a title. A stalled ADS response did not discard successful results.
The separate offline matrix remains 21/27 core and 20/27 full.

## Research snapshot checkpoint

Rust invoked `yams search River --json --show-hash --limit 20 --no-session`
and read a synthetic blob. The C++ server read the same fixture via a
private export. The search envelope matched except for `next`: C++ offers
only `open_paper`, not the unimplemented structure tool. This checks a
single readable project, not live daemon parity. Separate tests cover
grouping, stale hits, source windows, invalid exports and UTF-8 resume.

## Mixed discovery checkpoint

A synthetic Rust and C++ cache-only replay returned the same two IDs,
titles and order (research before Paperseed), candidate count and
successful sources. The C++ envelope adds prefix size, RRF scores,
provenance and an empty failure list. The structure action still differs.

A separate C++ replay combined Paperseed, research, Grimmory and Crossref
on loopback. Three sources contributed to the top DOI; the Paperseed ID
remained openable. Reversed source order and one-hit pages matched the
combined window in the Paperseed/research/Crossref/OpenAlex fixture.
Other tests cover opt-in, missing credentials, stalled providers, partial
results, cancellation and all-source failure. No live provider was queried.

Debug and Release passed 84 cases each. The strict offline matrix remains
21/27 core and 20/27 full. These replays do not establish ranking quality
or complete Rust parity.

## Cached chapters and chunks

The matrix now imports a second synthetic text with two numbered chapters.
Both profiles match five additional Rust calls: chunks-only, resumed chunks
with fulltext, TOC, chapter and chapter resume. Rust controls pass 32/32;
the candidate matches 26/32 core and 25/32 full. The original six core
differences and full indexed-missing difference remain. Debug and Release
passed 87 cases, including cross-process continuation and cancellation.

The replay uses blank lines around headings. Rust missed a heading directly
after a preface line; the candidate scans line starts. Rust also repeated
a chapter heading in a chunk during a separate probe. The candidate chunks
only the returned text slice, without an extra heading. These cases and
the missing-outline error payload are not covered by the five matches.

## Structure and selection checkpoint

Both profiles match six more Rust responses: outline, clipped outline,
section object, section level, selected text and UTF-8 continuation.
A separate five-section synthetic document also matched the complete
Rust outline. These probes cover the heuristic text parser, not PDF
layout analysis or structured citation extraction.

Rust controls pass 38/38. The candidate matches 32/38 core and 31/38
full. The previous mismatches remain. Debug and Release each passed
90 cases. Tests include cancellation, malformed paths, oversized indices,
an 80-scalar snippet with selection beyond the snippet, research provenance
and continuation in a fresh server process.

## Cached PDF checkpoint

The Rust CLI imported the 624-byte synthetic PDF from
`scripts/dev/pdf_fixture.py` with `--no-fulltext`. C++ read the untouched
corpus first. Both servers returned identical resolved IDs and text pages
for four scalars and continuation at byte five. Provenance differed:
C++ reports `direct_pdf_text` from `paperseed_cache`; Rust reports
`paperseed_fulltext`. This replay used Poppler 26.12.0 on macOS.

Six offline tests cover the real helper, CLI-to-MCP continuation, text
preference, digest and path checks, helper environment, invalid bytes,
output limits, failure, timeout and cancellation. Both builds passed
96 cases. The separate strict matrix remains 32/38 core and 31/38 full.
`formal/tla/run.sh --pdf-only` explores the abstract send/read/exit
lifecycle (36 states) and rejects leaked-child and early-publication
mutations. It does not model OS scheduling or PDF parsing.

## Zotero attachment reads

Five new probes cover item metadata, item text, combined budgets,
attachment continuation and chunks. Two more cover `get_pdf_text`
(first page and resume in full, tool rejection in core). All seven
match the loopback Rust server. Controls pass 45/45. C++ matches
39/45 core and 38/45 full. Tool descriptors still differ.

The Rust fixture returned an upstream error with body text on an index
404. C++ keeps `get_item_fulltext` index-only and sanitizes errors.
With extraction enabled, `open_paper` and `get_pdf_text` instead read
the synthetic PDF. Tests exercise desktop and cloud loopback paths,
credential isolation, invalid MIME and bytes, redirects, cancellation
and deadline expiry. No account or live library was used.

Debug and Release passed 100 cases each. Room checked 22 translation
units. The PDF and library TLC models passed and rejected five seeded
mutations. Five paired CLI runs preserved behavior and the Rust index;
timing was noisy (C++ 113.9 ± 186.1 ms, Rust 56.0 ± 16.9 ms, sample SD).
These runs do not establish a performance improvement.

## Document tools checkpoint

The candidate exposes six core tools and 13 full tools. Tool descriptors
still differ. The strict Rust control passes 54/54 per profile. C++ matches
48/54 core and 47/54 full, including all five new query probes. Four
full-only rejections count as core matches. In full mode the cached tree
and scaffold match. The Zotero tree differs in `source` and the scaffold
in `markdown`: C++ reports indexed text rather than a GROBID failure.
Full search now advertises the implemented structure tool; core omits it.

Debug and Release passed 104 cases each. Tests cover cross-process reads,
selection beyond outline snippets, metadata-only cached records, oversized
trees, malformed paths and cancellation during a stalled attachment read.
Room checked 23 translation units. The MCP model explored 478 states and
rejected both mutations. Five paired CLI runs preserved search and index
behavior.

## Identifier routing checkpoint

The synthetic Zotero hit probe matches both Rust profiles. Controls pass
55/55. C++ matches 49/55 core and 48/55 full. Separate C++ tests open
cached documents by DOI, arXiv, ISBN and URL, then resume from the
corresponding hit ID in a fresh offline process. They verify no HTTP
requests, duplicate handling, URL path and query case, and invalid input.
These tests do not establish external fallback parity.

Debug and Release passed 107 cases each. Room checked 24 translation
units. Five paired CLI runs preserved search behavior and the Rust index.

## Library identity checkpoint

Synthetic local and cloud replays cover cancellation during a DOI-selected
PDF transfer. Local tests cover four identifier forms, a changed item,
a near miss, metadata-only cache fallback, separate text and metadata
budgets, and a retry delay longer than the deadline. No live library
was queried. Debug and Release passed 108 cases each. Room checked
24 translation units. The strict mismatch sets did not change.

## Public identifier checkpoint

Five synthetic replay tests cover metadata and notice budgets, library
precedence and authorization failures, DOI confirmation, URL routing,
PDF extraction, malformed responses, redirects, cancellation and timeout.
Debug and Release passed 113 cases each. Room checked 25 translation units.
TLC explored 36 PDF child states and 478 call states and rejected four
mutations. Five paired CLI regressions preserved the index.

Rust controls: 55/55 per profile. C++: 49/55 core and 48/55 full.
The provider tests are separate from this comparison. No live provider
or general publisher PDF support was tested.

## Core error checkpoint

The original three open errors and five additional probes now match both
profiles. The new probes cover bare paper IDs, an invalid second view,
a scalar instead of an array, and an integer view. The checker compares
the complete errors. Separate subprocess tests invoke the recovery action
and verify a subsequent metadata read. Unbounded and non-name inputs are
redacted rather than echoed.

Rust controls passed 60/60 per profile. C++ matched 57/60 core and 56/60
full. Both session fields and the prompt descriptor and body match.
Core still differs on `alias`, `backend` and `search`. Full differs on
`backend`, `indexed_missing`, `skill_library` and `tree_library`.
All six core descriptors differ. The full profile has no exact descriptor
matches, counting missing tools. Debug and Release passed 113 cases each.
Room checked 25 translation units.

## Router checkpoint

The public Rust RequestRouter replay sent seven loopback attempts for
five requests: 429 then 200, 503 then 200, and single attempts returning
429, 503 and 403. It reported two retries, four rate limits and no transport
failures. Rust MCP separately reported zero router attempts after six
Zotero fixture GETs. C++ counts those GETs as well as public-provider and
Grimmory traffic. Post-traffic snapshots are not equivalent.

Before traffic the router snapshots match. Only `write_basic` differs in
the cloud backend probe. C++ still reports false. Strict results remain
57/60 core and 56/60 full. Debug and Release passed 115 cases each.
Room checked 26 translation units. Library and cancellation TLC checks
rejected all five mutations.

## Backend descriptor checkpoint

The complete `backend_info` descriptor matches both Rust profiles.
The input accepts objects, including extra fields. The output schema
describes capabilities, component latencies and the last HTTP attempt.
The cloud capability value still differs on `write_basic`. Session and
prompt contracts match. Strict calls remain 57/60 core and 56/60 full.

Run the separate Draft 2020-12 checks with a cached Python `jsonschema`
package. They validate results before and after synthetic library traffic
and reject invalid arguments and mutated responses.

```sh
uv run --offline --no-project --with jsonschema python -B \
  scripts/dev/mcp_schemas.py target/cpp-release/paperbridge-cpp
bash formal/tla/run.sh --router-only
```

A five-provider replay shares one loopback origin and measures permit
wait on the fifth transfer. The reduced model uses two global slots and
one per origin. TLC explored 68 states and rejected three mutations:
missing global limit, missing origin limit and leaked slot on cancellation.
Debug and Release passed 116 cases each. Room checked 27 translation units.

## Lookup descriptor checkpoint

The output schemas and annotations of `search_items` and `resolve_doi`
match both Rust profiles. The input schemas differ by one property,
`timeout_ms`. Removing it reproduces the Rust fingerprints in
`tests/fixtures/research-contract.json`; `tests/cpp/mcp.py` checks this.
The strict matrix still reports `description, inputSchema` for both tools:

- `timeout_ms` (1–60000, default 6000) is an intentional extension. Rust
  rejects it on `search_items` and ignores it on `resolve_doi`. Exact
  input schema parity requires removing it.
- Each description appends the required opt-in variable to the Rust text.

Nine probes cover argument handling. Five match: all items, null and
blank arguments, an out-of-range limit and a missing DOI. Four differ:

| Probe | Rust | C++ | Status |
| --- | --- | --- | --- |
| `items_timeout` | Rejects the unknown field | Returns a page | Intentional |
| `items_unknown` | Names the field and the accepted fields | Generic message | Open |
| `doi_type`, `doi_invalid` | Echoes the value | Does not echo input | Open |

Rust controls pass 69/69 per profile. C++ matches 62/69 core and 61/69
full. The three core and four full differences from the 60-probe matrix
remain. Exhausted first pages of `search_items` now report an exact count.

The matrix must not send Rust a well-formed DOI: that release has no
provider fixture port and contacts Crossref. Characterization ran it
under a loopback-only `sandbox-exec` profile. DOI success, provider
failure, timeout and cancellation are C++ replays, not Rust comparisons.

Other known differences are outside the matrix. Rust copies the upstream
body into `reason` on HTTP errors; C++ does not. C++ rejects NUL bytes
and filters over 2048 bytes. `library_unavailable` is not marked
retryable because it also covers denied access. C++ never returns
`oa_pdf_url`. Error envelopes do not satisfy the success `outputSchema`
in either server. Clients must check `isError` before validating.

`scripts/dev/mcp_schemas.py` validates both tools in both profiles on
loopback and rejects mutated or incomplete results. Debug and Release
passed 122 cases each. Room checked 27 translation units. The router,
PDF, MCP and library models passed and rejected their seeded mutations.

## Document and Vox checkpoint

The server now starts from the recorded public descriptors instead of
handwritten copies. For every exposed tool the output schema matches Rust
(`search_papers` since the next checkpoint). Three differences are intentional:

- `timeout_ms` on every tool except `backend_info`.
- `readOnlyHint: true`. Rust reports false for tools that may write its
  cache. The C++ handlers write nothing.
- Descriptions name the required opt-in. Six replace the Rust text,
  which promises references, figures, cache fallbacks or external search.

Full mode exposes 15 of 25 tools. New here: `prepare_item_for_vox`,
`prepare_search_result_for_vox` and `attachment_key` in `prepare_vox_text`.

Eleven document probes and seven full-mode probes are new. Ten and seven
match. `query_index` differs: Rust echoes the selector. Rust controls pass
87/87 per profile. C++ matches 79/87 core and 78/87 full; the other
differences are those listed above. The core count includes seven
rejections of full-only tools.

`prepare_search_result_for_vox` is not compared beyond an empty query.
Rust contacts live sources first. A loopback-only `sandbox-exec` run
returned the same cached and Zotero selections from both servers. This is
a manual replay, not a committed check.

`scripts/dev/mcp_schemas.py` now validates one result per advertised tool
and fails if a new tool has no case. Debug and Release passed 124 cases
each, plus the contract check. Room checked 28 translation units.

## Discovery checkpoint

`search_papers` now uses the Rust input and output schemas. It accepts
nulls, repeated and empty `sources`, all four `cache` modes and full detail
for cached papers. Limits and error text match. `per_source` was a
candidate-only alias and is gone.

Remaining differences are intentional unless noted:

- Cached hits keep `paperseed:` IDs. Rust prefers `doi:` when it has one.
- `access.pdf` reports the stored file type. Rust reported true for a text
  file with a source URL and false for a PDF without one.
- Full detail omits the local file path in `pdf_url` and the BM25
  `relevance_score`.
- Core hits list only tools the core profile exposes in `next`. This is why
  `search`, `alias`, `search_null`, `search_repeat` and `search_ignored`
  differ in core and match in full.
- External sources need an opt-in. Failure of every selected source sets
  `isError`; Rust returns an empty page.
- Upstream error text and rejected values are not echoed.
- Queries over 2048 bytes are rejected.
- Open: Rust matches body text without a separate index. C++ needs
  `paperseed corpus reindex`.
- Open: `cache: "auto"` marks held papers but adds no cache-only hits. The
  Rust relevance gate could not be observed offline.

Nine probes are new. Rust controls pass 96/96 per profile. C++ matches
84/96 core and 86/96 full. `search_full` differs as described. Rust ran
inside a loopback-only `sandbox-exec` profile for the probes that select
external sources; those are manual replays, not committed checks.

Debug and Release passed 128 cases each. Room, schema checks and the four
TLC models passed.

## Citation and access checkpoint

Full mode exposes 17 of 25 tools, now with `get_citations` and
`resolve_source_access`.

Intentional differences:

- A source URL containing credentials is rejected. Rust returns it.
- An invalid DOI is not repeated in the error.
- An EZproxy gateway ending in `qurl=` receives the encoded target. Rust
  leaves `qurl` empty and appends `&url=`.
- Braces in a gateway URL stay literal. Rust percent-encodes them. Neither
  expands a `{url}` template.

The parts that were missing here came later: [stored citations](cpp-citations.md),
holdings, the open-access copy and [paper fetch](cpp-fetch.md). DOIs still go
through `https://doi.org/` instead of the publisher page.

Rust accepts only HTTPS resolvers, so resolver replies were not replayed.

Eleven probes are new. In full mode nine match; `access_doi` and
`access_login` differ as listed. Rust controls pass 107/107. C++ matches
95/107 core and 95/107 full. Gateway routes were compared by hand, outside
the probe set.

## Library change checkpoint

Full mode exposed 24 of 25 tools at this point. `fetch_paper` followed.

```sh
python3 -B scripts/dev/mcp_parity.py --writes "$rust" "$cpp"
```

`--writes` adds 24 full-profile probes. Each runs on a new disposable
loopback library and also compares what the library holds afterwards.
Rust controls pass 131/131. C++ matches 109/131 full; core is unchanged at
95/107. Messages match for the blank and malformed fields probed, except
library keys. Ten probes differ:

| Probe | Rust | C++ |
| --- | --- | --- |
| `create`, `group_create` | Saves, then reports `serialization_error` | Returns the saved object |
| `update`, `group_update` | Sends given fields with `PUT`; fields not sent are lost, then reports `serialization_error` | Keeps other fields and returns the result |
| `update_unversioned` | Sends version 0; HTTP 412 | Refuses before sending |
| `update_nothing` | Sends a `PUT` with only the key | Refuses before sending |
| `delete_stale` | `upstream_api_error` | `version_conflict` |
| `delete_path` | Sends `DELETE` for the collection in `../collections/<key>` | Refuses the key |
| `validate_keys`, `group_parent` | Accepts malformed or empty library keys | Reports or refuses them |

The Rust requests were observed. Their effects depend on the fixture. It answers creates with both
`successful` and `success`, answers single writes with an empty 204 and
treats `PUT` as whole replacement. That is our reading of the Zotero v3
API. It was not checked against the live service or its current
documentation. Confirm before changing or relying on Rust.

Other intentional differences, tested in `tests/cpp/writes.py`:

- `PAPERBRIDGE_ALLOW_WRITES=1` is required.
- Upstream error bodies are not returned.
- A lost or unusable reply is `write_unknown` and never retryable.

Writes in `hybrid` mode came later. They go to the cloud, as in Rust.

## Gate status

Strict parity is not met and is not expected for the listed differences.
No cutover.

| Gate | State | Open |
| --- | --- | --- |
| Core tools | All 6 implemented; 102/114 calls match | Accept the differences below |
| Full tools | All 25 implemented; 115/138 calls match | Successful `fetch_paper` calls and holdings compared with fixtures only. GROBID, live YAMS research and automatic storing are built and tested with stand-ins; the parity calls do not cover them |
| Migration | MCP rollback and [corpus import](cpp-import.md) pass | `npm install` and other install paths, upgrade and release |

Papers of the probes are short. On a 15-page paper both versions refuse the whole tree over
64 KiB and name an `open_paper` call instead (`paper_id` in C++, `item_key` in Rust). Until
2026-12-24 C++ already refused 32,000 characters, also for `prepare_paper_for_skill`, which made
that tool useless for most papers. `test_document_budget` covers it now.

All 12 core differences:

| Probes | Cause |
| --- | --- |
| `alias`, `search`, `search_ignored`, `search_null`, `search_repeat` | Rust core suggests `get_paper_structure`, which core does not offer |
| `search_full` | As above; C++ also omits the local file path and Rust's relevance score |
| `backend` | `write_basic` is false until writes are enabled |
| `doi_invalid`, `doi_type`, `items_unknown` | C++ does not repeat caller input |
| `items_timeout` | C++ accepts `timeout_ms` |
| `query_index` | C++ points to the available selectors |

The other differences in full are `access_doi`, `access_login` and ten
writes, listed above, and:

| Probe | Cause |
| --- | --- |
| `indexed_missing` | C++ returns `not_found` without the upstream body |
| `skill_library`, `tree_library` | GROBID is off in C++ and unreachable in Rust, so C++ labels the source `zotero_fulltext` and Rust `grobid_unavailable` |

### `fetch_paper`

Implemented, off by default, and tested in a real sandboxed browser with
synthetic publishers. Seven refusal probes were added: six match, and
`fetch_force` has different wording. Rust controls pass 114/114 and 138/138. See
[paper fetch](cpp-fetch.md).

### Design review

Reviewed the citation, access and write tools against
[llm-interface.md](../design/llm-interface.md) and the `serve` help text
against [cli-design.md](../design/cli-design.md). Both hold, with these
exceptions:

- New multi-page PDF text has a form feed between pages in C++ and none in Rust.
  It reaches `open_paper`, `get_pdf_text`, structure and the index. Vox chunks do not
  have it. The paired replay uses one-page PDFs and does not show this.
- The guide prompt differs on purpose: C++ embeds `docs/skill-next.md`.
- `serve` defaults to `core`. Rust defaults to `full` for compatibility.

Not modelled: the `LibraryPages` TLC model does not cover clearing cached
pages after a write. `tests/cpp/writes.py` tests it.

### Rollback

```sh
python3 -B scripts/dev/mcp_rollback.py "$rust" "$cpp"
```

After C++ core and full sessions and an index rebuild in the same home, 114
Rust calls and 9 files were unchanged. C++ added only
`corpus/paperbridge-fts.sqlite3`. This covers a small synthetic corpus, not
a personal library.

### Sanitizers

```sh
meson setup target/cpp-asan --buildtype=debugoptimized \
  -Db_sanitize=address,undefined -Db_lundef=false
meson compile -C target/cpp-asan
python3 -B scripts/dev/mcp_fuzz.py target/cpp-asan/paperbridge-cpp --seconds 30
```

About 115,000 calls with seeds 31 to 33 lost no reply, reported no memory
error and rejected no fixture reply. That run also denied all non-local
outbound connections with `sandbox-exec`. All seven Python suites pass on this build. macOS prints a
symbolizer warning when `PATH` is cleared, which fails tests that expect
empty stderr. Run the suites through a wrapper that sets
`ASAN_OPTIONS=symbolize=0:detect_leaks=0`. Leaks were not checked.

## Search fields that differ on purpose, 2026-12-23

Not in Rust, for `search_papers` and `papers search`:

- Compact hits have `venue`. One over 120 characters is cut and ends in `…`.
  `truncation` covers only title and authors, as in Rust, so the schema is the same.
- `detail=full` returns the abstract of a stored paper without markup.

The probes that show this already differed, so the counts do not change.

## Implementation order

| Dependency | Tool contracts to verify |
| --- | --- |
| Profiles and guide | Registry-based listing and admission, `paperbridge_skill`, manual `prepare_vox_text` in full only |
| Local research | `search_papers`, `open_paper`, cache-only queries, aliases, pagination, metadata budgets and errors |
| Optional library reads | `backend_info`, `search_items`, `list_collections`, `get_item`, `get_item_fulltext` |
| Discovery providers | `resolve_doi`, remaining `search_papers` sources, deadlines and partial results |
| Document views | `query_paper`, `get_pdf_text`, `get_paper_structure`, `prepare_paper_for_skill`, remaining `open_paper` views |
| Vox handoff | `prepare_item_for_vox`, `prepare_search_result_for_vox`, attachment input for `prepare_vox_text` |
| Graph and access | `get_citations`, `resolve_source_access`, `fetch_paper` |
| Authorized writes | `validate_item`, `create_item`, `update_item`, `delete_item`, `create_collection`, `update_collection`, `delete_collection` |

Add isolated behavioral probes as each dependency becomes available. Keep
writes and acquisition out of the default comparison. Use disposable mock
services to verify authorization and refusal. Record intentional differences
such as offline defaults separately; do not silently ignore them in the checker.

## Saved Rust answers

`tests/fixtures/rust-2.5.0/mcp.json.gz` has the unchanged answers of Rust 2.5.0 to all
probes, and the corpus they are about. Only the disposable folder and the loopback
address are replaced by names. This needs no Rust program:

```sh
python3 -B scripts/dev/mcp_parity.py --writes tests/fixtures/rust-2.5.0/mcp.json.gz "$cpp" \
  --expect tests/fixtures/rust-2.5.0/mcp-verdicts.json
```

Checked on 2026-12-24: Rust matches its saved answers (114/114, 138/138), C++ gets the same
verdicts from them as from the live program, and one altered answer fails the check.

`import_parity.py`, `mcp_rollback.py` and `compare_open.py` still need a Rust program,
because they let it read what C++ wrote. Version 2.5.0 was never published. Build it
from commit `91c393d` with `cargo build --release --locked`.
