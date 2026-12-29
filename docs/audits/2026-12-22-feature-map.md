# CLI outcome baseline: Paperbridge 2.5.0

[Inventory](2026-12-22-feature-map.csv) · [Migration stages](../design/rewrite-stages.md)

Built `eb22219` on macOS with `cargo build --locked --bin paperbridge`.
The installed 2.3.0 binary and earlier 2.4.0 debug build are not the baseline.

The counts below came from help text. The [2026-12-23 audit](2026-12-23-cli-outcomes.md)
ran every command and replaced the CSV counts.

## Counting rule

Start in a shell with inputs prepared, permissions granted and required services
available. One submitted command is one operation. A prompted answer, manual
selection or additional command adds one. Network and extraction waits are
separate. The 49 visible leaf commands each take one invocation under those
conditions. The CSV records Clap usage, not executable examples. Sixteen hidden
routes are compatibility entry points, not additional outcomes. Help and version
are controls. `area` names the owning migration task, not all dependencies.

These are lower bounds from help, not end-to-end timings or proof of success.
The checker traverses built help, compares usage and resolves hidden paths. It
does not exercise writes, every flag combination, or interactive setup. Capture
those branches and their recovery costs before accepting the baseline task.

## Reachability

Starting with an empty home and no environment credentials, all four commands
below returned `missing_configuration` requiring a Zotero `user_id`. The
suggested setup is unrelated to the local task. None resumed automatically.

```sh
paperbridge --json status
paperbridge --json paperseed corpus status
paperbridge --json papers search sample --cache only
paperbridge --json papers open --hit-id paperseed:sample
```

Target: report readiness, report empty storage, return an empty page, and
return a local lookup error respectively. Validate provider settings only when
the chosen operation needs that provider. This is an intentional change, not
a Rust parity target.

## Cohesiveness and cost

- From a topic to text: `papers search TOPIC`, choose a hit, then
  `papers open --hit-id ID --want fulltext`. Three human operations or two
  agent calls with automatic selection. Opening metadata alone is not reading.
- From a known ID to text: one invocation. Preserve direct open. For snippets,
  `papers query --key` expects a different identifier. Check whether each hit
  can reach the requested evidence without manual key translation.
- `library read-search` combines selection and speech preparation in one call
  but defaults to the first result. Preserve explicit selection for ambiguous
  research results. Do not optimize away access checks or write preconditions.
- `papers search`, `library query` and `paperseed corpus query` overlap but have
  different scope. Test local-only policy before consolidating entry points.

## Reproduce

```sh
python3 scripts/dev/check_rewrite.py --cli target/debug/paperbridge
python3 scripts/dev/check_rewrite.py baseline core policy
```

The second command simulates accepted dependencies, not actual progress. Use
`--candidate PATH` to test the proposed cold-start behavior separately. The
candidate must retain these routes or supply a reviewed compatibility change.
