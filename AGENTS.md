# paperbridge — Agent Instructions

## Project Overview

paperbridge is a lightweight Rust MCP + CLI bridge for searching and retrieving Zotero library content for LLM workflows.

Primary goal for v1:
- make it easy to find items, fetch PDF/full-text content, and hand the resulting text to Vox

Boundary with Vox:
- keep Vox integration shallow
- do not tightly couple transport/session/state between paperbridge and vox
- paperbridge returns clean text/chunks; callers choose when/how to call Vox

## Build & Test

```bash
cargo check                   # type-check only
cargo test                    # run all tests
cargo clippy -- -D warnings   # lint — must pass with zero warnings
cargo fmt --check             # formatting gate
cargo check --tests           # compile test targets
```

The first three must pass cleanly before submitting changes.

## Architecture (Component-Oriented)

| Module | Purpose |
|--------|---------|
| `main.rs` | Entry point, config loading, MCP startup |
| `cli.rs` | Clap CLI parser (`serve`, `query`, `collections`, `read*`, `config`) |
| `server.rs` | MCP tool handlers and response mapping |
| `service.rs` | Shared application service used by MCP tools and standalone CLI |
| `zotero_api.rs` | Typed Zotero Web API client (auth, pagination, retries/backoff) |
| `models.rs` | DTOs for Zotero responses + MCP output models |
| `pdf.rs` | Attachment/PDF retrieval helpers and text extraction orchestration |
| `chunking.rs` | Deterministic long-text chunking for read-aloud workflows |
| `config.rs` | TOML config + env overrides (`PAPERBRIDGE_*`, legacy `ZOTERO_MCP_*`) |
| `error.rs` | `thiserror`-based error enum and user-safe conversion |
| `lib.rs` | Re-exports for tests/support code |

## MCP Tool Scope (v1)

Keep scope tight and practical:

- `search_items` — metadata search (title/creator/year/tag/collection)
- `list_collections` — collection discovery (top-level or all)
- `get_item` — item metadata + child attachment references
- `get_item_fulltext` — indexed full-text for attachment when available
- `get_pdf_text` — fetch/extract text from target PDF attachment
- `prepare_vox_text` — return normalized chunks ready for Vox `say`
- `prepare_item_for_vox` — choose best attachment for an item and return Vox-ready chunks
- `prepare_search_result_for_vox` — query, select result, and return Vox-ready chunks

Notes:
- `prepare_vox_text` returns text payload/chunks only; it should not call Vox directly
- direct Zotero write operations are out of scope for initial release

## Code Conventions

- **Edition 2024**
- **Visibility**: prefer `pub(crate)` over broad `pub`
- **Errors**: central crate-specific error enum using `thiserror`
- **Clippy**: treat all warnings as errors (`-D warnings`)
- **Tests**: inline `#[cfg(test)] mod tests` where practical; use dedicated integration tests for HTTP behavior
- **Comments**: add only when needed for non-obvious logic
- Avoid `unwrap()`/`expect()` in production paths; surface actionable errors

## CLI Design Methodology

CLI surface changes — new commands, renamed flags, error copy, help text,
aliases — must be reviewed against [docs/design/cli-design.md](docs/design/cli-design.md).
The required-review checklist in that document applies to every PR that
touches `src/cli.rs`, user-visible error output, `docs/skill.md`,
or the README command examples. The skill content is also embedded in the
`paperbridge serve` MCP server as prompt `paperbridge_skill`, so changes
to the skill reach both repo contributors and connected hosts.

## LLM / Agent Interface

MCP tool schemas, search/list JSON envelopes, source wire names, compact vs
full hit shapes, and discover→read execution (`open_paper`, fulltext
truncation) must be reviewed against
[docs/design/llm-interface.md](docs/design/llm-interface.md).
Implementation status and acceptance checks live in
[docs/design/llm-interface-tasks.md](docs/design/llm-interface-tasks.md).

## Config Precedence

1. Compiled defaults (`Config::default()`)
2. TOML file (`$XDG_CONFIG_HOME/paperbridge/config.toml`)
3. Environment variables (`PAPERBRIDGE_*`)

