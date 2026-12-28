# Usage

`paperbridge --help` and `paperbridge COMMAND --help` list every option. The
[guide for agents](docs/skill.md) explains when to use which command.

## Settings

```bash
paperbridge config init              # asks for a Zotero API key and finds the user ID
paperbridge config get               # all settings; secrets are shown as <set>
paperbridge config set SETTING VALUE # "-" reads the value from standard input
paperbridge config unset SETTING
paperbridge config check             # find problems, offline
paperbridge config path
```

An environment variable `PAPERBRIDGE_` + the name in capitals overrides the file, except for
`grimmory_*`. Switches are `1` or `0` there.

| Setting | Default | |
|---|---|---|
| `allow_providers` | true | external search, DOI lookup, citations |
| `allow_zotero` | true | reading the Zotero library |
| `allow_writes` | false | changing the Zotero library |
| `allow_browser` | false | fetching PDFs through Chrome |
| `backend_mode` | cloud | `cloud`, `local` (Zotero Desktop) or `hybrid` (read locally, change in the cloud) |
| `library_type`, `user_id`, `group_id`, `api_key` | user | which library |
| `paperseed_corpus_root` | see below | where stored papers are |
| `paperseed_auto_download` | false | also store open-access PDFs of search results |
| `paperseed_yams_enabled` | false | also add stored papers to YAMS |
| `pdftotext` | | Poppler program to use instead of the built-in PDF reader |
| `grobid_*` | | [paper structure](docs/structured-paper.md) |
| `institution_*`, provider keys, `unpaywall_email` | | [library access and keys](docs/papers.md) |
| `update_check_enabled` | true | look for a new version once a day, in a terminal only |

Settings are in `$XDG_CONFIG_HOME/paperbridge/config.toml`, papers in
`$XDG_DATA_HOME/paperbridge`. `paperbridge config path` and `paperbridge status` print the places
in use.

Zotero Desktop needs no key. Turn on its local API, then:

```bash
paperbridge config set backend_mode local
paperbridge config set user_id 0
```

## Output

Text by default, JSON with `--json`. An error with `--json` is `{error, reason, retryable, try}`
on stderr, and stdout stays empty. Exit status: 0 done, 1 failed, 2 wrong usage.

## Upgrading from 2.x

Settings, stored papers and the citation store are kept. Build the search index once:

```bash
paperbridge papers reindex
paperbridge config check     # names settings that are no longer used
```

- **`serve` offers the six core tools by default.** Use `serve --profile full` for the rest.
- **Changes to Zotero and the browser are off** until `allow_writes` or `allow_browser` is true.
- `paperseed_auto_download` and `paperseed_yams_enabled` are now off unless your settings turn
  them on. A file written by 2.x often does.
- Old command names still work, and the ID needs no flag: `papers open 10.1038/nature12373`.
- `ZOTERO_MCP_*` and variables without the prefix, such as `HF_TOKEN`, are no longer read.
- Hugging Face needs no token.
- Completions for PowerShell and Elvish are gone.
- The macOS program needs macOS 14, the Linux program glibc 2.34.

To go back: `npm install -g paperbridge@2`. Version 2 reads papers stored by version 3.
