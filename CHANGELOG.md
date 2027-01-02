# Changelog

## Unreleased

### Features

* **agent interface:** compact paginated search envelopes with `hit_id`, `match`, `access`, `next`, and multi-source `diagnostics`
* **agent interface:** `open_paper` MCP tool + `papers open` CLI for discover→read by hit_id/DOI/arXiv/item/paper id
* **research:** first-class YAMS discovery with grouped paper projects, stable `research:` IDs, availability state, and off-disk TeX opening
* **paperseed:** synchronous verified YAMS indexing with persisted content hashes for imports and OA mirrors
* **paperseed:** corpus list/show/remove operations, deferred `--no-fulltext` imports, and index-drift status
* **paperseed:** content-addressed text blobs, incremental BM25F updates, and binary index persistence
* **search:** arXiv title/id query adapters; Crossref bibliographic query for multi-word titles
* **search:** DOI-first resolution, conversational GNN query expansion, and query-coverage ranking
* **search:** fixed candidate windows prevent pagination-induced reranking; URL-only/PMID hits prefer executable `url:` IDs when available
* **MCP:** typed output schemas, structured content, bounded recovery errors, accurate tool annotations/server identity, optional `serve --profile core`
* **open:** fresh DOI/arXiv/URL hits can produce fulltext or structure without enabling Paperseed
* **skill:** `prepare_paper_for_skill` / `papers skill` scaffold from paper structure
* **design:** `docs/design/llm-interface.md` contract + task backlog

### Breaking changes (agent/CLI consumers)

* Library `total_count` is nullable with `count_kind`; paper-search totals describe a fixed candidate window, not the entire index. Increase `--per-source` and restart instead of relying on offset to expand discovery.
* `open_paper want=structure` defaults to a bounded outline. Select fields for full content; follow `structure_page` / `chunks_page` continuation and completeness. Metadata reports retrieval status and truncation.
* MCP `query_paper` returns `{value}` instead of a bare selected JSON value; CLI selection output is unchanged.
* Key reads require identity matches. PMID-only opens and missing cache IDs fail explicitly, rather than returning misleading placeholders. Structure provenance distinguishes cached, research, Zotero and direct content.
* MCP runtime execution errors use `isError` with structured recovery; validation errors retain invalid-params. Shared CLI/MCP upstream error code is `upstream_api_error`; raw bodies are bounded and redacted.

* CLI data output is human-readable by default; pass the global `--json` flag for structured success and runtime-error envelopes
* Library `search_items` / `list_collections` / `library query|collections` return envelopes (`hits`, `has_more`, …), not bare arrays
* `papers search --limit` is **page size** (default 10); use `--per-source` for fan-out
* Search defaults to **compact** hits (no full abstracts); pass `--detail full` / `detail: "full"` for abstracts
* Source wire names: `openalex`, `openreview`, `scholarapi` (old snake_case aliases still deserialize)
* Unbounded search (`limit=0` meaning “all”) removed — page size defaults to 10 (max 50)

### Bug Fixes

* **identity:** never substitute a relevance-ranked cached paper for a failed Zotero key; reject conflicting IDs during annotation/deduplication
* **output:** preserve complementary IDs/PDF routes, Zotero DOI/venue/ISBN/creator details, collection versions, and original-query match evidence
* **read:** select before truncating, preserve UTF-8 chunk cursors, bound all canonical structure paths, and report accurate provenance
* **open:** require exact DOI, arXiv, or canonical URL identity before reusing cached content
* **yams:** pass the JSON flag in the supported position, parse current result envelopes, and verify content before storing an index hash
* **paperseed:** serialize concurrent corpus writers, quarantine corrupt databases, reject ambiguous ids, preserve OA licenses, and verify seed-file integrity
* **paperseed:** index real abstracts/arXiv ids, persist fallback rebuilds, and improve Unicode/stemmed matching

### Security

* Bump `quick-xml` to 0.41 (RUSTSEC-2026-0194 / 0195)

## [3.1.1](https://github.com/trvon/paperbridge/compare/v3.1.0...v3.1.1) (2027-01-02)


### Bug Fixes

