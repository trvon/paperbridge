# C++ install

```sh
scripts/install-cpp.sh          # ~/.local/bin/paperbridge and the Claude skill
paperbridge papers reindex      # once: C++ has its own index file
paperbridge status              # what is on
```

The script builds with ThinLTO, dead stripping and static utf8proc, blake3,
pugixml and zpdf. The program needs only libraries that come with the system. For Linux and Windows see
[cpp-platforms.md](cpp-platforms.md). `setup.sh` runs this script. npm and the
Homebrew formula deliver C++ from the first 3.0 release; until then they have 2.x.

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

## Hardened build

The `hardened` Meson option is on by default. `conan/hardened` is a Conan profile
with the same flags for blake3, pugixml, toml++ and utf8proc.

| Protection | Flag |
| --- | --- |
| Stack overwrite | `-fstack-protector-strong` |
| Buffer size checks in libc | `-D_FORTIFY_SOURCE=3`, `-fstrict-flex-arrays=3` |
| Bounds and iterator checks in the C++ library | libc++ extensive mode, `_GLIBCXX_ASSERTIONS` |
| Uninitialized variables | `-ftrivial-auto-var-init=zero` |
| Signed overflow, bad shift, array bounds, division by zero | UBSan checks that stop the program |
| Injected libraries, writable code (macOS) | hardened runtime signature |
| Linux | read-only relocations, no executable stack, stack clash, CET or BTI |

The Linux part is tested with Clang 20. A GCC build is not. macOS supplies SQLite and
libcurl. Windows gets the same flags, address randomization and no executable data.
zpdf has Zig's own safety checks. Sanitizer builds leave out the checks that they
do themselves.

Zig's runtime has its own `__stack_chk_guard` with a fixed value, and the linker
used it for the whole program. `subprojects/packagefiles/zpdf/build.sh` now
exports only `zpdf_*`, and `tests/cpp/hardened.py` checks the result.

CPU time against the same source without the option: local search 19.7 ms against
17.9 ms, opening a text 13.2 against 12.9, a 6 MB PDF 452 against 459. The program
is 3.2 MB against 3.1 MB.

## PDF text

[zpdf](https://github.com/trvon/zpdf) reads PDF text, the fork that yams uses.
`subprojects/zpdf.wrap` pins the revision. It is CC0-1.0 and needs Zig 0.15 to
0.17 to build. PDFs are untrusted, so the program runs itself again as a child to
read one: a crash, a hang or 4 MiB of text ends the child, not the caller. zpdf is
built in safe mode, with bounds checks.

It opens files that need no password: RC4 (40 to 128 bits), AES-128 and AES-256.
Many PDFs place each word by position and never show a space. The reader used to
join such words, and lost line breaks after a sideways move. It also kept the wrong
font after `Q`. [zpdf #12](https://github.com/trvon/zpdf/pull/12) fixed this. Against `pdftotext` on 2,389 papers, the mean share of matching words
went from 94.1% to 97.9%, and papers under 90% from 332 to 40. Two papers lost more
than 1%.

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