Expected keys:

- `PAPERBRIDGE_API_KEY`
- `PAPERBRIDGE_LIBRARY_TYPE` (`user` or `group`)
- `PAPERBRIDGE_USER_ID`
- `PAPERBRIDGE_GROUP_ID`
- `PAPERBRIDGE_API_BASE` (default `https://api.zotero.org`)
- `PAPERBRIDGE_LOG_LEVEL`

## Testing Strategy

- Unit tests for:
  - query construction
  - config parsing/precedence
  - chunking behavior and edge cases
  - error mapping
- Integration tests (mock HTTP server) for:
  - pagination
  - rate limiting/backoff (`429`, `Backoff`, `Retry-After`)
  - conditional requests (`If-Modified-Since-Version`, `304`)
  - missing full-text / attachment paths
- No live Zotero API calls in CI

## CI Expectations

CI should run at minimum:

- `cargo fmt --check`
- `cargo clippy -- -D warnings`
- `cargo check --tests`

Prefer also running full `cargo test` in CI when runtime is acceptable.

## Known Limitations (Initial)

- API throughput and availability are constrained by Zotero rate limits
- Some attachments may not have indexed full-text content
- OCR quality is external to this project (depends on source PDFs / Zotero indexing)
- Vox handoff is intentionally decoupled; playback lifecycle remains in Vox/client layer

## YAMS Multi-Agent Coordination Protocol (CAS + TTL)

**YAMS (`project=paperbridge`) is the shared coordination plane for multi-agent and swarm work.** Check YAMS before duplicating searches, audits, or experiments (`yams search "<query>" --metadata "project=paperbridge" --limit 10`; `yams list --latest-per-name --format json --show-metadata --metadata "project=paperbridge"`), and always hydrate selected hits with `yams cat --hash <hash>`.

All swarm and parallel subagent workers MUST use these four race-free YAMS primitives:

1. **Atomic Slice Leases (zero duplicate work):** Claim a slice before starting (`--if-not-exists --ttl 30m`). On `Conflict`, another agent holds an unexpired lease—pick an unclaimed slice:
   ```bash
   printf 'owner=%s slice=%s scope=%s\n' "$OWNER" "$SLICE" "$SCOPE" | yams add - \
     --name "slice:paperbridge:$SLICE" --if-not-exists --ttl 30m --global --hash-only \
     --metadata "project=paperbridge,task=$TASK,phase=start,owner=$OWNER,source=note,status=open"
   ```
2. **Optimistic CAS Coordination Board (`board/paperbridge-active`):** Read the current board head (`yams list --latest-per-name --format json --show-metadata --metadata "project=paperbridge"` + `yams cat --hash <head>`), merge updates, and write back atomically:
   ```bash
   printf '%s\n' "$UPDATED_BOARD" | yams add - \
     --name "board/paperbridge-active" --expect-hash "${HEAD:-none}" --global --sync --hash-only \
     --metadata "project=paperbridge,task=$TASK,phase=checkpoint,owner=$OWNER,source=note,status=open"
   ```
   On `Conflict`, re-read the new head, merge, and retry. Inspect deltas with `yams diff "board/paperbridge-active"`.
3. **Verified Durable Findings & Non-Fixes:** Store audits, benchmarks, decisions, and ruled-out hypotheses in YAMS (`project=paperbridge,task=...,phase=checkpoint|complete,owner=...,source=research|evidence|decision|benchmark,status=open|corroborated|ruled_out`) and verify durability with `yams cat --hash <returned-hash>`.
4. **Atomic Corroboration / Status Flip (stop pile-ons):** Enforce a 2-agent corroboration cap (1 discoverer + 1 corroborator):
   ```bash
   yams update --hash <finding-hash> --expect-meta status=open \
     --metadata "status=corroborated" --metadata "corroborated_by=$OWNER"
   ```
5. **Single-Writer Isolation:** Parallel editing workers use isolated worktrees (`workspace:"share"` / `git worktree`), never run concurrent builds against the same build directory, and designate a single writer for canonical files and runtime profiling/benchmark runs.
