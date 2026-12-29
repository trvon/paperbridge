# Paper fetch

`fetch_paper` opens a DOI in the Chrome that the user started and signed in to,
fetches the PDF from the page and imports it. It is in the C++ `full` profile
and as `papers fetch`. The [browser commands](cpp-cli.md#browser) start and stop
that Chrome.

```sh
export PAPERBRIDGE_ALLOW_BROWSER=1 PAPERBRIDGE_ALLOW_PROVIDERS=1
paperbridge-cpp serve --profile full --corpus DIR
```

[papers.md](../papers.md) has the statuses, routes, publisher rules and Chrome
setup. They were implemented from that page, `tests/fetch_cdp.rs` and
`tests/fixtures/fetch`. Rust sources were not read.

| Seam | Contract |
| --- | --- |
| Lifetime | One websocket and one tab per call. The tab closes on every path, including cancellation and timeout, except on a sign-in page. If the browser connection is lost, the tab stays. |
| Ownership | `devtools.cpp` has the connection, `pages.cpp` the page rules, `fetch.cpp` the order of steps. `importPaper` writes the corpus. |
| Dependencies | A loopback DevTools endpoint and Crossref. System libcurl has no websocket support, so the client is written here. |
| Locks | `fetch_paper` has its own worker, so a slow page does not delay other calls. One worker also means one tab at a time per server. |
| Accounting | 120 s per call by default, `timeout_ms` up to 300 s, 30 s per page. PDFs up to 64 MiB. Saving has its own 60 s. |

A fetch sends 14 DevTools commands and no others. It does not type, click, read
cookies or read page storage. On an identity provider's page it reads only the
address and load state. The page address comes from the browser, not from page
scripts, and the PDF is fetched in an isolated world so a page cannot replace
`fetch`. Page HTML is read from the page itself and is not trusted: it can only
choose which link to try. The endpoint and the websocket address it returns must
both be loopback. Names other than `localhost` are refused, not looked up.

## Replacing older copies

After the import, other records with the same DOI are removed with their files.
The manifest is published first, then the files are deleted, all under the
corpus lock. Paths in the manifest are never used for deletion: the names come
from the record's hash, inside the corpus. Files that another record uses stay.

Rust also replaces a DOI-less record with the same title. C++ does not, because
different papers share titles and a deleted file cannot be recovered.

## Comparison with Rust 2.5.0

Rust resolves DOIs at a fixed public address, so a successful Rust fetch could
not be replayed. Seven refusal probes are in `mcp_parity.py`. Six match.
`fetch_force`, a wrong argument type, has different wording. Everything else was
tested against fixtures only.

| Difference | C++ |
| --- | --- |
| Opt-in | Needs `PAPERBRIDGE_ALLOW_BROWSER=1` and `PAPERBRIDGE_ALLOW_PROVIDERS=1` |
| Paper already stored | Answers from the corpus without either. Rust asks Crossref first. |
| Text | Built-in reader, or `pdftotext` if it is set. `extraction` is never returned. If no text is read the PDF is stored, `extractor` is `none` and `reason` says why. |
| Text already stored | Kept; `extractor` is absent |
| Existing license | Kept |
| Same-origin link that redirects elsewhere | Followed in the tab |
| arXiv ID or `10.48550/arXiv` DOI | Fetched from arXiv without a browser. Crossref does not have these, so Rust fails. |
| `timeout_ms` | Extra argument |
| Sign-in page address | Query removed unless the page is on the gateway |
| Repeated sign-in | Each call tries again and can leave another tab. A Rust batch remembers the host. |
| Access route | `resolve_source_access` rules: no holdings or open-access lookup |

## Checks

```sh
python3 -B tests/cpp/fetch.py target/cpp-release/paperbridge-cpp
PAPERBRIDGE_TEST_CHROME=/path/to/chrome python3 -B tests/cpp/fetch.py \
  target/cpp-release/paperbridge-cpp RealBrowser
python3 -B tests/cpp/replace.py target/cpp-release/paperbridge-cpp \
  target/cpp-release/replace-paper
```

On macOS the server runs under `sandbox-exec` with outbound connections limited
to this machine. Every test names its own endpoint, never port 9222.

- 28 tests use a fake DevTools endpoint. It checks frames, masking, commands and
  which page scripts run, but does not run them.
- 18 of them also run in a real browser with a temporary profile, loopback only
  and every public host mapped to the fixture. With the final code,
  `chrome-headless-shell` 149 passes 17 on the sanitizer build. It
  downloads a PDF instead of opening it, and so does Chrome for a site such as
  MDPI. `Network.loadNetworkResource` now reads such a link without opening it. The tab
  opens the link only if it answers with a web page, so no copy is left in the
  downloads folder.
- Headless Chrome for Testing 149 passed all 18 once, on an earlier Debug build.
  Later it loaded no pages at all, with or without the C++ client, and an older
  version did not start. This is unexplained, so the full Chrome result is not
  reproduced for the final code.
- ASan and UBSan found nothing in the suites or in about 28,000 fuzzed calls
  (seeds 41 to 43). An earlier fuzz run found a long invalid DOI cut inside a
  character, now fixed and tested.
- Replacement has 8 tests, with 24 processes at once and 40 kills.
- `CorpusImport.tla` now includes a replacement and a second import of the
  replaced file: 1,557 states. Deleting before publishing, or after releasing
  the lock, leaves a dangling record.
- Rust reads and indexes a corpus after a replacement (`import_parity.py`).
- `McpCalls.tla` covers one worker. The two workers share only the corpus, under its lock; the reader
  checks a request ID against both.

## Design review

Reviewed against [llm-interface.md](../design/llm-interface.md). Names and
result fields match the Rust contract, `paper_id` and `doi` both open the stored
paper, and the result has no page text. Exceptions:

- The embedded guide does not mention the two opt-in variables. The tool
  description and the errors do.
- The error for a missing browser names `paperbridge browser start`.
- `failed` is a result, not an MCP error, as in Rust. A disabled opt-in is an
  error with a recovery action.

Not done: a live publisher, gateway or identity provider; a headed or signed-in
browser; Linux; two servers using one browser.

Since the [CLI cleanup](cpp-cli.md) a fetched paper is also added to the search
index, so `paperbridge-fts.sqlite3` can appear after a fetch.

## A site that the proxy does not cover, 2026-12-23

EZproxy answers with "Bad Hostname" at its login address. This was taken for a
sign-in: the free copy at the publisher was not tried, and the rest of a list was
given up. It is now `gateway_menu`, and the publisher's page is tried next. The page
can also send the library staff a notice, so a list asks once per publisher.

## A PDF that only a tab gets, 2026-12-24

Some publishers answer the page's own request with a check, but let a tab through to
the PDF. If the request brings no PDF, the link is now opened in the tab and the file
that Chrome saves is taken (`Tab::openLink`, `Loaded::file`).

**Not verified in a real Chrome.** Only the fake browser was used
(`test_a_pdf_behind_a_page_that_lets_a_tab_through`), because Chrome tests are paused.
