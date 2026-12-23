# Paperbridge C++ migration

Planning baseline: Rust 2.5.0, `eb22219`. No cutover. The 101 tracked Rust files
under `src/` and `crates/` total 53,470 lines, including inline tests. This is
not a production-only LOC count. Keep Rust as the reference until release.

## Runtime states

```text
CLI / MCP -> validate intent -> resolve policy and capabilities
  search -> select sources -> collect -> reconcile IDs -> rank -> page -> hits
  open   -> resolve one ID -> select representation -> acquire -> project -> evidence
  graph  -> resolve one ID -> read or refresh generation -> page -> edges
  write  -> check capability, rights and preconditions -> apply -> receipt
  inspect -> read config, health or help -> report
```

Each request ends in a result, an actionable failure or cancellation. A search
with one successful empty source is not an all-source failure. Preserve failed
source diagnostics. A hit is a handoff, not process state: a fresh CLI or MCP
client must be able to open it. Never offer an open action on a discovery-only
ID. Direct open bypasses search. Neither path requires a Zotero account.

Keep work identity separate from provider location. Two copies of a book can
share an ISBN but have different access rights. Preserve provenance through
merge. Do not use signed download URLs as durable IDs. Provider capabilities
include browse, search, metadata, acquisition and write independently. Never
silently send a local-only query to a public index or turn a read into a write.

## Subsystem dependency graph

One row per task. `Needs` lists all prerequisite contracts, not build order
within a library. Run `python3 scripts/dev/check_rewrite.py` to check the graph
and CLI inventory. Pass accepted IDs as positional arguments to see the next
ready set. The checker does not grant acceptance or persist task state.

| ID | Needs | Rust boundary / deliverable | Exit evidence |
|---|---|---|---|
| baseline | - | `src/cli.rs`, `src/server.rs`, `tests/` | Freeze CLI, hidden routes, MCP profiles, errors and offline fixtures. Record Release oracles and caller counts. |
| core | baseline | `models`, `validation`, `error`, `request_router`, `service` | C++23 Meson target, Catch2, typed IDs, Result, budgets and capability routing. Reject ambiguous IDs. |
| policy | core | `config`, `security`, `audit`, `telemetry` | Precedence, redaction, network scope and opt-in audit tests with an empty home. |
| discovery | policy | `external`, `crossref`, `hit_enrich`, service search | Fixture sources through one typed runner. Check duplicate promotion, timeout, empty, partial failure, cancellation and stable pages. |
| opening | discovery | service open, `pdf`, `chunking`, `paper`, `book` | Search then open in another process. Verify UTF-8 continuation, snippets, TEI fallback, chapters, Vox chunks and provenance. |
| clients | opening | `main`, `cli`, `server`, `skill` | One application service for CLI and stdio. Compare compact JSON, errors, prompt, tool schemas and profile restrictions. |
| indexes | opening | `external/`, `crossref`, research workspace | Replay every source in search help, YAMS grouping and enrichment. Verify deadlines, rate limits and no cross-source credentials. |
| grimmory | opening | New read-only OPDS adapter | Record supported catalog versions and auth. Test browse, optional search, page links, metadata, authorized acquisition and unavailable formats. |
| zotero | opening | `backend`, `backends`, `zotero_api` | Local and cloud fixtures: collections, child attachments, full text, version checks, backoff and offline errors. |
| writes | zotero | item and collection mutations | Verify validation, version conflicts, refusal without permission, and no blind retry of writes. |
| storage | policy | `crates/paperseed-index`, `crates/paperseed` | Disposable corpus round trip, index rebuild, ranking oracle, migration and rollback on a copy. |
| corpus | storage opening | `paperseed_api`, import, export and seed policy | Read cached hits, reconcile cache modes, round-trip metadata, deny unlicensed seeds. |
| graph | indexes | `crates/citegraph`, `citations`, `formal/tla` | Check generation resume, edge direction, reconciliation, migration and existing TLC witnesses. Separate draft features from shipped ones. |
| access | corpus indexes | `access`, `browser`, `fetch` | Mock authorized downloads, non-opening lookup, batch failures and browser ownership. No live accounts. C++ has [`fetch_paper`](../audits/cpp-fetch.md) only. |
| outcomes | clients indexes grimmory writes corpus graph access | CLI, MCP, completions and embedded guide | Recheck all routes and profiles. Compare reachability, vocabulary, then operation counts. Document intentional breaks. |
| release | outcomes | `setup.sh`, CI, `npm/`, `Formula/`, `update`, fuzz targets | Full parity, install, upgrade, rollback and release gates below. `npm install` delivers the C++ binary at cutover, not before. Remove replaced code only after acceptance. |

