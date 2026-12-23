# C++ install

```sh
scripts/install-cpp.sh          # ~/.local/bin/paperbridge and the Claude skill
paperbridge papers reindex      # once: C++ has its own index file
paperbridge status              # what is on
```

The script builds with ThinLTO, dead stripping and static utf8proc, blake3,
pugixml and zpdf. The program needs only libraries that come with macOS. Linux is not
tested. `setup.sh`, npm and the Homebrew formula still install Rust, because C++
has no `config`, `completions`, `update` or `browser` commands yet.

## Settings

C++ reads `$XDG_CONFIG_HOME/paperbridge/config.toml` or
`~/.config/paperbridge/config.toml`. On macOS it falls back to
`~/Library/Application Support/paperbridge/config.toml`, where Rust keeps it.

| Setting | Variable | Default |
| --- | --- | --- |
| `allow_providers` | `PAPERBRIDGE_ALLOW_PROVIDERS` | on |
| `allow_zotero` | `PAPERBRIDGE_ALLOW_ZOTERO` | on |
| `allow_writes` | `PAPERBRIDGE_ALLOW_WRITES` | off |
| `allow_browser` | `PAPERBRIDGE_ALLOW_BROWSER` | off |
| `pdftotext` | `PAPERBRIDGE_PDFTOTEXT` | built-in reader |

The variable (`1` or `0`) overrides the file. A value of the wrong type is off.
Other audits show the variables. External reads and Zotero reads were off by
default until 2026-12-23.

## PDF text

[zpdf](https://github.com/trvon/zpdf) reads PDF text, the fork that yams uses.
`subprojects/zpdf.wrap` pins the revision. It is CC0-1.0 and needs Zig 0.15 to
0.17 to build. PDFs are untrusted, so the program runs itself again as a child to
read one: a crash, a hang or 4 MiB of text ends the child, not the caller. zpdf is
built in safe mode, with bounds checks.

It opens files that need no password: RC4 (40 to 128 bits), AES-128 and AES-256.
zpdf's tests read files that pypdf encrypted. A file that needs a password gives
`pdf_extraction_failed`.

Compared with Poppler `pdftotext` on all 1,136 real PDFs in the library: no
failure or crash. Word match (F1) is 0.97 at the median, 0.87 at the 5th
percentile and 0.76 at the 1st. The four encrypted papers score 0.94 to 1.00.
Seven papers score below 0.7, without an error: old Ghostscript fonts
(`0696ac5120ba`), an OCR scan (`8c8e21d2b361`), and `cea353463085`,
`b637b5d92060`, `9bfbfd300492`, `5bd7ea44386e` and `6a9cbb0fb54f`. Set
`pdftotext` to an absolute path to use Poppler for every PDF instead.

## Text added to the library, 2026-12-23

192 of the 193 real PDFs without text now have it, added with `papers add`. Only
`full_text_path` changed in their records. `0696ac5120ba` was left out. The index
has 1,135 papers. The earlier `corpus.json` and `text` are in
`~/.local/share/paperbridge/before-text-2026-12-23`.

Rust had stored bad text for 86 more papers, `282cc05ecc86` as encrypted bytes.
Their text files were removed and added again; the records did not change. They
now score 0.76 or more against `pdftotext`, except the OCR scan `8c8e21d2b361`
(0.21, before 0.07).

Search now puts an exact phrase from inside a paper above a title that has only
some of its words. Before, 26 of 191 such phrases gave their paper in the first
10 results. Now all 191 do. Words that are not next to each other in the text
still match titles only.

## First install, 2026-12-23

macOS arm64. Rust 2.3.0 was removed with `cargo uninstall`. The library has 1,574
papers. `corpus.json` was unchanged by the reindex of 943 texts.

Rollback: copy `paperbridge` from
`~/.local/share/paperbridge/rollback-rust-2.3.0` to `~/.local/bin`, and link the
skill to the path in `skill-link.txt`. The same directory has the earlier
`opencode.json` and Sage zenith skill. The Rust index files are still there.

## Interface review

Checked against `cli-design.md` and `llm-interface.md` for this change. No command
or flag was added. Each permission error names the `config.toml` line that fixes
it. `damaged_records` appears only when it is not zero. Tool descriptions and the
skill state the new defaults. `serve` offers 6 tools and `serve --profile full`
25. Rust 2.3.0 offered the same 25 with plain `serve`, so clients that need them
must add the flag.
