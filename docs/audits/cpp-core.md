# C++ open contract

The first consumer is the candidate CLI's `papers open` on a local Paperseed
record. Use the Rust [reference fixture](../../tests/fixtures/research-contract.json)
for identity and paging. Do not install over the Rust binary. A research hash
belongs to the YAMS workspace, not the cache. Recognizing its namespace does
not advertise a connected YAMS provider.

| Check | Design contract | Evidence to verify |
| --- | --- | --- |
| Lifetime and cardinality | One request borrows argv and the capability span for one synchronous call. The plan owns its ID. | Destroy the input before inspecting the plan. |
| Read/write ownership | The caller owns provider data. The core returns values, never mutates the catalog. | Const spans and views, independent page strings. |
| Caller vs callee | CLI supplies available source/view pairs. Only the core validates identity, scope and budget. | A metadata-only source cannot satisfy a text request. |
| Locks and callbacks | No asynchronous work or external callbacks in the planner or pager. | No provider I/O in `src/app/open.cpp`. |
| Accounting | One request yields one plan or error. Character count bounds output. Continuation consumes bytes exactly once. | Concatenate pages, reject mid-codepoint offsets and terminate without a cursor. |

This seam owns no queues, mutable generations or shutdown lifecycle. Revisit
formal modeling when introducing shared state or asynchronous providers.

```sh
# If tomlplusplus 3.4+ is not installed system-wide:
conan install . -of target/cpp-deps
export PKG_CONFIG_PATH="$PWD/target/cpp-deps${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
meson setup target/cpp-debug
meson test -C target/cpp-debug --print-errorlogs
```

Requires C++23 with `std::expected`, utf8proc, CLI11, nlohmann_json,
tomlplusplus 3.4+, SQLite 3.31+ with FTS5, libcurl 7.85+, libblake3,
pugixml, Catch2 3 and Python 3.
The initial failing run compiled and linked with Apple Clang 21 and Catch2
3.12.0. Six cases failed against explicit unavailable results, before provider
implementation.

## Local policy

`paperbridge-cpp status` reports local readiness without provider probes.
`paperbridge-cpp paperseed corpus status` reports the manifest count. Neither
command creates a corpus. Readiness means a readable manifest with a `papers`
array, not that every stored text is available. For what may use the network,
see [the install](cpp-install.md).

Corpus precedence, highest first:

1. `--corpus DIR`
2. `PAPERBRIDGE_PAPERSEED_CORPUS_ROOT`
3. `paperseed_corpus_root` in `PAPERBRIDGE_CONFIG` or
   `$XDG_CONFIG_HOME/paperbridge/config.toml` (default `~/.config/paperbridge/config.toml`)
4. `$XDG_DATA_HOME/paperbridge/paperseed` (default `~/.local/share/paperbridge/paperseed`)

Explicit CLI and environment paths bypass TOML. This candidate uses XDG
paths even on macOS. Set `PAPERBRIDGE_CONFIG` for other config locations.
Zotero credentials and automatic download settings are not needed or used.
`papers open --audit-jsonl FILE.jsonl` records successful reads. Each
line contains operation, source and view, not identifiers or text.
`papers search --audit-jsonl` records the query and its hits. Use a
dedicated file in a trusted directory. Audit is off by default.

Both build types passed the seven core cases and five offline policy tests,
including missing configuration, malformed TOML redaction and manifest
preservation. Five more Release pairs matched the cached read fixture.
See [local discovery](cpp-discovery.md), [indexing](cpp-index.md),
[import](cpp-import.md), [paper fetch](cpp-fetch.md) and
[Grimmory](cpp-grimmory.md) for subsequent changes. The measurements below
describe the earlier core build.

## Release verification

```sh
meson setup target/cpp-release --buildtype=release
meson compile -C target/cpp-release
meson test -C target/cpp-release --print-errorlogs
python3 -B scripts/dev/compare_open.py target/release/paperbridge target/cpp-release/paperbridge-cpp
```

On macOS arm64, seven Catch2 cases passed (42 assertions). Room checked three
translation units without diagnostics. `otool -L` reported utf8proc, libc++ and
libSystem. The binary is not installed by Meson.

The comparison imports one synthetic text file with Rust, then alternates
Rust and C++ for five pairs. Each sample starts two processes, decodes JSON
and resumes from the first response's byte offset. Both pages matched the Rust
fixture in every pair. The C++ process had an empty home and no credentials.
A split UTF-8 offset, unavailable workspace and missing paper each returned
exit 1, empty stdout and the expected JSON error on stderr.

| Two-page workload | Mean ms | Sample SD ms |
| --- | ---: | ---: |
| Rust 2.5.0 | 18.866 | 0.483 |
| C++ candidate | 5.629 | 0.258 |

The candidate took 70.2% less time on this fixture. The 13.237 ms difference
exceeds the pooled sample SD (0.387 ms). This measures process startup and
one tiny cached read, not search or overall performance. Rust loads its normal
fixture configuration. The candidate takes an explicit corpus directory.

## Scope and open gates

```sh
target/cpp-release/paperbridge-cpp --json papers open --corpus DIR \
  --hit-id paperseed:64cb51ec4e8d --want fulltext --max-chars 4
```

Use an actual hit from the selected corpus. The example ID belongs to the test
fixture. This read-only slice accepts exact 12-digit lowercase hex cache IDs.
It reads a trusted local snapshot, caps each input file at 64 MiB and scans
the entire text per page. Metadata is a subset, not the Rust metadata contract.
The workspace namespace is recognized but unavailable. The original core build
predated search and providers. Its two production C++ translation units and
header added 341 lines without removing Rust. The full
comparison, net reduction and release cutover gates remain open.
