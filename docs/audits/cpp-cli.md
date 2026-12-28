# C++ command line

A smaller command set with the outcomes of Rust 2.5.0. The
[feature map](2026-12-22-feature-map.csv) gives the C++ path for each Rust
command in `cpp_path` and the differences in `cpp`.

## State

All 49 Rust commands have a C++ path. Four optional parts came last. How they differ
from Rust 2.5.0:

| Setting | Same as Rust | Different in C++ |
| --- | --- | --- |
| `grobid_url`, `grobid_auto_spawn`, `grobid_image`, `grobid_timeout_secs` | Structure of a Zotero PDF comes from GROBID. A failure falls back to the indexed text, with the reason in `source` | The container listens on this computer only; Rust opens port 8070 to the network. Original reference texts are requested. `[n]` headings give correct levels (Rust reads `2.` as level 2). Text keeps its paragraphs and has no space before a full stop |
| source `research` | Runs `yams search`, `yams cat` and `yams list`. A paper is a PDF or a `paper-NAME` folder below `research/` | The query is not expanded. Text includes `main`, and both `evaluation` and `results`; Rust leaves out `main` and keeps one of the two. A hash of any other document is refused; Rust opens it. `item_key` is the bare hash. `PAPERBRIDGE_RESEARCH_SNAPSHOT` still replaces YAMS |
| `paperseed_auto_download` | A search stores open-access PDFs: a direct link, then Unpaywall, then OpenAlex | Off by default (Rust: on). Only HTTPS and public addresses, at most 5 redirects. The command stores after it has printed its results and names each paper on stderr. It starts no new download after one minute, and leaves 3 s between arXiv downloads: five arXiv papers took 16 s |
| `paperseed_yams_enabled` | Stored papers are also added to YAMS, and `yams_hash` is kept in the record | Off by default (Rust: on). `yams_indexed` in the answer says whether it worked |

Two earlier rules of the C++ version no longer hold: the server now runs `yams`, and with
`paperseed_auto_download` a search saves files. `yams` gets the user's environment without
Paperbridge's own variables, so it never sees a key from there.

`yams` 0.26.1 took a real copy in a separate store: hash, title, DOI, authors, venue and year were
right. The rule "public addresses only" has a test for the addresses, and real downloads pass it. No
test shows a refusal at the socket, because tests use a server on this computer and turn it off.

Some publishers answer programs with an error page, for example Nature. Their PDFs are not
stored. Checked against real services on 2026-12-24: arXiv, PLOS and Copernicus PDFs were stored,
the last two as `cc-by`. GROBID 0.8.1, started by the program, read a 15-page paper into 24
sections, 40 references and 9 figures: 32 s with the container start, 2 to 3 s after that. The
container keeps running when Paperbridge ends, until `docker stop`.

`timeout_secs`, `log_level`, `browser_command` and `hf_token` are not read either.
`config check` lists settings that are not read.

New in this version:

- `update` installs the newest version with npm. It works only in a copy that npm
  installed, and never goes back to an older version. Rust runs `npm install`
  without a check: npm has 2.2.1, so Rust 2.5.0 would replace itself with that. On
  Windows the command is printed, because a running program cannot be replaced.
- `papers search` in a terminal names a newer version on stderr. It asks npm at most
  once a day, and only for a copy from npm. `update_check_enabled = false` stops it.
- `papers search --audit-jsonl FILE` and `--log-yams` record a search and its hits.
- `papers refs`, `cited-by` and `related` [store their lists](cpp-citations.md).
  `--refresh` reads one again.
- `papers access` asks the library's resolver what it holds.
- `status --online` asks Zotero whether it answers. Without it nothing is contacted.
- `item` and `collection` work in `hybrid` mode.

## Commands

| Group | Commands |
| --- | --- |
| top level | `serve`, `status`, `skill`, `completions`, `update` |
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
| Top-level sprawl | 11 entries; Rust has 12 |

Counts for the core jobs come from `cli_journeys.py`, sections "Now".

Reviewed again on 2026-12-24 for the four optional parts, also against
[llm-interface.md](../design/llm-interface.md):

- Six settings, no new command. A wrong value names the right ones.
- `Stored paperseed:ID` lines and the YAMS warning go to stderr after the result, also with
  `--json`. stdout stays valid JSON and the exit status is 0, so they are notes, not errors.
- `yams_indexed` appears after `add` and `fetch` only if the setting is on. In search hits it is
  always there.
- `response_too_large` from the structure tools has a bounded `open_paper` call in `recovery`, as
  the design asks. It named `backend_info` before.
- `try` in MCP errors named the development program, `paperbridge-cpp status`. Now `paperbridge status`.

Usage errors are JSON with `--json`. The Rust rule keeps them parser-native.
