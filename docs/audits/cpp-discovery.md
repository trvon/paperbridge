# Offline discovery contract

`papers search QUERY --cache only` uses the same local policy and manifest as
`papers open`. No provider calls, downloads or index writes. The Rust 2.5
empty-corpus probe returned an empty `candidate_window` with limit 10 and
`paperseed` in `diagnostics.sources_ok`. Do not report a YAMS probe or offer
structure extraction when the candidate supports neither.

| Seam | Obligation |
| --- | --- |
| Lifetime | One immutable catalog per request. Return owned hit IDs that work in a fresh process. |
| Ownership | Policy resolves the root. The manifest reader owns JSON validation. Search only reads records. |
| Dependencies | CLI validates options and renders results. Ranking and deduplication must not depend on CLI11 or provider credentials. |
| Callbacks | Synchronous local scan. No shared queue, locks or callback lifecycle. |
| Accounting | Rank exact normalized titles before phrases, merge matching DOI values case-insensitively, then page unique candidates. Use stable ID tie breaks. |

Keep the best matching cached copy's `paperseed:` ID for opening. A shared DOI
identifies the work, not which local copy to read. Do not collapse equal titles
without shared identifiers. An absent cache is empty; a corrupt manifest is an
error. Per-source candidate bounds are independent of page size and offset.

`tests/cpp/discovery.py` exercises the compiled CLI with temporary homes. Five
cases initially failed at command dispatch (exit 106). Core and policy stayed
green. The test uses the Rust fixture's identity, not its full-text availability:
the synthetic catalog contains metadata only.

## Release verification

```sh
meson test -C target/cpp-debug --print-errorlogs
meson test -C target/cpp-release --print-errorlogs
python3 scripts/dev/check_rewrite.py --cli target/release/paperbridge \
  --candidate target/cpp-release/paperbridge-cpp
python3 -B scripts/dev/compare_open.py --search target/release/paperbridge \
  target/cpp-release/paperbridge-cpp
```

On macOS arm64 all three suites passed in both builds: seven discovery cases,
five policy cases and seven open cases. Room checked five Release translation
units with no diagnostics. The empty-home check uses `paperseed:000000000000`
for an absent record (`not_found`). A separate test checks `paperseed:sample`
as malformed (`invalid_input`). Neither requires Zotero.

The paired run imports one document into a disposable corpus. Each arm searches
for `ecology` and opens the returned ID in two fresh processes. Checks cover
page counts, source, title, identifiers, access, the open action and both full
text responses. The candidate gets only the local corpus path, not credentials.
Five alternating pairs took 34.489 ± 0.746 ms for Rust and 9.981 ± 0.420 ms for
C++ (mean ± sample SD). The difference of 24.508 ms exceeds the pooled SD of
0.605 ms. This measures startup and a single tiny document, not large libraries.

The candidate scans manifest titles and DOI values, not indexed body text. It
reports a phrase match for `ecology` in `River ecology` rather than Rust's
token score. It offers only `open_paper` and omits the skipped YAMS diagnostic
because no workspace adapter runs. The comparison checks shared fields, not
byte-for-byte search parity. The full-text page checks require exact JSON values.

This slice does not establish full-text index parity, multi-source ranking,
timeouts, partial failures or cancellation. Those gates remain open.