The first useful slice is `baseline → core → policy → discovery → opening → clients`.
Use a deterministic local fixture and a second overlapping source. Test the
same `hit_id` through both clients with no credentials. Storage can proceed
independently after policy. No dependency on Grimmory for public discovery.

## Verified candidate subset (2026-12-22)

The [Grimmory 3.7.0 fixture](../../tests/grimmory/README.md) uses one synthetic
EPUB. The [OPDS checks](../audits/cpp-grimmory.md) cover catalog search,
explicit download, mixed Paperseed ranking and the optional Simeon filter.
The [stdio checks](../audits/cpp-mcp.md) cover two tools. A live CLI search
saved a snapshot; a new offline MCP process reopened the same hit without
credentials or file changes. Neither search nor open acquires a book.

On macOS arm64, Debug and Release each passed 31 Python and 7 Catch2 cases.
Room checked nine Release translation units. The Rust 2.5.0 reference at
`eb22219` passed 652 tests with 10 ignored and three contract replays.
Five paired local search/read runs matched, including UTF-8 continuation;
the index replay preserved the original corpus and Rust index. CacheIndex
TLC explored 576 distinct states and rejected both broken variants. This
model covers the index. The separate [MCP queue model](../audits/cpp-mcp.md)
checks cancellation and ID reuse, not the download lifecycle.

These checks do not grant stage acceptance. Live multi-page browsing and
format coverage, cancellation and deadline coverage for additional providers,
the remaining MCP tools and prompts, and release migration and rollback remain open.
Rust remains the release binary.

## Workflow for each task

```text
blocked --all Needs accepted--> map -> characterize -> implement -> verify -> compare -> accepted
                                  ^         |              ^          |          |
                                  +--gap----+              +--defect--+----------+
```

1. Map callers, contracts and ownership. Record lifetime/cardinality, readers
   and writers, dependency direction, callbacks under locks and resource balance.
2. Characterize via public behavior, not a translation of Rust bodies. Supply
   fixtures and a failing candidate test. Record missing contracts as gaps.
3. Implement one production path. Follow YAMS naming, 4-space LLVM formatting,
   100 columns, typed configuration, RAII and explicit `Result<T>` propagation.
   Keep adapters out of the domain. No parallel production fallback.
4. Verify Catch2 and integration tests. For stateful boundaries, model admission,
   ownership and termination with TLC, including 2–4 expected failing mutations.
   Preserve `formal/tla/run.sh` coverage. Run sanitizers for concurrent paths.
5. Compare identical Release workloads, alternating Rust/C++ at least three
   pairs. Record fingerprints, errors, mean, sample deviation, LOC and build
   units. New capabilities need independent fixtures, not invented Rust parity.
   A failed oracle returns to implementation; missing evidence blocks acceptance.

Use a parent task per ID and a bounded workflow for its phases. Retain evidence
and retry the failed phase, not its downstream dependents. Reopen affected
consumers when a contract changes. Acceptance permits dependent work, not a
shipping switch. Keep release blocked on unresolved compatibility decisions,
unused abstractions, untested migrations or missing comparisons. The skill's
strict net-negative C++ gate cannot apply literally to a Rust-only baseline:
report both language totals and require an explicit gate decision before cutover.

See the [CLI baseline](../audits/2026-12-22-feature-map.md), [C++ CLI](../audits/cpp-cli.md), [conformance and performance](../audits/cpp-conformance.md) and [install](../audits/cpp-install.md), [CLI review](cli-design.md)
and [agent contract](llm-interface.md).
