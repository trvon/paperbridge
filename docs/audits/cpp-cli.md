# C++ command line

A smaller command set with the outcomes of Rust 2.5.0. The
[feature map](2026-12-22-feature-map.csv) gives the C++ path for each Rust
command in `cpp_path` and the differences in `cpp`.

## State

48 of 49 Rust commands have a C++ path. Missing: `update`, which belongs to the
release work: run now, it would put the Rust version back. These outcomes of present
commands are also missing:

- `papers search`: `--log-yams`, `--audit-jsonl`
- `papers refs`, `cited-by`, `related`: the stored citation graph, `--refresh`
- `papers access`: holdings lookup
- DOI lookup: `oa_pdf_url`
- `item`, `collection`: hybrid mode
- `status`: a live check that Zotero answers

## Commands

| Group | Commands |
| --- | --- |
| top level | `serve`, `status`, `skill`, `completions` |
| `browser` | `start`, `status`, `stop` |
| `config` | `init`, `get`, `set`, `unset`, `check`, `path`, `snippet` |
| `papers` | `search`, `open`, `quote`, `check`, `skill`, `list`, `add`, `remove`, `export`, `share`, `reindex`, `status`, `refs`, `cited-by`, `related`, `access`, `fetch`, `download` |
| `library` | `search`, `collections`, `read` |
| `item` | `create`, `update`, `validate`, `delete` |
| `collection` | `create`, `update`, `delete` |

- A damaged record in `corpus.json` never blocks the others. Reads skip it, writes
  keep it unchanged, and `papers list`, `papers status` and `papers export` count
  it as `damaged_records`. A file that is not JSON, or has no `papers` array, is
  still `invalid_corpus`.
- Commands that take an ID accept a hit ID, a stored ID or its unique prefix, a
  DOI, an arXiv ID or an ISBN. A stored paper is tried first. An unknown stored ID
  never becomes a Zotero request.
- `papers`, `library`, `item` and `collection` run the MCP tool code in process,
  so limits and permissions are the same.
- `open` prefers the stored copy. `check` always asks Crossref and OpenAlex, so a
  later retraction shows up. `check --bibtex` prints a notice on stderr.
- `add` updates the search index after the paper is saved. If that fails, the
  paper stays, the exit status is 0 and JSON has `"indexed": false`.
- `quote` treats any white space as one space. Rust does not find a phrase that
  wraps over a line.
- C++ now keeps page breaks in new PDF text, so quotes have page numbers
  (tested with a real two-page PDF). Text stored earlier has none and counts as one page.
- `item update KEY` reads the version if none is given. `delete` needs it.
- Usage errors exit 2. Failures exit 1 with `error`, `reason`, `retryable`, `try`.

## Settings

- `config init` reads an API key from a hidden prompt, `--key-file` or the saved
  setting, asks Zotero for its user ID and saves both. It replaces
  `resolve-user-id`, which printed the ID without saving it. Rust's `init`
  wrote a file of defaults. C++ needs no such file.
- `config check` replaces `validate` and `doctor`. It passes without Zotero, uses
  no network, and exits 1 if it finds a problem. Settings that C++ does not read
  are a note.
- `config set` checks the value and changes only that text in the file: comments,
  other settings and a symbolic link stay. The file becomes private (0600). On
  macOS the file in use is changed, also in the older location.
- Keys and private addresses are masked in `get`. `set KEY -` reads standard input,
  so a key does not reach the shell history.
- A key is sent only to `api.zotero.org`. Rust's `--api-base` has no equivalent.
- With a damaged `config.toml`, `path`, `check` (which names the line), `snippet` and
  `completions` work. `get`, `set`, `unset` and `init` refuse and change nothing.

## Browser

- `browser start` runs Chrome on its own profile, by default
  `~/.local/share/paperbridge/chrome-profile`, or the older macOS location if that
  exists. It finds Chrome in `/Applications`. Rust tried only Linux names.
