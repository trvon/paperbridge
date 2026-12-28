# paperbridge

Literature search and retrieval for LLM agents. paperbridge searches Zotero, 13 external paper
and book indexes and your stored papers, checks DOIs, follows citations, and returns clean text
and structure through a CLI and an MCP server.

## What it does

- Search arXiv, Crossref, OpenAlex, Semantic Scholar, Europe PMC, PubMed, DBLP, OpenReview, CORE,
  NASA ADS, Hugging Face Papers, ScholarAPI and Open Library at once, with stored papers and a
  YAMS research workspace
- Check a DOI for retractions and corrections (Crossref, OpenAlex)
- List references, citing papers and related works, and keep the lists
- Read a paper in pages, by section, or by field, and quote exact passages
- Read and change a Zotero library, over the Web API or Zotero Desktop
- Fetch PDFs through your own signed-in Chrome, and keep them in a local corpus

The agent decides what is relevant.

## Install

```bash
npm install -g paperbridge                                    # npm
brew tap trvon/paperbridge && brew install paperbridge        # Homebrew
./setup.sh                                                    # from source
```

Archives are on [GitHub Releases](https://github.com/trvon/paperbridge/releases). They need
macOS 14, Linux x64 with glibc 2.34, or Windows x64. The Windows
program has so far been tested with Wine only.

## Start

```bash
paperbridge papers search "retrieval augmented generation" --limit 5
paperbridge papers check 10.1038/nature14539
paperbridge papers cited-by 10.1038/nature14539 --limit 10
paperbridge papers open arxiv:1706.03762 --want structure

paperbridge config init                 # connect Zotero
paperbridge library search "machine learning" --limit 3
```

Add `--json` for scripts. Errors name the command to try next.

## MCP

```bash
paperbridge serve                  # search, open and library search
paperbridge serve --profile full   # also citations, fetch, Vox and Zotero changes
paperbridge config snippet claude  # setup for a client; or opencode, pi
```

Agents should load the `paperbridge_skill` prompt first. `paperbridge skill` prints the same text.

## Documentation

- [Usage, settings, upgrading from 2.x](USAGE.md)
- [Paper sources, keys, library access, fetching](docs/papers.md)
- [Structure of a paper, GROBID](docs/structured-paper.md)
- [Guide for agents](docs/skill.md)
- [Shell completions](docs/completions.md)
- [Contributing](CONTRIBUTING.md), [design notes](docs/design/README.md)

License: MIT
