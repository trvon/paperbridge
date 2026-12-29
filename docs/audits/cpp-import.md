# Corpus import

`paperseed corpus import FILE` stores one local file and its record. It is the
only C++ command that writes `corpus.json`. Other corpus commands still belong
to Rust: `list`, `show`, `remove`, `ingest`, `query` and `export`.

```sh
pb=target/cpp-release/paperbridge-cpp
"$pb" paperseed corpus import paper.pdf --license cc-by --corpus DIR
"$pb" paperseed corpus reindex --corpus DIR
```

Without `--corpus` it writes to the configured corpus. Test on a copy.

| Seam | Contract |
| --- | --- |
| Lifetime | One import per process. The lock ends with the process. |
| Ownership | Writes `files/HH/HASH.EXT`, `text/HH/HASH.txt`, `.staging/` and `corpus.json`. Never edits `corpus.idx.bin` or `paperbridge-fts.sqlite3`. Never overwrites a stored file. Deletes only when `fetch_paper` [replaces an older copy](cpp-fetch.md#replacing-older-copies). |
| Dependencies | `importPaper` takes bytes and metadata, so `fetch_paper` can call it. PDF text comes from the built-in reader ([install](cpp-install.md#pdf-text)). |
| Locks | An exclusive `flock` on the corpus directory for up to 60 s. It excludes other C++ imports only. |
| Accounting | Validate the input and the manifest before the first write. Store files first, then replace the manifest in one rename. A failed or killed import can leave unused files, never a record without its file. |

An unreadable manifest is an error and stays in place. Links inside the corpus
are refused. Existing records keep their order and unknown fields.

## Use with Rust

Run one of the two at a time. Rust takes no lock, so a Rust command that
saves the manifest during a C++ import can still drop a record. This includes
Rust reading a paper that was stored with `--no-fulltext`. C++ reads the
manifest again just before replacing it, which narrows the gap but does not
close it. If nothing changed since the first read, it saves the result it
already has. Otherwise it merges again.

Search does not find new text until the index is rebuilt. Each program has its
own index and its own `reindex` command. Rust `corpus status` reports
`index_in_sync: false` until then. The JSON reply does not mention this.

## Comparison with Rust 2.5.0

```sh
python3 -B scripts/dev/import_parity.py "$rust" "$cpp"
```

The script imports the same files in two disposable homes. It runs both
programs under `sandbox-exec` with outbound connections limited to this
machine, because Rust looks up DOIs online. It needs macOS and `pdftotext`. It
compares the exit
code, the JSON reply, the exact manifest text and the name and hash of each
stored file. It ignores `.staging/`, file modes and both indexes. 62 of 72
imports match. Rust against itself matches 72 of 72. The script fails if any
listed difference changes its form or its error codes.

| Case | Difference |
| --- | --- |
| `ingested_again`, `title_new` | A repeated import keeps stored metadata. Rust replaces it and drops the DOI, authors and other fields. |
| `drop_text` | `--no-fulltext` keeps text that is already stored. |
| `upper_pdf` | `.PDF` is stored as `.pdf`, the name that C++ readers open. |
| `junk_pdf_deferred` | A `.pdf` file without a PDF header is refused. Rust stores it. |
| `broken_pdf`, `latin` | Different error code and wording. |
| `junk_pdf`, `missing`, `folder` | Different error wording. |

Not in the table:

- JSON errors have no `try` or `recovery` fields. The reason names the next step.
- Plain output is one line with the paper ID and title. Rust prints every field.
- New files and a new manifest are readable by the owner only. Rust uses 0644.
  An existing manifest keeps its mode.
- PDF text comes from zpdf or `pdftotext`, not the Rust extractor. The one-page
  fixture gives the same text. Other documents will differ.
- C++ cannot read the text of a `.txt` or `.md` file stored with
  `--no-fulltext`. Rust extracts it on first read.
- Files and the manifest are limited to 64 MiB.

The script then has Rust read a corpus that C++ has changed. The original
paper read the same and its files were unchanged. Rust opened the new text and PDF records,
found the new text after `reindex`, and kept every record in a later import.

## Checks

`tests/cpp/imports.py` has 15 cases. One starts 24 imports at once. Another
kills 40 imports at random points: in three trial runs, 16 to 20 left a partly
staged file and every record still had its files. Killing a process does not
test power loss.

```sh
bash formal/tla/run.sh --import-only
```

`CorpusImport.tla` models three C++ imports that can be killed at any step. It
explored 1,557 states. Removing the lock or using the first read of the
manifest lost an import (`KeepImports`). Publishing the record before its files
left a dangling record (`NoDangling`). Rust writers are not in the model.

Ten alternating Release pairs on a busy machine, mean ± sample SD:

| File | Rust | C++ |
| --- | --- | --- |
| Text, about 200 KB | 112.2 ± 24.3 ms | 57.0 ± 13.2 ms |
| One-page PDF | 63.6 ± 17.8 ms | 74.1 ± 16.0 ms |

The two do different work: Rust also updates its index, and C++ starts
`pdftotext` and flushes files to disk. The new code is 389 lines in one
translation unit.

## CLI review

Since the [CLI cleanup](cpp-cli.md) the command is `papers add`, import updates
the search index, errors have `try`, and new PDF text keeps its page breaks. The
old path still works. The notes and timings here are from before that change.

Checked the built help against [cli-design.md](../design/cli-design.md). The
path, flags and arguments match Rust, so there is one command for this task and
no alias. It never prompts. JSON output has the ID, hash and stored path.
Exceptions:

- `--license` accepts any text and stores an unrecognized value as `unknown`,
  as Rust does. The help says so and the reply shows the stored value.

Not done: a personal or large corpus, and Linux. This does not accept the `storage` or
`corpus` stage.