- It passes `--restore-last-session`. Rust writes `restore_on_startup` to the profile.
  With Chrome on macOS that did not keep a session cookie over a restart, and the
  flag did. No file of the profile is edited. One start without the flag loses the
  cookie, so this profile must always be started with `browser start`.
- `browser stop` closes a browser only if the process it reports holds the profile's
  lock. Any other browser is left alone. If Chrome does not end in 15 s the status is
  `not_stopped` and the command exits 1.
- `browser status` counts the cookies for the gateway host. Names and values are
  dropped unread. Without a gateway it does not ask for cookies.
- All three need `allow_browser` and connect to this machine only. The user's own
  Chrome profile is refused. Chrome does not get `PAPERBRIDGE_*` variables.
- `--profile` is now `--profile-dir`. `browser_command` is not read: use `--chrome`.

Tested with a stand-in and with Chrome on macOS on a temporary profile, headless and
once in a window (`tests/cpp/browser.py`, `PAPERBRIDGE_TEST_WINDOW=1`). Not tested: a
real sign-in, the real keychain, Linux.

## Fetching and opening

- `papers fetch --doi-file` prints one line per paper, as JSON with `--json`, and exits
  1 unless all were fetched. It stops if no browser answers. Rust goes on.
- After a sign-in page, later papers with the same route host are not opened. For a
  route through `doi.org` the publisher's host from Crossref counts.
- Ctrl-C closes the tab and a Chrome that the command started. A second one ends the
  program at once.
- `--out` never replaces a different file. A stored PDF is copied without a visit.
- `--launch-browser` closes only a Chrome that it started. One with a window stays
  open on a sign-in page.
- `papers access` opens nothing unless `--open` or `--browser PROGRAM` is given. Rust
  opens by default. The program gets the link as its only argument. `$BROWSER` and
  `%s` are not used.

## Completions

`paperbridge completions bash|fish|zsh` prints a script made from the parsed
command tree, so it cannot miss a command. `tests/cpp/completions.py` runs it in
real shells: bash 3.2 and zsh here, fish 4.6 in a container. Rust also had
PowerShell and Elvish. They were not carried over because they could not be tested.

## Old names

`src/cli/console.cpp` maps `paperseed ...`, `papers structure`, `papers query`,
`papers resolve-doi`, `library query`, `library read-search` and ID flags such as
`--key` to the new form. They are not in the help. Without `--json` they print the
new name on stderr. JSON has the new shape, so scripts that read `corpus list` or
`papers query` output need changes. Remove the table one minor release after the
switch.

## Core jobs

| Job | Rust | C++ before | C++ now |
| --- | ---: | ---: | ---: |
| Local file to text, empty home | 5 | 4 | 2 |
| Topic to text, stored paper | 2 | 2 | 2 |
| Topic to page-anchored quote | 2 to 3 | - | 2 |
| Library item to Vox chunks | 2 | - | 2, or 1 if the first match is right |
| Rename a library item from its title | 4 | - | 2 |
| API key to working configuration | 2 | - | 1 |

## Guide

`docs/skill-next.md` is the C++ guide. `paperbridge-cpp` embeds it for `skill` and
the MCP prompt. The Rust release embeds `docs/skill.md`, so that file stays until
the switch and is then replaced. The prompt therefore differs from Rust in the
parity report. A test runs `--help` for each command line in the guide and checks
its options.

## Review against cli-design.md

| Check | Result |
| --- | --- |
| One path per intent | yes; overlaps merged |
| Right layer | yes |
| Help shows the next step | yes |
| Typed inputs | yes; `--sources`, `--want`, `--cache`, ranges |
| Failures name commands | yes; permission errors name `status`, which lists each permission and its variable |
| Non-interactive | yes; no prompts |
| Built CLI checked | yes; `tests/cpp/papers.py`, `cli_audit.py` |
| JSON has IDs and state | yes |
| Aliases hidden, with notice | yes |
| Top-level sprawl | 10 entries; Rust has 12, of which `update` is still to come |

Counts for the core jobs come from `cli_journeys.py`, sections "Now".

Usage errors are JSON with `--json`. The Rust rule keeps them parser-native.
