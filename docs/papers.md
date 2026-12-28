# Paper sources, library access and fetching

## Search

```bash
paperbridge papers search "vision transformers" --limit 5
paperbridge papers search "graph neural networks" --sources dblp,openreview
paperbridge papers search "sparse attention" --cache only     # stored papers only
paperbridge papers search "sparse attention" --cache off      # external sources only
```

Sources are asked at the same time. One that fails or is too slow is named in `diagnostics`, and
the others still answer. Results with the same DOI or arXiv ID are merged.

| Source | Key |
|---|---|
| `arxiv`, `crossref`, `europe_pmc`, `dblp`, `openreview`, `openlibrary`, `hugging_face` | none |
| `openalex` | optional `openalex_api_key`, for more requests |
| `pubmed` | optional `ncbi_api_key`, for more requests |
| `semantic_scholar` | `semantic_scholar_api_key` |
| `core` | `core_api_key` |
| `ads` | `ads_api_token` |
| `scholarapi` | `scholarapi_key` |
| `paperseed` | your stored papers |
| `research` | papers you are writing, in [YAMS](https://github.com/trvon/yams); needs `yams` on `PATH` |
| `grimmory` | your Grimmory book server: `grimmory_opds_url`; only when named |

```bash
paperbridge config set core_api_key -      # reads the key from standard input
```

Springer articles are found through Crossref and OpenAlex.

`research` finds files below a folder named `research`: a PDF, or a folder `paper-NAME` whose
files make one result. Open a result if `access.content_state` is `ready`. `stale` means that YAMS
no longer has the text.

## Check a DOI

```bash
paperbridge papers check 10.1038/nature12373
paperbridge item validate --file item.json --online
```

`check` reads the record from Crossref, and retractions and corrections from Crossref and
OpenAlex. With `unpaywall_email` it adds `oa_pdf_url`, a free copy.

## Store papers

```bash
paperbridge papers add ./paper.pdf --license cc-by
paperbridge papers list
```

Two settings store more. Both are off by default.

- `paperseed_auto_download`: a search also stores results with an open-access PDF. The link comes
  from the source, from Unpaywall or from OpenAlex. Only HTTPS links to public addresses are
  followed. The license is `unknown` if none of them names it.
- `paperseed_yams_enabled`: a stored paper is also added to the YAMS collection `paperbridge`,
  with title, DOI, authors, venue and source. A failure leaves the paper stored, and
  `yams_indexed` is false.

## Library access

An OpenURL resolver says what your library holds. An EZproxy or OpenAthens gateway signs you in.
paperbridge stores no user name, password or cookie.

```bash
paperbridge config set institution_resolver_url "https://resolver.example.edu/openurl"
paperbridge config set institution_gateway_url "https://proxy.example.edu/login?url="
paperbridge config set institution_access_mode fallback
paperbridge papers access 10.1038/nature12373           # prints the best link
paperbridge papers access 10.1038/nature12373 --open    # also opens it
```

| `institution_access_mode` | |
|---|---|
| `off` (default) | links are not changed |
| `fallback` | a free copy first, then the library |
| `prefer` | the library first |

`holdings_status` is `available`, `unavailable`, `unparsed`, `error` or `not_checked`.
`access_options` lists the providers. `--open` does not open a link to a host that is neither the
resolver nor behind the gateway; choose such a link yourself.

## Fetch through your signed-in Chrome

`papers fetch` opens a DOI in a Chrome where you signed in, finds the PDF, checks it and stores it.
arXiv papers need no browser.

```bash
paperbridge config set allow_browser true
paperbridge browser start        # Chrome on its own profile; sign in once in its window
paperbridge papers fetch 10.1145/3460120.3484766
paperbridge papers fetch --doi-file dois.txt --out pdfs
paperbridge browser stop         # closes it cleanly, so that the sign-in is kept
```

Tick "Stay signed in" on a Microsoft sign-in page. Always start this profile with
`browser start`: it tells Chrome to keep session cookies. `papers fetch --launch-browser` starts
Chrome if none runs and closes it afterwards; `--headless` does so without a window, after the
first sign-in.

| `status` | Meaning | Next |
|---|---|---|
| `ok` | stored; `cached` if it was already there | `papers open` |
| `auth_required` | a sign-in page | sign in in the tab left open, then repeat |
| `not_entitled` | the publisher shows a preview only | interlibrary loan, or the authors |
| `no_pdf` | no link gave a PDF | `papers access` shows the library's options |
| `gateway_menu` | the gateway does not cover the site; signing in again does not help | `papers access` |
| `failed` | see `reason` | |

Anything but `ok` ends with exit status 1.

### What it does and does not do

- It talks to Chrome on this computer only. Other addresses for `--cdp-url` are refused.
- It does not type, click or read page storage. `browser status` counts the gateway's cookies and
  shows when they expire, never their names or values.
- It reads what your session may read. It does not work around a paywall.
- One tab at a time. A list pauses 5 s between papers (`--delay-secs`) and skips stored ones.

### Routes

`route` in the result says how the page was reached. They are tried in this order until one gives
a PDF.

| `route` | |
|---|---|
| `direct` | the link from `papers access` |
| `resolver_menu` | a link on the resolver's menu: full text, then article, then journal |
| `gateway_publisher` | the publisher's page through the gateway |
| `gateway_doi` | `https://doi.org/DOI` through the gateway |
| `publisher`, `doi` | the same without the gateway, for a free copy that the library does not list |

ACM, Springer, IEEE Xplore, ScienceDirect and Wiley have their own rule for the PDF address. Other
sites need a `citation_pdf_url` in the page. A publisher is recognized by its host or the
gateway's form of it, such as `dl-acm-org.proxy.example.edu`.

### Text

The built-in reader extracts the text. If `pdftotext` is set, that Poppler program is used
instead. A PDF without readable text is stored too, and `extractor` is `none`. There is no OCR.
