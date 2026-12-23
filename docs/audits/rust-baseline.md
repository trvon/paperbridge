# Rust reference boundary

Reference: `eb22219`, paperbridge 2.5.0. Compare processes through argv, exit
status, stdout, stderr and newline-delimited MCP messages. Rust types and
private helpers are not the C++ interface.

## Caller inventory

`git grep -l` over tracked `*.rs` files gave these reference counts. They
measure files containing a symbol, including declarations and inline tests,
not runtime calls or downstream consumers.

| Symbol | Files | Boundary |
| --- | ---: | --- |
| `PaperbridgeService` | 6 | `src/{main,server,service,fetch/mod}.rs`, `tests/{fetch_cdp,golden_outputs}.rs` |
| `PaperbridgeServer` | 2 | `src/{main,server}.rs` |
| `CARGO_BIN_EXE_paperbridge` | 3 | `tests/{cli_errors,cli_fetch,mcp_contract}.rs` |

`src/main.rs:1849` assembles the service. `src/main.rs:1873` selects the
server profile. Public CLI usage and compatibility routes are recorded in the
[feature inventory](2026-12-22-feature-map.csv). Check the inventory against
the built binary, not an installed version.

## Contract owners

| Boundary | Reference tests | Preserve |
| --- | --- | --- |
| CLI | `tests/cli_surface.rs`, `tests/cli_errors.rs` | Visible groups, hidden routes, parse errors, JSON stderr, redaction |
| MCP | `tests/mcp_contract.rs` | Initialization, profile restrictions, schemas, bounded errors, page offsets |
| Zotero | `tests/golden_outputs.rs`, `tests/golden/` | Seven response fixtures, including attachments and Vox handoff |
| Access | `tests/cli_fetch.rs`, `tests/fetch_cdp.rs` | Browser selection, explicit side effects and refusal paths |
| Graph | `tests/citations.rs` | Cursor generations, budget, fallback, edge identity and pagination |
| Storage | `tests/paperseed_api.rs` | Local corpus API |
| Output size | `tests/output_efficiency.rs` | Response budgets |

## Replay

```sh
cargo build --release --locked --bin paperbridge
python3 scripts/dev/check_rewrite.py --cli target/release/paperbridge
python3 scripts/dev/reference_contract.py target/release/paperbridge
```

`reference_contract.py` builds a new temporary home and one-document Paperseed
corpus per run. It uses a dummy account and loopback API base to satisfy Rust
startup, disables YAMS and automatic downloads, and requests cache-only search.
The fixture isolates the configured read path from the empty-home regression.

`tests/fixtures/research-contract.json` stores CLI and core MCP search and open
responses, a CLI continuation, the invalid-view RPC code, prompt names, and
per-tool SHA-256 digests of the sorted-key JSON array of input schema, output
schema and annotations. Tool descriptions outside those fields are not compared.
`--record` creates a missing fixture only after three matching runs. Review
contract changes before replacing the fixture.

Timing covers two fresh CLI processes: search, decode, open the returned ID,
and decode the first four characters. Corpus import, continuation and MCP
checks are outside the timer. `Café` consumes five UTF-8 bytes. Concatenating
both pages must reproduce the fixture. `--candidate PATH` alternates binaries
for at least three pairs, requiring exact fixture equality for both. This is a
small read workload, not a full subsystem comparison.

## Verification and remaining gaps

Rust gates passed: `cargo fmt --check`, `cargo check --locked`,
`cargo check --locked --tests`, `cargo clippy --locked -- -D warnings` and
`cargo test --locked --quiet` (652 passed, 0 failed, 10 ignored). The ignored
tests are not counted as verified.

On macOS arm64, `check_rewrite.py --cli target/release/paperbridge` matched
49 distinct visible leaves and resolved 16 compatibility paths. Four empty-home
checks reproduced the Zotero gate. Running the Rust binary as `--candidate`
failed on `status` as intended. Passing `discovery` without prerequisites also
failed. Both Python scripts passed `ruff check`.

With `--json`, invalid search limits (`0`), unknown search sources and unknown
open views exited 2 with plain stderr. Empty-home `status` exited 1 with JSON
stderr. All four left stdout empty. Preserve the distinction in compatibility
tests unless an interface decision explicitly changes it.

Five additional Release replays matched the fixture. Search plus open took
24.008 ± 2.090 ms (mean ± sample SD). Rust checks ran concurrently. This is a
smoke measurement, not evidence of a speedup or a cutover threshold.

This baseline does not establish provider ranking parity, interactive prompt
costs, live provider access, Grimmory behavior, write safety or upgrade safety.
Help checks are not execution tests. Schema digests detect changes but cannot
validate unexercised tool behavior. Characterize each affected branch with
fixtures before replacing its implementation. No C++ pair was measured.

## Handoff constraints

A CLI process owns one request. An MCP process serves multiple requests under
one profile. A search result must outlive both processes through its identifier,
not a borrowed handle. The corpus owns stored bytes. A read must not require a
Zotero write capability. Keep transport mapping outside the service. No lock
or callback ordering can be inferred from wire captures; verify those at each
stateful implementation boundary. Bound response sizes, waits and process
lifetime. Count failed requests as outcomes, not missing benchmark samples.
