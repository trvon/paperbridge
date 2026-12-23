# CLI outcome audit

All 49 commands of the Rust 2.5.0 release build and the C++ candidate, run on
2026-12-23. [Feature map](2026-12-22-feature-map.csv) has one row per command.
The findings below describe the binaries before the cleanup. The
[cleaned-up C++ CLI](cpp-cli.md) follows from them.

```sh
python3 -B scripts/dev/cli_audit.py target/release/paperbridge
python3 -B scripts/dev/cli_journeys.py target/release/paperbridge
# C++: use its path and add --seeder target/release/paperbridge
```

`serve` was run only from an empty home here; the MCP suites cover the rest.
The other 48 ran from an empty home, from a configured home with one stored
paper, and 34 of them with a likely mistake. Zotero, DevTools, Chrome, npm and
the default browser were local stand-ins. Outside connections were blocked, so
`resolve-doi`, `refs`, `cited-by`, `related`, `fetch` and external search were
checked for their failures, not their results.

One operation is a submitted command, a prompt answer or a file written by hand.
A lookup counts when only Paperbridge knows the value. Sign-in and waits are
separate.

## Summary

| | Rust | C++ |
| --- | ---: | ---: |
| Commands present | 49 | 7 |
| Work from an empty home | 8 | all but `reindex` and `open`, which need a stored paper |
| Take 1 / 2 / 3 operations when configured | 31 / 13 / 5 | - |

Present in C++: `serve`, `status`, `papers search`, `papers open`, and
`paperseed corpus status`, `import` and `reindex`. All differ from Rust in some
way. Earlier notes said 48 commands were missing. The count is 42.

## Core jobs

| Job | Rust | C++ now | Target |
| --- | ---: | ---: | ---: |
| Local file to text, empty home | 5, or 7 following the messages | 4 | 3 |
| Topic to text, stored paper | 2 | 2 | 2 |
| Topic to page-anchored quote | 2, or 3 if the hit ID is tried first | - | 2 |
| Library item to Vox chunks | 2 | - | 2 |
| Rename a library item from its title | 4 | - | 2 |
| Login name to working configuration | 2 | - | 1 |

- Local file, Rust: `config set user_id`, `config set paperseed_enabled true`,
  `import`, `search`, `open`. The extra two are the refused import and the empty
  search.
- Local file, C++: `import`, `reindex`, `search`, `open`.
- Rename: `library query`, `papers open` for the version, write JSON,
  `item update`.

## Fix or avoid first

1. `item update` sends a `PUT` with only the given fields. The fixture then
   loses DOI, creators, tags and collections, and Rust reports an error.
   `item create` also reports an error after saving, so a retry makes a
   duplicate. Both depend on our reading of the Zotero API and are not confirmed
   against the live service. C++ MCP writes keep other fields.
2. `corpus remove` deletes the path stored in the record. In a copied corpus it
   deleted the original corpus's file and left the copy's. C++ must derive the
   path from the hash, as its replacement code does.

## Reachability

- 41 commands stop without a Zotero `user_id`. About 30 do not need Zotero,
  including `skill`, `update`, `browser` and all of `paperseed`. Any number
  satisfies the check.
- The refusal suggests `config doctor`, which suggests `config doctor --setup`,
  which does not ask for the ID and fails again. `config init --interactive`
  asks 11 questions.
- With `paperseed_enabled = false`, the default, `corpus import` succeeds but
  `papers search --cache only` returns no hits and no reason. `papers open`
  calls the stored paper missing. `corpus query` finds it.
- `refs`, `cited-by` and `related` exit 0 with no hits when every source fails.
  Only `diagnostics` shows it.
- C++: `import` does not index, and the empty search does not say so.

## Cohesiveness

- Search returns `hit_id`. `papers open` accepts it. `papers structure`,
  `query` and `skill`, `corpus show` and `remove`, and `seed` need the
  12-character `paper_id` from inside the hit. The first three send any other
  value to Zotero: a 404, or a wait of over 30 s if Zotero is unreachable.
- The same identifier is `--key`, `--paper-id`, `--hit-id` or an argument,
  depending on the command. `refs` takes a bare DOI, `resolve-doi` needs
  `--doi`. `papers search` takes a bare query, `library query` does not.
- `library read-search` says it searches the library but used a stored paper and
  did not contact Zotero.
- Suggested commands `paperseed corpus query` and `paperseed corpus import` lack
  `paperbridge` and do not run. Many errors suggest only `paperbridge --help`,
  and all JSON errors name an MCP tool.
- A stale version is `HTTP 412` with no advice to read the item again. The CLI
  design requires that hint.
- `papers fetch` with a bad DOI writes both a result and an error, and marks the
  error retryable.
- `config init`, `config set` and `update` ignore `--json`. Argument errors are
  never JSON.
- `papers open --want metadata` cannot be edited and passed to `item update`:
  the creators have a different shape.
- The 16 hidden aliases were due for removal in 0.4.0. The release is 2.5.0.
- Of 290 documented command lines checked, none names a missing command.
- C++: a missing command says "A subcommand is required" and exits 106. Rust
  exits 2.

## Optimization

- `item update KEY --title NEW` could read the version and write in one step,
  replacing the lookup and the JSON file. Keep the version check.
- `config resolve-user-id` prints the ID but does not save it.
- `import` in C++ can update the index, as Rust does.

Keep: the license check in `seed create`, explicit versions for `delete`, and
sign-in done by the person in the browser.

## Proposed order for C++

1. Local jobs, no Zotero: `corpus list`, `show`, `remove`, `query`, `export`,
   `ingest`; `papers structure`, `query`, `skill`; `seed`; `skill`;
   `completions`. One identifier parser for all of them. Index on import.
2. `config` and `status`, with provider checks only where a provider is used.
3. `library`, `item` and `collection`, over the existing MCP code.
4. `resolve-doi`, `refs`, `cited-by`, `related`, `access`, `fetch`, `browser`.
5. `update` and install, with the release work.

The citation store and holdings lookup belong to step 4, hybrid writes to
step 3.

## Decisions

Made by the user on 2026-12-23: a cleaner CLI is fine if every outcome stays, and
the skill file must follow. Overlapping commands are merged. The 16 flat aliases
are not ported.
