# C++ conformance and performance audit

2026-12-23. Scope: `src/app`, `src/cli`, `include/paperbridge` (11,853 lines).
Checked against `AGENTS.md` and the skills `cpp-clean-room-rewrite`,
`cpp-review`, `cpp-style` and `cpp-compile-and-runtime-perf`. The Release build
runs no model, so there is no inference path to tune. The optional Simeon title
reranker was not measured.

This is a partial rewrite: 36 of 49 commands have a C++ path. MCP parity is
102/114 (core) and 115/138 (full), unchanged by this audit.

## Clean-room gate

| Item | Result |
| --- | --- |
| Net-negative code | Not met before cutover. Rust is still the reference (53,470 lines with tests) and both trees exist. |
| Unconnected abstractions | None. A link with `-dead_strip` and a map removes no project function that lacks a caller, only copies already inlined or generated. |
| Old against new, 3+ alternating Release runs, same output | Done for start, search, open, import and MCP sessions. No benchmark: Zotero, Grimmory, providers, citations, `fetch`. |
| TLA+ with failing variants | Seven models pass, each with failing variants. Every variable is covered by an invariant or a property. `RouterPermits`, `McpCalls`, `LibraryPages`, `CorpusImport` and `BrowserTab` also check that work ends. `PdfChild` and `CacheIndex` check safety only. |
| Honest labels | Partial rewrite, stated above. |

## AGENTS.md

| Rule | Result |
| --- | --- |
| Config keys | `PAPERBRIDGE_API_BASE` and `PAPERBRIDGE_LOG_LEVEL` are ignored. C++ reads `PAPERBRIDGE_CLOUD_API_BASE`. Accepted on 2026-12-23: not carried over. |
| CI | `ci.yml` builds and tests Rust only. No job builds C++. |
| Legacy `ZOTERO_MCP_*` keys | Rust accepts them, C++ does not. Accepted on 2026-12-23: not carried over. |
| Test strategy | Config precedence: `policy.py`. Chunking, paging, `Backoff`, 304 and `If-Modified-Since-Version`: `mcp.py`. 429: `mcp.py`, `providers.py`, `writes.py`. Missing views: `grimmory.py`, `providers.py`. Found by searching the tests for each case, not by measuring coverage. |
| Design reviews | Earlier audits record reviews against `cli-design.md` ([CLI](cpp-cli.md), [import](cpp-import.md)) and `llm-interface.md` ([fetch](cpp-fetch.md), [parity](mcp-parity.md)). Not repeated here. No command, flag, schema or help text changed. |
| Live network | None in tests. The browser part of `fetch.py` (18 tests) was skipped: it needs `PAPERBRIDGE_TEST_CHROME`. |
| Lint with no warnings | Builds with `-Wall -Wextra -Wpedantic -Werror`. Stricter flags give 25 warnings: 19 sign, 4 precision, 2 shadowing. |
| Errors in production paths | No owning raw pointers. The catch-all handlers in curl callbacks report failure to curl. The one in the browser tab destructor ignores errors during cleanup. |

## Code

- `main()` in `src/cli/main.cpp` is about 580 lines with a cognitive complexity
  of 243. `addStructure` (109) and `call` (105) follow. Split `main()` before
  adding `config` and `completions`.
- clang-tidy: the reports of use after move, unchecked optionals and unsafe
  `getenv` were read and are not faults. Nothing in the program sets the
  environment. 44 parameters are copied where a reference would do.
- Thread sanitizer: 13 of 13 suites on the final code, no race. A deliberate
  race was reported by the same setup.
- Address and undefined-behavior sanitizers: clean on the final code for every
  suite and the MCP schema check.

## Changes

| Change | Workload | Before | After | Rust |
| --- | --- | --- | --- | --- |
| `readPage` counts ASCII in 8-byte words | MCP open, 4 MB text | 7.36 ms | 2.44 ms | 1.25 ms |
| Import reuses its first merge if the manifest did not change | import, 10,000 papers, CPU | 159 ms | 86 ms | 40 ms |
| `papers open` with a complete ID skips the lookup | open, 10,000 papers, CPU | 69 ms | 38 ms | 22 ms |

The first gain is for text that is mostly ASCII. Other characters still go
through utf8proc one at a time.

Checks on the changes:

- `readPage` matches a character-by-character count at every offset of a mixed
  text (6,642 assertions in the suite).
- `test_keeps_a_change_made_while_waiting` changes the manifest while an import
  waits for the lock. It fails if the second merge is removed.
- `papers open` and `quote` gave the same output before and after in 176 runs.
  With a damaged manifest, 148 of 160 runs were the same. The other 12 have an
  unrelated record with a numeric ID: the command used to refuse every paper and
  now opens the right one or reports `not_found`, as MCP does.

