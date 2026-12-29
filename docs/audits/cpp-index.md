# Optional local text index

`paperseed corpus reindex` is the only index writer. Store a separate SQLite
FTS5 database under the selected corpus. Never replace `corpus.idx.bin`, update
`corpus.json`, or modify source documents. The sidecar contains searchable
terms and must be treated as private library data.

| Seam | Contract |
| --- | --- |
| Lifetime | One connection per invocation. Finalize statements before closing it. |
| Ownership | Search opens an existing database read-only. Rebuild alone may create it. |
| Dependencies | Resolve paths through local policy. Use the same hash-derived shard and file validation as open. Bind text and queries as data. |
| Locks | SQLite serializes rebuilds. No shared statement cache or external callbacks under a lock. |
| Accounting | Replace all rows in one transaction. A failed import preserves the prior committed generation. Metadata-only records need no index row. |

Search without a sidecar remains a metadata scan. Match body results back to
the live manifest by local ID and full file hash before ranking or pagination.
An obsolete index cannot supply a removed record. Title matches outrank
body-only matches. Return the same `paperseed:` identifier used by `papers open`.

`tests/cpp/discovery.py` covers explicit rebuild, body search and open, failure
rollback, deletion, hash changes and rebuilding an empty corpus. The initial
three new tests failed at the missing reindex command. The twelve existing
Python tests passed under pytest after separating its arguments from Meson's
explicit executable argument.

## Use

Build with SQLite 3.31 or later with FTS5 enabled. Use a trusted local corpus.

```sh
pb=target/cpp-release/paperbridge-cpp
"$pb" paperseed corpus reindex --corpus DIR
"$pb" --json papers search 'river ecology' --cache only --corpus DIR
"$pb" --json papers open --hit-id paperseed:ID --want fulltext --corpus DIR
```

Replace `DIR` and `paperseed:ID` with the corpus directory and a returned
`hit_id`. Body queries are literal FTS5 phrases, not raw query expressions.
The contentless index `paperbridge-fts.sqlite3` stores token information and
hashes. Rebuild after changing the corpus. Matching checks the manifest hash,
not the bytes on disk. An edit that leaves the manifest hash unchanged can
leave stale results. This is not an automatic sync or secure deletion scheme.

## Release verification

```sh
pytest -q tests/cpp/policy.py tests/cpp/discovery.py
meson test -C target/cpp-debug --print-errorlogs
meson test -C target/cpp-release --print-errorlogs
python3 scripts/dev/check_rewrite.py --candidate target/cpp-release/paperbridge-cpp
python3 -B scripts/dev/compare_open.py --search target/release/paperbridge target/cpp-release/paperbridge-cpp
bash formal/tla/run.sh --index-only
```

On macOS arm64 all 15 Python cases and seven Catch2 cases passed in both
Meson builds. Room checked six Release translation units without diagnostics.
The cold-start check passed without credentials. Five alternating Release
pairs matched the shared metadata search fields and exact text pages. The
one-record search and two-page read took 57.231 ± 2.128 ms for Rust and
21.648 ± 0.520 ms for C++ (mean ± sample SD). This timing excludes indexing.

After timing, the comparison verified that `study` was absent from metadata,
rebuilt the index, found it in the body and reopened the complete text in a
fresh process. Only the sidecar was added. All original files matched byte
for byte, and subsequent reads left the sidecar unchanged.

TLC explored 576 states of `CacheIndex.tla`. Publishing staged rows on abort
violated `Rollback`. Checking the ID but not its hash violated `LiveOnly`.
This bounded model assumes a serialized writer and atomic SQLite commits.
It does not test filesystem crashes or prove implementation correctness.
The unrelated citation graph models were not rerun. Large-corpus throughput,
concurrent writers, Rust BM25F ranking parity and migration remain open.
