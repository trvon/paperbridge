# Structure of a paper

```bash
paperbridge papers open ABCD2345 --want structure
paperbridge papers open ABCD2345 --selector "sections[2].text"
paperbridge papers open ABCD2345 --selector "references[0].title"
```

MCP: `open_paper` with `want: ["structure"]` and an optional `selector`. `query_paper` returns one
field, `get_paper_structure` the whole tree. Both refuse answers over 64 KiB and name the
`open_paper` call that reads the same in pages.

```
item_key, attachment_key
metadata    title, authors[], year, doi, abstract
sections[]  id, heading, level, kind, text
references[]  id, title, authors[], year, doi, raw
figures[]   id, label, caption
source      kind, reason
```

`kind` of a section is `abstract`, `introduction`, `related_work`, `method`, `design`,
`implementation`, `evaluation`, `results`, `limitations`, `conclusion`, ... or `other`. Prefer it
to the wording of a heading.

| `source.kind` | |
|---|---|
| `grobid` | read by GROBID: heading levels, references and figures |
| `grobid_unavailable` | GROBID failed, see `reason`. As the next row |
| `zotero_fulltext`, `paperseed_fulltext`, `research_fulltext`, `direct_pdf_text` | sections guessed from the text; no references or figures |

`prepare_paper_for_skill` and `papers skill ID` turn the tree into a draft of a SKILL.md.

## GROBID

Off by default. It reads PDFs of your Zotero library, not stored papers.

```bash
# A service you run. The PDF is sent to it.
paperbridge config set grobid_url http://127.0.0.1:8070

# Or let paperbridge start one with Docker, if grobid_url is not set.
paperbridge config set grobid_auto_spawn true
```

| Setting | Default |
|---|---|
| `grobid_url` | none. If it is set, no container is started |
| `grobid_auto_spawn` | `false` |
| `grobid_image` | `lfoppiano/grobid:0.8.1`, a 1.5 GB image |
| `grobid_timeout_secs` | 120, per paper |

The container listens on this computer only. It keeps running after paperbridge ends, and later
calls use it. Stop it with `docker stop`.

The first paper took 32 s with the start of the container, later ones 2 to 3 s (15 pages, on an
M-series Mac). Downloading the image comes on top once. A server keeps the last 8 papers.
