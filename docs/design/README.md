# paperbridge — design docs

Authoritative design policy for paperbridge. New CLI/UX changes must be
reviewed against these documents.

- [rewrite-stages.md](rewrite-stages.md) — proposed C++ migration dependencies,
  workflow gates and CLI outcome baseline.
- [cli-design.md](cli-design.md) — CLI design methodology, required-review
  checklist, and current-state audit.
- [llm-interface.md](llm-interface.md) — MCP + CLI wire contracts for agents:
  params, result envelopes, search quality, discover→read execution.
- [llm-interface-tasks.md](llm-interface-tasks.md) — implementation backlog and
  acceptance checklist for the LLM interface audit fixes.
- [citation-graph.md](citation-graph.md) — citation graph store, review
  state, snowball ranking, YAMS projection, and TLA+ verification plan
  (draft).