Medians: 240 calls for MCP open, 6 processes for the others. Arms alternate.
Other programs were using the machine, so import and `open` quote CPU time.

## C++ against Rust after the changes

| Workload | Rust | C++ |
| --- | --- | --- |
| MCP start to `initialize` | 11.7 ms | 8.1 ms |
| `papers search`, 300 papers, CPU | 7.8 ms | 7.6 ms |
| `papers open`, 4 MB text, CPU | 9.1 ms | 8.7 ms |
| MCP search, 300 papers | 0.66 ms | 1.84 ms |
| MCP search, 10,000 papers | 17.0 ms | 39.1 ms |
| MCP open, 10,000 papers | 13.5 ms | 26.2 ms |
| Peak memory, `papers open`, 4 MB text | 15.4 MiB | 13.0 MiB |
| Binary | 16.9 MB | 3.4 MB |

The release build links utf8proc, blake3 and pugixml statically and needs only
macOS system libraries: 2.5 MB. See [the install](cpp-install.md).

These numbers are from before the server kept the rows of `corpus.json`.

## Rows kept between calls, 2026-12-23

C++ parsed `corpus.json` on every call. A server now keeps the parsed rows and
uses them again while the file's device, inode, size, modification time and
change time are the same. A file that changed in the last 2 seconds is always
read again, because two writes in one clock tick can look alike.
`test_a_server_sees_every_change` writes in place, by rename and with an old
modification time.

| Median MCP call | Rust | C++ before | C++ now |
| --- | --- | --- | --- |
| Search, 300 papers | 1.51 ms | 2.55 ms | 1.50 ms |
| Open 4 MB text, 300 papers | 1.85 ms | 3.55 ms | 2.40 ms |
| Search, 10,000 papers | 15.8 ms | 35.3 ms | 13.1 ms |
| Open 4 MB text, 10,000 papers | 12.6 ms | 25.3 ms | 1.9 ms |

300 papers: 240 calls, `profile_compare.py`. 10,000 papers: 60 calls, one record
copied 10,000 times, indexes rebuilt by each program, same results from all three.
Other programs were using the machine. The first call of a session still reads the
file: search took 38.8 ms at 10,000 papers, Rust 20.0 ms.

The test fails if the check of the file is removed, and if the change time is left
out. The server runs one call at a time, so calls do not share the rows at the
same moment.

Broad queries can return different papers, not only a different order. Each
source gives its best 10 by default. Rust picks them with BM25F, C++ by match
kind, title length and ID. Accepted on 2026-12-23. See [the index audit](cpp-index.md). The timed query
has one answer in both.

## Compiler settings

| Setting | Result | Decision |
| --- | --- | --- |
| `-O2` instead of `-O3` | No difference | Keep `-O3` |
| ThinLTO | 2.6 MB binary, MCP search 13%, 17% and 20% faster in three runs, others within noise | Use for release |
| ThinLTO, dead strip and `strip -x` | 2.1 MB, same speed as ThinLTO | Use for release |
| Precompiled JSON header | Clean build CPU 62 s to 50 s, wall 9.3 s to 8.6 s | Not adopted: hides missing includes, `main.cpp` (6.3 s) sets the wall time |
| Homebrew include flags from the shell | Same binary size | No action |
| PGO, `NDEBUG` | Not measured. `NDEBUG` in Meson also turns off library hardening | Open |

## Repeat

```sh
python3 scripts/dev/profile_compare.py rust=target/release/paperbridge \
  cpp=target/cpp-release/paperbridge-cpp --reference target/release/paperbridge
```

Run it with only loopback network access. It alternates the programs, compares
their output and refuses to time a workload whose output differs.

## Raw results

Apple M4 Max. `base` is C++ before the changes, `final` is after. Load average
was 41 at the start of this run. Wall ranges are wide for that reason.