* **security:** harden audit/export/yams paths, fail-closed isLink, and add parser fuzzer ([#93](https://github.com/trvon/paperbridge/issues/93)) ([13aa5ee](https://github.com/trvon/paperbridge/commit/13aa5ee14001fc25399e705e24c6ecae72f44020))


### Performance Improvements

* **stats:** aggregate corpus stats in SQLite and parallelize single-lstat dir sizing ([#94](https://github.com/trvon/paperbridge/issues/94)) ([d3fd8a6](https://github.com/trvon/paperbridge/commit/d3fd8a6ee175db4c18773ed8f3e04efe30f12453))

## [3.1.0](https://github.com/trvon/paperbridge/compare/v3.0.0...v3.1.0) (2026-12-31)


### Features

* add indexed SQLite paper lookup, search filters/sorting, and papers stats ([#90](https://github.com/trvon/paperbridge/issues/90)) ([5d11c39](https://github.com/trvon/paperbridge/commit/5d11c39f054c998cf4de9ff8395105eade8bd3a6))
* optimize local corpus ops and add offline research workflows ([#87](https://github.com/trvon/paperbridge/issues/87)) ([596199a](https://github.com/trvon/paperbridge/commit/596199ade4001a713401ce75ffc97d5da941d53b))
* parallelize local search and add snippets, bibtex --out, and concurrent enrich ([#89](https://github.com/trvon/paperbridge/issues/89)) ([658cd34](https://github.com/trvon/paperbridge/commit/658cd34e4d7f498caba12bf28da91a5ea87e7a7b))

## [3.0.0](https://github.com/trvon/paperbridge/compare/v2.5.0...v3.0.0) (2026-12-29)


### ⚠ BREAKING CHANGES

* Replaces the Rust implementation with the C++23 binary and Meson/Conan build system.
* **agent:** library totals may be null; structure opens return outlines; MCP query_paper wraps selections in {value}. See docs/design/model-output-remediation.md for migration and limitations.
* **cli:** structured commands now print human-readable output by default. Pass --json for machine-readable success and runtime error envelopes. Paperseed corpus export defaults to BibTeX.

### Features

* **access:** add institutional holdings resolution ([23d3346](https://github.com/trvon/paperbridge/commit/23d334647a174df94409041ff82859052349ec30))
* adding auto complete and update Cargo ([c651c7d](https://github.com/trvon/paperbridge/commit/c651c7dcfa942410e2b6f46567d6a938d4a7651e))
* adding doi / crossref validation ([4e96df0](https://github.com/trvon/paperbridge/commit/4e96df02d72eaef64995b122c9cde42332c55c8b))
* adding paper search router that support api for huggingface and SemanticScholar ([3fdcc8b](https://github.com/trvon/paperbridge/commit/3fdcc8b34e7baa00186234d6ac3b2364a0676df2))
* adding skill command for better agent steering. Fixing format issues ([13f8662](https://github.com/trvon/paperbridge/commit/13f8662ecdd2ccf1990334eaa5eef5f2e3bdfea8))
* agent-first search envelopes, open_paper, and compact hits ([065d8dc](https://github.com/trvon/paperbridge/commit/065d8dc14b7112106e0229829136d331b0782a62))
* **books:** add technical book discovery, toc extraction, and chapter slicing ([c9e281f](https://github.com/trvon/paperbridge/commit/c9e281f7260d07d9242c6478c2dc17aa05a27992))
* **books:** add technical book discovery, toc extraction, and chapter slicing ([#46](https://github.com/trvon/paperbridge/issues/46)) ([8a88d98](https://github.com/trvon/paperbridge/commit/8a88d983d5adf4655b7094302c3454b9190bc824))
* ci preparation for easy install ([dace435](https://github.com/trvon/paperbridge/commit/dace4355263e9ef8a72545109d11d1d7eeb8398d))
* **citations:** read-through refs, cited-by and related over citegraph ([18261bd](https://github.com/trvon/paperbridge/commit/18261bd53e5a363624f992b66cf8e92db36e2a94))
* **citations:** send the configured OpenAlex API key ([6e3f530](https://github.com/trvon/paperbridge/commit/6e3f53013fcf58ffd3405012f95f9940655cd8f5))
* **citegraph:** add SQLite citation store crate and shared ID normalizer ([b757b31](https://github.com/trvon/paperbridge/commit/b757b31324620fa4bb31ddf78599918e93ff9cc6))
* **citegraph:** SQLite citation store and read-through citation commands (stage 2) ([ec53bea](https://github.com/trvon/paperbridge/commit/ec53bead2a7258526ef98618a9289f9372140342))
* cleaning cli commands ([f500a56](https://github.com/trvon/paperbridge/commit/f500a565ee91f542a5b881f806d3a03fe10cc9f7))
* **cli,mcp:** add papers refs|cited-by|related and get_citations ([66af5a0](https://github.com/trvon/paperbridge/commit/66af5a0b668388486ffa9fb9cfe5269f5d1065ea))
* **cli:** make JSON output opt-in ([5a10866](https://github.com/trvon/paperbridge/commit/5a10866c7e129a4706c9264e459b33b9516fc3ad))
* clippy fixes ([a3cb12b](https://github.com/trvon/paperbridge/commit/a3cb12b889037018b794020b7413166c7cd35ab3))
* **cpp:** add browser start, status and stop ([75efd56](https://github.com/trvon/paperbridge/commit/75efd56e18704e403490043dc8d5816e76fd5624))
* **cpp:** add config and shell completions ([b13f4a4](https://github.com/trvon/paperbridge/commit/b13f4a46aa829d53229e780a63e764f888444373))
* **cpp:** add the C++23 rewrite beside the Rust release ([b49c501](https://github.com/trvon/paperbridge/commit/b49c5015c44f8c4009685f94108d97a1d2ed89ad))
* **cpp:** fetch lists of papers, save PDFs and start Chrome by itself ([d701a35](https://github.com/trvon/paperbridge/commit/d701a3575de276acbd2e2c29d2619fc7140b91c2))
* **cpp:** separate PDF words placed by position, keep library rows in a server ([28e0043](https://github.com/trvon/paperbridge/commit/28e004345e6f4fc60acb1ac84a09ec741fb5905f))
* **cpp:** show authors, year, venue and stored abstracts in search ([fe3dc24](https://github.com/trvon/paperbridge/commit/fe3dc248c89e71dafab570e8c4898d0c02de66c2))
* cut over paperbridge to C++23 rewrite and migrate CI/release workflows ([b8f42e6](https://github.com/trvon/paperbridge/commit/b8f42e6c833ff74b2204763a4257a40dfac841fe))
* dependency refresh, invariant tests, and profiling ([42c2cb2](https://github.com/trvon/paperbridge/commit/42c2cb2972c6cef8d3b43f196828a425334cbdbe))
* expanding tests and improving ci ([dbc9b4c](https://github.com/trvon/paperbridge/commit/dbc9b4c125b250b9fc5a8380aa432dd9ee162470))
* expanding tests and improving ci ([ed8fa9d](https://github.com/trvon/paperbridge/commit/ed8fa9d6b4b799414204e97350668dcc7384203d))
* expanding to more source types, improving tests and documentation ([b26febd](https://github.com/trvon/paperbridge/commit/b26febd51e3ba60c60674d09b321b15d427dbca5))
* experimental CRUD management ([c774322](https://github.com/trvon/paperbridge/commit/c774322d8f50e9f0f071df229d492debf3b40f41))
* hello world ([335a32f](https://github.com/trvon/paperbridge/commit/335a32f666d4430e6c14772964fb7ced05b88c2f))
* hybrid routing for local and cloud routes ([aec4a69](https://github.com/trvon/paperbridge/commit/aec4a694f9dc577e9051bd54d865f80357112804))
* improve CLI design philosphy and add embedded skill file ([5452006](https://github.com/trvon/paperbridge/commit/5452006e1d86a94a3612430a9b360ebafafc8384))
* improving config to direct users to local usage ([7028691](https://github.com/trvon/paperbridge/commit/702869161b1c64d806bcc9776bb971388a3ed46b))
* **index:** replace bincode with postcard behind a versioned header ([ab108c1](https://github.com/trvon/paperbridge/commit/ab108c1293d9eca7d1fe580ec9e9c8e66864ac99))
* **mcp:** upgrade rmcp 1.8 -&gt; 3.7 ([06ce3db](https://github.com/trvon/paperbridge/commit/06ce3db4f84aa8b462667422a0d5c0d9a26ac9b7))
* **notices:** retraction/correction notices on resolve_doi and open_paper ([f898efe](https://github.com/trvon/paperbridge/commit/f898efefd58d181fb5c3cc5e86a16995760a6ed0))
* npm install path ([bbefcf3](https://github.com/trvon/paperbridge/commit/bbefcf3f9484d5704ad43dd4a557e055b1321c5f))
* **offline:** add papers verify --repair to recover valid orphan PDFs and prune invalid files ([e9de72c](https://github.com/trvon/paperbridge/commit/e9de72caff2ea65a015b4f6784f2634c6169c336))
* **offline:** add provider mirrors, proxy support, durable mirror queue, and resilience tests ([cc0c4cf](https://github.com/trvon/paperbridge/commit/cc0c4cf094ac341ac919a95d1a1e31f3824fee5f))
* paperseed with yams backend. Experimental update ([cdc1d8c](https://github.com/trvon/paperbridge/commit/cdc1d8c23a524d38512f0fe8bfa917e5e731d23e))
* **paperseed:** replace hand-rolled PDF extractor with pdf-extract ([712ebdd](https://github.com/trvon/paperbridge/commit/712ebdd16d2f0c336cc4953a3dd8394e5704cee5))
* **papers:** enrich resolve-doi + bibtex, harden dblp, add search audit & verbatim snippets ([7a51091](https://github.com/trvon/paperbridge/commit/7a51091db2a4de5947209daeaff8251e042c34d5))
* **papers:** enrich resolve-doi + bibtex, harden dblp, add search audit & verbatim snippets ([b89090a](https://github.com/trvon/paperbridge/commit/b89090a9526ae5c341894b107b1834bd5da3777e))
* **papers:** fetch full text through a signed-in Chrome; access and extraction fixes ([8a4fe74](https://github.com/trvon/paperbridge/commit/8a4fe74c1479fe77f5c16d5baa5bd35999fda4c7))
* **papers:** fetch full text through the operator's signed-in Chrome ([bfa1c2f](https://github.com/trvon/paperbridge/commit/bfa1c2fb96fef29de851c8f8b6db4cc5de7df9e7))
* PDF text extraction during import + dual-path caching tests ([30ce857](https://github.com/trvon/paperbridge/commit/30ce8570568ff9f9eb200c7fad2f03ecb7df1ee8))
* **read:** bound and harden paper output ([e07ede3](https://github.com/trvon/paperbridge/commit/e07ede333df8be58b4d277e114b4a199d683e226))
* refinements logs in output and scholarapi add ([be3152f](https://github.com/trvon/paperbridge/commit/be3152fce2ba0c296199204b4ba5da153f7b0586))
* release please and docs update ([9b623f2](https://github.com/trvon/paperbridge/commit/9b623f29d9f58474695a25cbf7ee98ee2e60bbfb))
* **research:** integrate verified YAMS paper workflows ([a777587](https://github.com/trvon/paperbridge/commit/a777587e1cbe8cf156ce12b6243d956309f1f291))
* **resilience:** wave 1 offline-first networking, fallbacks, and archival ingestion ([29c3762](https://github.com/trvon/paperbridge/commit/29c37629bb407c6bd7318f7175291129729e9190))
* **resilience:** wave 2 FTS5 BM25, offline_mode, response cache, verify/merge/grimmory export ([59b8f12](https://github.com/trvon/paperbridge/commit/59b8f1291678fde9818404e6e9167bb24595725a))
* **retrieval:** BM25F cache index + fix build & saturation ([bc8d4b4](https://github.com/trvon/paperbridge/commit/bc8d4b423f9125529c218622daaa427c20088973))
* search pagination + natural-language cache retrieval ([c9e988d](https://github.com/trvon/paperbridge/commit/c9e988da9ab7cdf2f9e8e4add99c8d597af38f9f))
* **search:** normalize DOI/arXiv queries and tighten title ranking ([311f276](https://github.com/trvon/paperbridge/commit/311f276df7b51e67aea0b6cc3360d1f7ab9dc9d9))
* security fixes ([acd78f5](https://github.com/trvon/paperbridge/commit/acd78f5359be316ce35e587eacac6c9755f5f1f1))
* structured paper return for llm search, documentation cleanups and expanding configuration ([50a3fcf](https://github.com/trvon/paperbridge/commit/50a3fcf7ed3647af142dc2ff120072f62814495e))
* **update:** add paperbridge update and passive release nag ([8cd40f1](https://github.com/trvon/paperbridge/commit/8cd40f1972942f59082badcee01343a59c03dee7))


### Bug Fixes

* **access:** unencoded EZproxy targets and resolver-menu route hints ([83b0690](https://github.com/trvon/paperbridge/commit/83b06905b36af51accc021b3c1b7dea4b2a67646))
* **agent:** harden model output contracts ([#35](https://github.com/trvon/paperbridge/issues/35)) ([93a165b](https://github.com/trvon/paperbridge/commit/93a165bd0021b3f5497dcd68de77de699b6f5d88))
* audit round 2 — ranker + yams hardening ([e565352](https://github.com/trvon/paperbridge/commit/e56535206adc77797b18ad6332096c9423842dad))
* **books:** address Copilot review feedback on chapter identities, TOC, and chunking ([077d023](https://github.com/trvon/paperbridge/commit/077d023f42bbc346cf3a7e728f5860f2d829fa9f))
* cached paper structure returns metadata even without fulltext ([1999b47](https://github.com/trvon/paperbridge/commit/1999b47796a35f6b7b5eecda61bfacc55469974c))
* cargo fmt formatting ([f876fc1](https://github.com/trvon/paperbridge/commit/f876fc1f5d3c74b74a73609e992fd53b10f18bd7))
* **cargo:** cargo update ([8fe8c7b](https://github.com/trvon/paperbridge/commit/8fe8c7bb5e8c50e87f1f3e7c6873bda392ac53b4))
* ci fix for unix installs ([0e2ee79](https://github.com/trvon/paperbridge/commit/0e2ee79d06a96f6b49a2daada32e9e51d7e60e05))
* **ci:** detect sent writes via upload/pretransfer info and skip broken Windows ucrt64 pdftotext ([cba7637](https://github.com/trvon/paperbridge/commit/cba76378589702545670768f1637cf538c7e58d9))
* **ci:** measure shared rate-limit elapsed time from timestamp write in citations test ([e625fbd](https://github.com/trvon/paperbridge/commit/e625fbd090ec020f69b6a844523e8aed28c32c10))
* **citations:** expose the source-reported total as an estimate ([f97f904](https://github.com/trvon/paperbridge/commit/f97f904ee042b8dd95e01c12c8818ed1f2fb3e18))
* **citations:** expose the source-reported total as an estimate ([a7e5300](https://github.com/trvon/paperbridge/commit/a7e53008cfbce28a3da3e7ba2e6f0b062d0a66d0))
* **citations:** read across versions, fit the MCP budget, order merges ([764ad5c](https://github.com/trvon/paperbridge/commit/764ad5c22162dd7a0af92e13bb59f77cf8ca6e0b))
* **citations:** shared rate/daily budgets, counted retries, distinct paging ([e417f7f](https://github.com/trvon/paperbridge/commit/e417f7f61ac1157df50e8c9c02f6cce0081123ec))
* **citegraph:** class-level undo veto; redo lifts its separation ([66bbe62](https://github.com/trvon/paperbridge/commit/66bbe62a664a7d95f7e635050a73fbf3e837b725))
* **citegraph:** per-id works, recomputed classes, generation-stamped staleness ([f0867cc](https://github.com/trvon/paperbridge/commit/f0867cc0bba79351da4859096b39bd0e5a7597e8))
* **citegraph:** undo only the outermost merge of a class ([c9db93b](https://github.com/trvon/paperbridge/commit/c9db93bfdf8ab9872bcf03bd49b3fea41625e445))
* **citegraph:** version split only for the outermost merge (rule 12) ([56d1db1](https://github.com/trvon/paperbridge/commit/56d1db164e27814ba3dd0b2894a3e6713b23b5d7))
* **cpp:** fetch past an uncovered proxy site and read PDFs Chrome saves ([80d74be](https://github.com/trvon/paperbridge/commit/80d74be879ab0694c6a63023535170ac4d951124))
* **crossref:** retry DOI resolution with the legacy form on 404 ([b552bef](https://github.com/trvon/paperbridge/commit/b552bef9f44ea42f0f15ddce814034a74652ed1d))
* **deps:** bump url to 2.5.9 and ignore chrono unmaintained advisory ([504fada](https://github.com/trvon/paperbridge/commit/504fadaad9b72a4c75bb3bbd3a20e5e4ad3b116c))
* **deps:** update serde and serde_json for RustSec advisories ([a1d2383](https://github.com/trvon/paperbridge/commit/a1d238352740a81abf09e034651b59552a08851f))
* **dev:** support local opengrep CLI ([565a1ea](https://github.com/trvon/paperbridge/commit/565a1ea1e5175af799a53a3ef7e75c9e9e8d1eb5))
* **fetch:** a journal-level landing page falls through to the publisher and DOI routes ([b70671b](https://github.com/trvon/paperbridge/commit/b70671b89e481e959000e82d7076fefe8d0466bd))
* **fetch:** http publisher routes, journal-level landings, yams metadata commas ([49ac8f1](https://github.com/trvon/paperbridge/commit/49ac8f1a7b8b7e931350d159085ea909776b617d))
* **fetch:** mark fetch_paper as destructive in its MCP annotations ([f4bef67](https://github.com/trvon/paperbridge/commit/f4bef67993d88c1b7614c40814eb1cc66dd18ad0))
* **fetch:** match provider hosts by whole labels, proxied forms only under the configured gateway ([dea009a](https://github.com/trvon/paperbridge/commit/dea009a78a1401b58e6af920db9eee4a0b948119))
* **fetch:** open routes never return a database menu or sign-in ([3ca7ba9](https://github.com/trvon/paperbridge/commit/3ca7ba955d529f27349f76e7f5918e91816a7452))
* **fetch:** probe ws:// endpoints, report a stop that did not happen, count cookies as a browser sends them ([bf31be8](https://github.com/trvon/paperbridge/commit/bf31be8354c5e2043588b5a4c0a57286745630c2))
* **fetch:** wrap http:// publisher pages as https; report preview-only pages as not_entitled ([69f1f1a](https://github.com/trvon/paperbridge/commit/69f1f1afb7c875ee39ed9bf74ee6fd6e85a8d1bb))
* fixing api to improve reliability of queries ([1b42038](https://github.com/trvon/paperbridge/commit/1b42038236b80d1175dc5b6973dcecc0ff0c29d2))
* fixing mcp search ([79a11f7](https://github.com/trvon/paperbridge/commit/79a11f741e8d943557a47ffc9eaab49e7a6aa8d0))
* harden agent search and open workflows ([fbca02f](https://github.com/trvon/paperbridge/commit/fbca02f563b432ec96297fa549d703c99eaaa47e))
* **ids:** keep every DOI the old normalizer accepted; legacy lookup forms ([2c7b3b8](https://github.com/trvon/paperbridge/commit/2c7b3b8b4fcb17e906b28f11284915be4125d055))
* invariant test suite and the bugs it found ([0588447](https://github.com/trvon/paperbridge/commit/0588447d49740cf61523ca9ec0132fc8b8fdefa1))
* local improvements and checkpoint ([9d30f72](https://github.com/trvon/paperbridge/commit/9d30f7240894ba97553792aa68c7c708cc59f0ec))
* **notices:** bound OpenAlex check, report coverage, harden parsing ([95d20be](https://github.com/trvon/paperbridge/commit/95d20be4db339430d10930c30193c154b718c437))
* **notices:** route OpenAlex check via send_once, keep retractions under cap ([f9a61a8](https://github.com/trvon/paperbridge/commit/f9a61a8aaeeba9cb3d58a5c2e1744bf3464a71f9))
* **open:** require exact cache identity matches ([9299497](https://github.com/trvon/paperbridge/commit/9299497546ff6969e09a08ae01a26548c6f63563))
* **papers:** advertise all 11 sources and harden OpenReview client ([d1ffa0d](https://github.com/trvon/paperbridge/commit/d1ffa0d6039a54fd083c8e2c5bbd7d80f2b33bff))
* **paperseed:** contain PDF library panics and allow replacing stored full text ([c9e5cc2](https://github.com/trvon/paperbridge/commit/c9e5cc296a5942e64b0e3a56e1f73f4cd37250c2))
* **paperseed:** harden local corpus ([5825371](https://github.com/trvon/paperbridge/commit/5825371d713c9be9550903b3b9da17b4e951ced8))
* **paperseed:** yams add metadata values without commas ([970a66f](https://github.com/trvon/paperbridge/commit/970a66f02013e6f76a7b89461a379890cdff627d))
* query norm, docker arg gate, abstract dedup ([4616ffa](https://github.com/trvon/paperbridge/commit/4616ffa6a4e03f91796ec56ae990e85fb182f8e8))
* **query_paper:** rename abstract_note JSON key to abstract ([b43aa50](https://github.com/trvon/paperbridge/commit/b43aa50cbb213224911b2023f6a77a1323cbdb34))
* **release:** restore vX.Y.Z tags so npm publish gets a valid version ([31aaf2c](https://github.com/trvon/paperbridge/commit/31aaf2c75b38cc23ad0db296a0124e2bcb50d8d1))
* **release:** restore vX.Y.Z tags so npm publish works ([4707f87](https://github.com/trvon/paperbridge/commit/4707f876ad9dbec905aac3c43647f44c17258d6e))
* **review:** address Copilot review feedback on audit metadata and verbatim snippets ([2d73a01](https://github.com/trvon/paperbridge/commit/2d73a01bf109e57d15372213690021fc707d1b93))
* **search:** gate cache results and update PDF deps ([5122c60](https://github.com/trvon/paperbridge/commit/5122c6007290ad21aa37568342993045085039aa))
* **search:** resolve identifiers and rank query coverage ([eabda62](https://github.com/trvon/paperbridge/commit/eabda626c7ed35ff8eedf3a7fd1ee43f2d0dfd74))
* security fixes ([e0d3869](https://github.com/trvon/paperbridge/commit/e0d38695f2f64dfa762fc3dbfcb1a06e695bdad3))
* updating skill file ([d043e4a](https://github.com/trvon/paperbridge/commit/d043e4a3dfbba195bb5db834f64b2f402e9549bc))


### Performance Improvements

* **citegraph:** O(class) joins with explicit class member lists ([6d5b65c](https://github.com/trvon/paperbridge/commit/6d5b65cac044b63b0335a5099dd2e7f8c0e1a291))
* **fetch:** a PDF document is final without the redirect settle ([4e4cd76](https://github.com/trvon/paperbridge/commit/4e4cd76f70c6c8ddc072c0658e1ec1e340f74152))
* **fetch:** faster PDF transfer, settle and extraction ([9714006](https://github.com/trvon/paperbridge/commit/9714006e06a927b28251c4929969543134b06f15))
* **fetch:** read the fetched PDF through IO.read on a Blob stream ([2951c59](https://github.com/trvon/paperbridge/commit/2951c594454aab8251e147f103624260c038858e))
* **fetch:** run pdftotext while the built-in extractor works ([7d16871](https://github.com/trvon/paperbridge/commit/7d16871abd0baad01aedbc8f9e2fe8cc08825e5b))
* span timings, benchmarks, faster index search, dedupe and cache ([8ce536d](https://github.com/trvon/paperbridge/commit/8ce536d3e3511e916a9020f5285c744903ff1ff4))

## [2.5.0](https://github.com/trvon/paperbridge/compare/v2.4.0...v2.5.0) (2026-12-06)


### Features

* **papers:** enrich resolve-doi + bibtex, harden dblp, add search audit & verbatim snippets ([7a51091](https://github.com/trvon/paperbridge/commit/7a51091db2a4de5947209daeaff8251e042c34d5))
* **papers:** enrich resolve-doi + bibtex, harden dblp, add search audit & verbatim snippets ([b89090a](https://github.com/trvon/paperbridge/commit/b89090a9526ae5c341894b107b1834bd5da3777e))


### Bug Fixes

* **review:** address Copilot review feedback on audit metadata and verbatim snippets ([2d73a01](https://github.com/trvon/paperbridge/commit/2d73a01bf109e57d15372213690021fc707d1b93))

## [2.4.0](https://github.com/trvon/paperbridge/compare/v2.3.0...v2.4.0) (2026-11-23)


### Features

* **citations:** read-through refs, cited-by and related over citegraph ([18261bd](https://github.com/trvon/paperbridge/commit/18261bd53e5a363624f992b66cf8e92db36e2a94))
* **citations:** send the configured OpenAlex API key ([6e3f530](https://github.com/trvon/paperbridge/commit/6e3f53013fcf58ffd3405012f95f9940655cd8f5))
* **citegraph:** add SQLite citation store crate and shared ID normalizer ([b757b31](https://github.com/trvon/paperbridge/commit/b757b31324620fa4bb31ddf78599918e93ff9cc6))
* **citegraph:** SQLite citation store and read-through citation commands (stage 2) ([ec53bea](https://github.com/trvon/paperbridge/commit/ec53bead2a7258526ef98618a9289f9372140342))
* **cli,mcp:** add papers refs|cited-by|related and get_citations ([66af5a0](https://github.com/trvon/paperbridge/commit/66af5a0b668388486ffa9fb9cfe5269f5d1065ea))
* **notices:** retraction/correction notices on resolve_doi and open_paper ([f898efe](https://github.com/trvon/paperbridge/commit/f898efefd58d181fb5c3cc5e86a16995760a6ed0))


### Bug Fixes

* **citations:** expose the source-reported total as an estimate ([f97f904](https://github.com/trvon/paperbridge/commit/f97f904ee042b8dd95e01c12c8818ed1f2fb3e18))
* **citations:** expose the source-reported total as an estimate ([a7e5300](https://github.com/trvon/paperbridge/commit/a7e53008cfbce28a3da3e7ba2e6f0b062d0a66d0))
* **citations:** read across versions, fit the MCP budget, order merges ([764ad5c](https://github.com/trvon/paperbridge/commit/764ad5c22162dd7a0af92e13bb59f77cf8ca6e0b))
* **citations:** shared rate/daily budgets, counted retries, distinct paging ([e417f7f](https://github.com/trvon/paperbridge/commit/e417f7f61ac1157df50e8c9c02f6cce0081123ec))
* **citegraph:** class-level undo veto; redo lifts its separation ([66bbe62](https://github.com/trvon/paperbridge/commit/66bbe62a664a7d95f7e635050a73fbf3e837b725))
* **citegraph:** per-id works, recomputed classes, generation-stamped staleness ([f0867cc](https://github.com/trvon/paperbridge/commit/f0867cc0bba79351da4859096b39bd0e5a7597e8))
* **citegraph:** undo only the outermost merge of a class ([c9db93b](https://github.com/trvon/paperbridge/commit/c9db93bfdf8ab9872bcf03bd49b3fea41625e445))
* **citegraph:** version split only for the outermost merge (rule 12) ([56d1db1](https://github.com/trvon/paperbridge/commit/56d1db164e27814ba3dd0b2894a3e6713b23b5d7))
* **crossref:** retry DOI resolution with the legacy form on 404 ([b552bef](https://github.com/trvon/paperbridge/commit/b552bef9f44ea42f0f15ddce814034a74652ed1d))
* **deps:** bump url to 2.5.9 and ignore chrono unmaintained advisory ([504fada](https://github.com/trvon/paperbridge/commit/504fadaad9b72a4c75bb3bbd3a20e5e4ad3b116c))
* **ids:** keep every DOI the old normalizer accepted; legacy lookup forms ([2c7b3b8](https://github.com/trvon/paperbridge/commit/2c7b3b8b4fcb17e906b28f11284915be4125d055))
* **notices:** bound OpenAlex check, report coverage, harden parsing ([95d20be](https://github.com/trvon/paperbridge/commit/95d20be4db339430d10930c30193c154b718c437))
* **notices:** route OpenAlex check via send_once, keep retractions under cap ([f9a61a8](https://github.com/trvon/paperbridge/commit/f9a61a8aaeeba9cb3d58a5c2e1744bf3464a71f9))
* updating skill file ([d043e4a](https://github.com/trvon/paperbridge/commit/d043e4a3dfbba195bb5db834f64b2f402e9549bc))


### Performance Improvements

* **citegraph:** O(class) joins with explicit class member lists ([6d5b65c](https://github.com/trvon/paperbridge/commit/6d5b65cac044b63b0335a5099dd2e7f8c0e1a291))

## [2.3.0](https://github.com/trvon/paperbridge/compare/v2.2.1...v2.3.0) (2026-11-13)


### Features

* **papers:** fetch full text through a signed-in Chrome; access and extraction fixes ([8a4fe74](https://github.com/trvon/paperbridge/commit/8a4fe74c1479fe77f5c16d5baa5bd35999fda4c7))
* **papers:** fetch full text through the operator's signed-in Chrome ([bfa1c2f](https://github.com/trvon/paperbridge/commit/bfa1c2fb96fef29de851c8f8b6db4cc5de7df9e7))


### Bug Fixes

* **access:** unencoded EZproxy targets and resolver-menu route hints ([83b0690](https://github.com/trvon/paperbridge/commit/83b06905b36af51accc021b3c1b7dea4b2a67646))
* **fetch:** a journal-level landing page falls through to the publisher and DOI routes ([b70671b](https://github.com/trvon/paperbridge/commit/b70671b89e481e959000e82d7076fefe8d0466bd))
* **fetch:** http publisher routes, journal-level landings, yams metadata commas ([49ac8f1](https://github.com/trvon/paperbridge/commit/49ac8f1a7b8b7e931350d159085ea909776b617d))
* **fetch:** mark fetch_paper as destructive in its MCP annotations ([f4bef67](https://github.com/trvon/paperbridge/commit/f4bef67993d88c1b7614c40814eb1cc66dd18ad0))
* **fetch:** match provider hosts by whole labels, proxied forms only under the configured gateway ([dea009a](https://github.com/trvon/paperbridge/commit/dea009a78a1401b58e6af920db9eee4a0b948119))
* **fetch:** open routes never return a database menu or sign-in ([3ca7ba9](https://github.com/trvon/paperbridge/commit/3ca7ba955d529f27349f76e7f5918e91816a7452))
* **fetch:** probe ws:// endpoints, report a stop that did not happen, count cookies as a browser sends them ([bf31be8](https://github.com/trvon/paperbridge/commit/bf31be8354c5e2043588b5a4c0a57286745630c2))
* **fetch:** wrap http:// publisher pages as https; report preview-only pages as not_entitled ([69f1f1a](https://github.com/trvon/paperbridge/commit/69f1f1afb7c875ee39ed9bf74ee6fd6e85a8d1bb))
* **paperseed:** contain PDF library panics and allow replacing stored full text ([c9e5cc2](https://github.com/trvon/paperbridge/commit/c9e5cc296a5942e64b0e3a56e1f73f4cd37250c2))
* **paperseed:** yams add metadata values without commas ([970a66f](https://github.com/trvon/paperbridge/commit/970a66f02013e6f76a7b89461a379890cdff627d))


### Performance Improvements

* **fetch:** a PDF document is final without the redirect settle ([4e4cd76](https://github.com/trvon/paperbridge/commit/4e4cd76f70c6c8ddc072c0658e1ec1e340f74152))
* **fetch:** faster PDF transfer, settle and extraction ([9714006](https://github.com/trvon/paperbridge/commit/9714006e06a927b28251c4929969543134b06f15))
* **fetch:** read the fetched PDF through IO.read on a Blob stream ([2951c59](https://github.com/trvon/paperbridge/commit/2951c594454aab8251e147f103624260c038858e))
* **fetch:** run pdftotext while the built-in extractor works ([7d16871](https://github.com/trvon/paperbridge/commit/7d16871abd0baad01aedbc8f9e2fe8cc08825e5b))

## [2.2.1](https://github.com/trvon/paperbridge/compare/v2.2.0...v2.2.1) (2026-10-30)


### Bug Fixes

* **release:** restore vX.Y.Z tags so npm publish gets a valid version ([31aaf2c](https://github.com/trvon/paperbridge/commit/31aaf2c75b38cc23ad0db296a0124e2bcb50d8d1))
* **release:** restore vX.Y.Z tags so npm publish works ([4707f87](https://github.com/trvon/paperbridge/commit/4707f876ad9dbec905aac3c43647f44c17258d6e))

## [2.2.0](https://github.com/trvon/paperbridge/compare/paperbridge-v2.1.0...paperbridge-v2.2.0) (2026-10-26)


### Features

* dependency refresh, invariant tests, and profiling ([42c2cb2](https://github.com/trvon/paperbridge/commit/42c2cb2972c6cef8d3b43f196828a425334cbdbe))
* **index:** replace bincode with postcard behind a versioned header ([ab108c1](https://github.com/trvon/paperbridge/commit/ab108c1293d9eca7d1fe580ec9e9c8e66864ac99))
* **mcp:** upgrade rmcp 1.8 -&gt; 3.7 ([06ce3db](https://github.com/trvon/paperbridge/commit/06ce3db4f84aa8b462667422a0d5c0d9a26ac9b7))


### Bug Fixes

* invariant test suite and the bugs it found ([0588447](https://github.com/trvon/paperbridge/commit/0588447d49740cf61523ca9ec0132fc8b8fdefa1))


### Performance Improvements

* span timings, benchmarks, faster index search, dedupe and cache ([8ce536d](https://github.com/trvon/paperbridge/commit/8ce536d3e3511e916a9020f5285c744903ff1ff4))

## [2.1.0](https://github.com/trvon/paperbridge/compare/paperbridge-v2.0.0...paperbridge-v2.1.0) (2026-10-03)


### Features

* **books:** add technical book discovery, toc extraction, and chapter slicing ([c9e281f](https://github.com/trvon/paperbridge/commit/c9e281f7260d07d9242c6478c2dc17aa05a27992))
* **books:** add technical book discovery, toc extraction, and chapter slicing ([#46](https://github.com/trvon/paperbridge/issues/46)) ([8a88d98](https://github.com/trvon/paperbridge/commit/8a88d983d5adf4655b7094302c3454b9190bc824))


### Bug Fixes

* **books:** address Copilot review feedback on chapter identities, TOC, and chunking ([077d023](https://github.com/trvon/paperbridge/commit/077d023f42bbc346cf3a7e728f5860f2d829fa9f))

## [2.0.0](https://github.com/trvon/paperbridge/compare/paperbridge-v1.0.1...paperbridge-v2.0.0) (2026-09-07)


### ⚠ BREAKING CHANGES

* **agent:** library totals may be null; structure opens return outlines; MCP query_paper wraps selections in {value}. See docs/design/model-output-remediation.md for migration and limitations.
* **cli:** structured commands now print human-readable output by default. Pass --json for machine-readable success and runtime error envelopes. Paperseed corpus export defaults to BibTeX.

### Features

* **access:** add institutional holdings resolution ([23d3346](https://github.com/trvon/paperbridge/commit/23d334647a174df94409041ff82859052349ec30))
* adding auto complete and update Cargo ([c651c7d](https://github.com/trvon/paperbridge/commit/c651c7dcfa942410e2b6f46567d6a938d4a7651e))
* adding doi / crossref validation ([4e96df0](https://github.com/trvon/paperbridge/commit/4e96df02d72eaef64995b122c9cde42332c55c8b))
* adding paper search router that support api for huggingface and SemanticScholar ([3fdcc8b](https://github.com/trvon/paperbridge/commit/3fdcc8b34e7baa00186234d6ac3b2364a0676df2))
* adding skill command for better agent steering. Fixing format issues ([13f8662](https://github.com/trvon/paperbridge/commit/13f8662ecdd2ccf1990334eaa5eef5f2e3bdfea8))
* agent-first search envelopes, open_paper, and compact hits ([065d8dc](https://github.com/trvon/paperbridge/commit/065d8dc14b7112106e0229829136d331b0782a62))
* ci preparation for easy install ([dace435](https://github.com/trvon/paperbridge/commit/dace4355263e9ef8a72545109d11d1d7eeb8398d))
* cleaning cli commands ([f500a56](https://github.com/trvon/paperbridge/commit/f500a565ee91f542a5b881f806d3a03fe10cc9f7))
* **cli:** make JSON output opt-in ([5a10866](https://github.com/trvon/paperbridge/commit/5a10866c7e129a4706c9264e459b33b9516fc3ad))
* clippy fixes ([a3cb12b](https://github.com/trvon/paperbridge/commit/a3cb12b889037018b794020b7413166c7cd35ab3))
* expanding tests and improving ci ([dbc9b4c](https://github.com/trvon/paperbridge/commit/dbc9b4c125b250b9fc5a8380aa432dd9ee162470))
* expanding tests and improving ci ([ed8fa9d](https://github.com/trvon/paperbridge/commit/ed8fa9d6b4b799414204e97350668dcc7384203d))
* expanding to more source types, improving tests and documentation ([b26febd](https://github.com/trvon/paperbridge/commit/b26febd51e3ba60c60674d09b321b15d427dbca5))
* experimental CRUD management ([c774322](https://github.com/trvon/paperbridge/commit/c774322d8f50e9f0f071df229d492debf3b40f41))
* hello world ([335a32f](https://github.com/trvon/paperbridge/commit/335a32f666d4430e6c14772964fb7ced05b88c2f))
* hybrid routing for local and cloud routes ([aec4a69](https://github.com/trvon/paperbridge/commit/aec4a694f9dc577e9051bd54d865f80357112804))
* improve CLI design philosphy and add embedded skill file ([5452006](https://github.com/trvon/paperbridge/commit/5452006e1d86a94a3612430a9b360ebafafc8384))
* improving config to direct users to local usage ([7028691](https://github.com/trvon/paperbridge/commit/702869161b1c64d806bcc9776bb971388a3ed46b))
* npm install path ([bbefcf3](https://github.com/trvon/paperbridge/commit/bbefcf3f9484d5704ad43dd4a557e055b1321c5f))
* paperseed with yams backend. Experimental update ([cdc1d8c](https://github.com/trvon/paperbridge/commit/cdc1d8c23a524d38512f0fe8bfa917e5e731d23e))
* **paperseed:** replace hand-rolled PDF extractor with pdf-extract ([712ebdd](https://github.com/trvon/paperbridge/commit/712ebdd16d2f0c336cc4953a3dd8394e5704cee5))
* PDF text extraction during import + dual-path caching tests ([30ce857](https://github.com/trvon/paperbridge/commit/30ce8570568ff9f9eb200c7fad2f03ecb7df1ee8))
* **read:** bound and harden paper output ([e07ede3](https://github.com/trvon/paperbridge/commit/e07ede333df8be58b4d277e114b4a199d683e226))
* refinements logs in output and scholarapi add ([be3152f](https://github.com/trvon/paperbridge/commit/be3152fce2ba0c296199204b4ba5da153f7b0586))
* release please and docs update ([9b623f2](https://github.com/trvon/paperbridge/commit/9b623f29d9f58474695a25cbf7ee98ee2e60bbfb))
* **research:** integrate verified YAMS paper workflows ([a777587](https://github.com/trvon/paperbridge/commit/a777587e1cbe8cf156ce12b6243d956309f1f291))
* **retrieval:** BM25F cache index + fix build & saturation ([bc8d4b4](https://github.com/trvon/paperbridge/commit/bc8d4b423f9125529c218622daaa427c20088973))
* search pagination + natural-language cache retrieval ([c9e988d](https://github.com/trvon/paperbridge/commit/c9e988da9ab7cdf2f9e8e4add99c8d597af38f9f))
* **search:** normalize DOI/arXiv queries and tighten title ranking ([311f276](https://github.com/trvon/paperbridge/commit/311f276df7b51e67aea0b6cc3360d1f7ab9dc9d9))
* security fixes ([acd78f5](https://github.com/trvon/paperbridge/commit/acd78f5359be316ce35e587eacac6c9755f5f1f1))
* structured paper return for llm search, documentation cleanups and expanding configuration ([50a3fcf](https://github.com/trvon/paperbridge/commit/50a3fcf7ed3647af142dc2ff120072f62814495e))
* **update:** add paperbridge update and passive release nag ([8cd40f1](https://github.com/trvon/paperbridge/commit/8cd40f1972942f59082badcee01343a59c03dee7))


### Bug Fixes

* **agent:** harden model output contracts ([#35](https://github.com/trvon/paperbridge/issues/35)) ([93a165b](https://github.com/trvon/paperbridge/commit/93a165bd0021b3f5497dcd68de77de699b6f5d88))
* audit round 2 — ranker + yams hardening ([e565352](https://github.com/trvon/paperbridge/commit/e56535206adc77797b18ad6332096c9423842dad))
* cached paper structure returns metadata even without fulltext ([1999b47](https://github.com/trvon/paperbridge/commit/1999b47796a35f6b7b5eecda61bfacc55469974c))
* cargo fmt formatting ([f876fc1](https://github.com/trvon/paperbridge/commit/f876fc1f5d3c74b74a73609e992fd53b10f18bd7))
* **cargo:** cargo update ([8fe8c7b](https://github.com/trvon/paperbridge/commit/8fe8c7bb5e8c50e87f1f3e7c6873bda392ac53b4))
* ci fix for unix installs ([0e2ee79](https://github.com/trvon/paperbridge/commit/0e2ee79d06a96f6b49a2daada32e9e51d7e60e05))
* **dev:** support local opengrep CLI ([565a1ea](https://github.com/trvon/paperbridge/commit/565a1ea1e5175af799a53a3ef7e75c9e9e8d1eb5))
* fixing api to improve reliability of queries ([1b42038](https://github.com/trvon/paperbridge/commit/1b42038236b80d1175dc5b6973dcecc0ff0c29d2))
* fixing mcp search ([79a11f7](https://github.com/trvon/paperbridge/commit/79a11f741e8d943557a47ffc9eaab49e7a6aa8d0))
* harden agent search and open workflows ([fbca02f](https://github.com/trvon/paperbridge/commit/fbca02f563b432ec96297fa549d703c99eaaa47e))
* local improvements and checkpoint ([9d30f72](https://github.com/trvon/paperbridge/commit/9d30f7240894ba97553792aa68c7c708cc59f0ec))
* **open:** require exact cache identity matches ([9299497](https://github.com/trvon/paperbridge/commit/9299497546ff6969e09a08ae01a26548c6f63563))
* **papers:** advertise all 11 sources and harden OpenReview client ([d1ffa0d](https://github.com/trvon/paperbridge/commit/d1ffa0d6039a54fd083c8e2c5bbd7d80f2b33bff))
* **paperseed:** harden local corpus ([5825371](https://github.com/trvon/paperbridge/commit/5825371d713c9be9550903b3b9da17b4e951ced8))
* query norm, docker arg gate, abstract dedup ([4616ffa](https://github.com/trvon/paperbridge/commit/4616ffa6a4e03f91796ec56ae990e85fb182f8e8))
* **query_paper:** rename abstract_note JSON key to abstract ([b43aa50](https://github.com/trvon/paperbridge/commit/b43aa50cbb213224911b2023f6a77a1323cbdb34))
* **search:** gate cache results and update PDF deps ([5122c60](https://github.com/trvon/paperbridge/commit/5122c6007290ad21aa37568342993045085039aa))
* **search:** resolve identifiers and rank query coverage ([eabda62](https://github.com/trvon/paperbridge/commit/eabda626c7ed35ff8eedf3a7fd1ee43f2d0dfd74))
* security fixes ([e0d3869](https://github.com/trvon/paperbridge/commit/e0d38695f2f64dfa762fc3dbfcb1a06e695bdad3))

## [1.0.1](https://github.com/trvon/paperbridge/compare/v1.0.0...v1.0.1) (2026-07-19)


### Bug Fixes

* **paperseed:** harden local corpus ([5825371](https://github.com/trvon/paperbridge/commit/5825371d713c9be9550903b3b9da17b4e951ced8))

## [1.0.0](https://github.com/trvon/paperbridge/compare/v0.11.1...v1.0.0) (2026-07-12)


### ⚠ BREAKING CHANGES

* **cli:** structured commands now print human-readable output by default. Pass --json for machine-readable success and runtime error envelopes. Paperseed corpus export defaults to BibTeX.

### Features

* agent-first search envelopes, open_paper, and compact hits ([065d8dc](https://github.com/trvon/paperbridge/commit/065d8dc14b7112106e0229829136d331b0782a62))
* **cli:** make JSON output opt-in ([5a10866](https://github.com/trvon/paperbridge/commit/5a10866c7e129a4706c9264e459b33b9516fc3ad))
* **research:** integrate verified YAMS paper workflows ([a777587](https://github.com/trvon/paperbridge/commit/a777587e1cbe8cf156ce12b6243d956309f1f291))


### Bug Fixes

* harden agent search and open workflows ([fbca02f](https://github.com/trvon/paperbridge/commit/fbca02f563b432ec96297fa549d703c99eaaa47e))
* **open:** require exact cache identity matches ([9299497](https://github.com/trvon/paperbridge/commit/9299497546ff6969e09a08ae01a26548c6f63563))
* **search:** resolve identifiers and rank query coverage ([eabda62](https://github.com/trvon/paperbridge/commit/eabda626c7ed35ff8eedf3a7fd1ee43f2d0dfd74))

## [0.11.1](https://github.com/trvon/paperbridge/compare/v0.11.0...v0.11.1) (2026-07-02)


### Bug Fixes

* **search:** gate cache results and update PDF deps ([5122c60](https://github.com/trvon/paperbridge/commit/5122c6007290ad21aa37568342993045085039aa))

## [0.11.0](https://github.com/trvon/paperbridge/compare/v0.10.0...v0.11.0) (2026-06-20)


### Features

* **search:** normalize DOI/arXiv queries and tighten title ranking ([311f276](https://github.com/trvon/paperbridge/commit/311f276df7b51e67aea0b6cc3360d1f7ab9dc9d9))


### Bug Fixes

* audit round 2 — ranker + yams hardening ([e565352](https://github.com/trvon/paperbridge/commit/e56535206adc77797b18ad6332096c9423842dad))
* query norm, docker arg gate, abstract dedup ([4616ffa](https://github.com/trvon/paperbridge/commit/4616ffa6a4e03f91796ec56ae990e85fb182f8e8))

## [0.10.0](https://github.com/trvon/paperbridge/compare/v0.9.0...v0.10.0) (2026-05-26)


### Features

* expanding tests and improving ci ([dbc9b4c](https://github.com/trvon/paperbridge/commit/dbc9b4c125b250b9fc5a8380aa432dd9ee162470))
* expanding tests and improving ci ([ed8fa9d](https://github.com/trvon/paperbridge/commit/ed8fa9d6b4b799414204e97350668dcc7384203d))

## [0.9.0](https://github.com/trvon/paperbridge/compare/v0.8.1...v0.9.0) (2026-05-14)


### Features

* **paperseed:** replace hand-rolled PDF extractor with pdf-extract ([712ebdd](https://github.com/trvon/paperbridge/commit/712ebdd16d2f0c336cc4953a3dd8394e5704cee5))

## [0.8.1](https://github.com/trvon/paperbridge/compare/v0.8.0...v0.8.1) (2026-05-12)


### Bug Fixes

* **query_paper:** rename abstract_note JSON key to abstract ([b43aa50](https://github.com/trvon/paperbridge/commit/b43aa50cbb213224911b2023f6a77a1323cbdb34))

## [0.8.0](https://github.com/trvon/paperbridge/compare/v0.7.0...v0.8.0) (2026-05-09)


### Features

* **retrieval:** BM25F cache index + fix build & saturation ([bc8d4b4](https://github.com/trvon/paperbridge/commit/bc8d4b423f9125529c218622daaa427c20088973))

## [0.7.0](https://github.com/trvon/paperbridge/compare/v0.6.0...v0.7.0) (2026-05-08)


### Features

* paperseed with yams backend. Experimental update ([cdc1d8c](https://github.com/trvon/paperbridge/commit/cdc1d8c23a524d38512f0fe8bfa917e5e731d23e))
* PDF text extraction during import + dual-path caching tests ([30ce857](https://github.com/trvon/paperbridge/commit/30ce8570568ff9f9eb200c7fad2f03ecb7df1ee8))
* search pagination + natural-language cache retrieval ([c9e988d](https://github.com/trvon/paperbridge/commit/c9e988da9ab7cdf2f9e8e4add99c8d597af38f9f))


### Bug Fixes

* cached paper structure returns metadata even without fulltext ([1999b47](https://github.com/trvon/paperbridge/commit/1999b47796a35f6b7b5eecda61bfacc55469974c))

## [0.6.0](https://github.com/trvon/paperbridge/compare/v0.5.0...v0.6.0) (2026-04-28)


### Features

* cleaning cli commands ([f500a56](https://github.com/trvon/paperbridge/commit/f500a565ee91f542a5b881f806d3a03fe10cc9f7))
* refinements logs in output and scholarapi add ([be3152f](https://github.com/trvon/paperbridge/commit/be3152fce2ba0c296199204b4ba5da153f7b0586))


### Bug Fixes

* fixing mcp search ([79a11f7](https://github.com/trvon/paperbridge/commit/79a11f741e8d943557a47ffc9eaab49e7a6aa8d0))

## [0.5.0](https://github.com/trvon/paperbridge/compare/v0.4.0...v0.5.0) (2026-04-25)


### Features

* **update:** add paperbridge update and passive release nag ([8cd40f1](https://github.com/trvon/paperbridge/commit/8cd40f1972942f59082badcee01343a59c03dee7))


### Bug Fixes

* **cargo:** cargo update ([8fe8c7b](https://github.com/trvon/paperbridge/commit/8fe8c7bb5e8c50e87f1f3e7c6873bda392ac53b4))
* **papers:** advertise all 11 sources and harden OpenReview client ([d1ffa0d](https://github.com/trvon/paperbridge/commit/d1ffa0d6039a54fd083c8e2c5bbd7d80f2b33bff))

## [0.4.0](https://github.com/trvon/paperbridge/compare/v0.3.0...v0.4.0) (2026-04-16)


### Features

* adding skill command for better agent steering. Fixing format issues ([13f8662](https://github.com/trvon/paperbridge/commit/13f8662ecdd2ccf1990334eaa5eef5f2e3bdfea8))
* clippy fixes ([a3cb12b](https://github.com/trvon/paperbridge/commit/a3cb12b889037018b794020b7413166c7cd35ab3))
* structured paper return for llm search, documentation cleanups and expanding configuration ([50a3fcf](https://github.com/trvon/paperbridge/commit/50a3fcf7ed3647af142dc2ff120072f62814495e))


### Bug Fixes

* security fixes ([e0d3869](https://github.com/trvon/paperbridge/commit/e0d38695f2f64dfa762fc3dbfcb1a06e695bdad3))

## [0.3.0](https://github.com/trvon/paperbridge/compare/v0.2.0...v0.3.0) (2026-04-15)


### Features

* adding auto complete and update Cargo ([c651c7d](https://github.com/trvon/paperbridge/commit/c651c7dcfa942410e2b6f46567d6a938d4a7651e))
* expanding to more source types, improving tests and documentation ([b26febd](https://github.com/trvon/paperbridge/commit/b26febd51e3ba60c60674d09b321b15d427dbca5))
* improve CLI design philosphy and add embedded skill file ([5452006](https://github.com/trvon/paperbridge/commit/5452006e1d86a94a3612430a9b360ebafafc8384))
* security fixes ([acd78f5](https://github.com/trvon/paperbridge/commit/acd78f5359be316ce35e587eacac6c9755f5f1f1))


### Bug Fixes

* ci fix for unix installs ([0e2ee79](https://github.com/trvon/paperbridge/commit/0e2ee79d06a96f6b49a2daada32e9e51d7e60e05))

## [0.2.0](https://github.com/trvon/paperbridge/compare/v0.1.0...v0.2.0) (2026-04-14)


### Features

* adding paper search router that support api for huggingface and SemanticScholar ([3fdcc8b](https://github.com/trvon/paperbridge/commit/3fdcc8b34e7baa00186234d6ac3b2364a0676df2))
* npm install path ([bbefcf3](https://github.com/trvon/paperbridge/commit/bbefcf3f9484d5704ad43dd4a557e055b1321c5f))

## 0.1.0 (2026-04-10)


### Features

* adding doi / crossref validation ([4e96df0](https://github.com/trvon/paperbridge/commit/4e96df02d72eaef64995b122c9cde42332c55c8b))
* ci preparation for easy install ([dace435](https://github.com/trvon/paperbridge/commit/dace4355263e9ef8a72545109d11d1d7eeb8398d))
* experimental CRUD management ([c774322](https://github.com/trvon/paperbridge/commit/c774322d8f50e9f0f071df229d492debf3b40f41))
* hello world ([335a32f](https://github.com/trvon/paperbridge/commit/335a32f666d4430e6c14772964fb7ced05b88c2f))
* hybrid routing for local and cloud routes ([aec4a69](https://github.com/trvon/paperbridge/commit/aec4a694f9dc577e9051bd54d865f80357112804))
* improving config to direct users to local usage ([7028691](https://github.com/trvon/paperbridge/commit/702869161b1c64d806bcc9776bb971388a3ed46b))
* release please and docs update ([9b623f2](https://github.com/trvon/paperbridge/commit/9b623f29d9f58474695a25cbf7ee98ee2e60bbfb))


### Bug Fixes

* cargo fmt formatting ([f876fc1](https://github.com/trvon/paperbridge/commit/f876fc1f5d3c74b74a73609e992fd53b10f18bd7))
* fixing api to improve reliability of queries ([1b42038](https://github.com/trvon/paperbridge/commit/1b42038236b80d1175dc5b6973dcecc0ff0c29d2))
* local improvements and checkpoint ([9d30f72](https://github.com/trvon/paperbridge/commit/9d30f7240894ba97553792aa68c7c708cc59f0ec))
