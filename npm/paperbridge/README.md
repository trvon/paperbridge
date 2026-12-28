# paperbridge

Search, read and keep research papers, from the command line or as an MCP server.

```bash
npm install -g paperbridge

paperbridge papers search "sparse attention" --limit 5
paperbridge papers check 10.1038/nature12373    # record, retractions, corrections
paperbridge config init                         # connect Zotero
paperbridge config snippet claude               # setup for an MCP client; or opencode, pi
```

Runs on macOS 14 (arm64, x64), Linux x64 with glibc 2.34, and Windows x64.

Upgrading from 2.x, all settings and commands:
[USAGE.md](https://github.com/trvon/paperbridge/blob/main/USAGE.md).