```text
version                    rust       n=12   median    10.24 ms  range    6.43-  15.68  cpu     4.40 ms  peak     6.15 MiB   1.00x
version                    base       n=12   median    11.15 ms  range    9.54-  16.34  cpu     5.08 ms  peak     6.67 MiB   0.92x
version                    final      n=12   median     9.82 ms  range    8.20-  15.91  cpu     4.93 ms  peak     6.64 MiB   1.04x
open large, first page     rust       n=12   median    19.96 ms  range   13.67-  39.57  cpu     9.13 ms  peak    15.38 MiB   1.00x
open large, first page     base       n=12   median    28.65 ms  range   23.64-  33.73  cpu    15.50 ms  peak    13.25 MiB   0.70x
open large, first page     final      n=12   median    19.01 ms  range   15.61-  25.38  cpu     8.72 ms  peak    12.98 MiB   1.05x
open large, last page      rust       n=12   median    21.58 ms  range   12.52-  30.98  cpu     9.00 ms  peak    15.37 MiB   1.00x
open large, last page      base       n=12   median    27.76 ms  range   20.08-  42.95  cpu    14.96 ms  peak    13.23 MiB   0.78x
open large, last page      final      n=12   median    21.90 ms  range   16.90-  28.57  cpu     9.54 ms  peak    13.02 MiB   0.99x
title search               rust       n=12   median    16.20 ms  range   12.25-  24.16  cpu     7.76 ms  peak    11.97 MiB   1.00x
title search               base       n=12   median    14.38 ms  range   10.89-  18.13  cpu     7.53 ms  peak     9.51 MiB   1.13x
title search               final      n=12   median    15.06 ms  range   11.14-  18.99  cpu     7.56 ms  peak     9.54 MiB   1.08x
import                     rust       n=12   median   119.35 ms  range   42.50- 163.82  cpu    13.55 ms  peak    11.70 MiB   1.00x
import                     base       n=12   median   161.74 ms  range   70.73- 242.75  cpu    22.05 ms  peak    11.50 MiB   0.74x
import                     final      n=12   median   157.47 ms  range  130.92- 222.78  cpu    18.28 ms  peak    11.09 MiB   0.76x
mcp start to initialize    rust       n=6    median    11.70 ms  range   11.05-  12.16   1.00x
mcp start to initialize    base       n=6    median     8.27 ms  range    7.37-   8.63   1.42x
mcp start to initialize    final      n=6    median     8.05 ms  range    7.12-   8.66   1.45x
mcp open large             rust       n=240  median     1.25 ms  range    1.10-   1.82   1.00x
mcp open large             base       n=240  median     7.36 ms  range    6.70-   8.90   0.17x
mcp open large             final      n=240  median     2.44 ms  range    2.12-   5.36   0.51x
mcp title search           rust       n=240  median     0.66 ms  range    0.59-   1.29   1.00x
mcp title search           base       n=240  median     1.83 ms  range    1.60-   2.62   0.36x
mcp title search           final      n=240  median     1.84 ms  range    1.60-   3.10   0.36x
```

Larger libraries, medians of 6 processes or 11 calls. `cpp` is after the changes.

```text
1000 papers, manifest MB 0.6
  search  {'rust': 'wall 19.0 cpu 9.3 peak 12 MiB', 'base': 'wall 16.9 cpu 9.7 peak 11 MiB', 'cpp': 'wall 14.0 cpu 9.8 peak 11 MiB'}
  open    {'rust': 'wall 22.2 cpu 9.0 peak 12 MiB', 'base': 'wall 27.1 cpu 12.3 peak 11 MiB', 'cpp': 'wall 25.7 cpu 9.3 peak 11 MiB'}
  import  {'rust': 'wall 168.2 cpu 17.0 peak 14 MiB', 'base': 'wall 177.0 cpu 27.2 peak 16 MiB', 'cpp': 'wall 65.9 cpu 16.7 peak 14 MiB'}
  mcp search_papers {'rust': 'first 2.5 then 1.8 ms', 'base': 'first 5.4 then 4.5 ms', 'cpp': 'first 5.3 then 4.3 ms'}
  mcp open_paper {'rust': 'first 1.9 then 1.4 ms', 'base': 'first 3.6 then 2.9 ms', 'cpp': 'first 3.3 then 2.9 ms'}
10000 papers, manifest MB 6.2
  search  {'rust': 'wall 37.3 cpu 25.5 peak 29 MiB', 'base': 'wall 51.3 cpu 42.8 peak 35 MiB', 'cpp': 'wall 54.8 cpu 43.5 peak 35 MiB'}
  open    {'rust': 'wall 31.4 cpu 21.8 peak 29 MiB', 'base': 'wall 89.3 cpu 68.7 peak 32 MiB', 'cpp': 'wall 50.9 cpu 37.6 peak 32 MiB'}
  import  {'rust': 'wall 200.3 cpu 40.3 peak 47 MiB', 'base': 'wall 256.0 cpu 159.2 peak 57 MiB', 'cpp': 'wall 169.2 cpu 85.6 peak 62 MiB'}
  mcp search_papers {'rust': 'first 19.2 then 17.0 ms', 'base': 'first 42.5 then 40.2 ms', 'cpp': 'first 43.4 then 39.1 ms'}
  mcp open_paper {'rust': 'first 14.3 then 13.5 ms', 'base': 'first 29.6 then 26.3 ms', 'cpp': 'first 29.1 then 26.2 ms'}
```

## Search order, 2026-12-23

C++ differs from Rust on purpose. A phrase of two or more words found inside a
paper ranks above a title with only some of the words. The hit still reports
`match.kind` `weak`, as other body hits do. `tests/cpp/discovery.py` covers it.
