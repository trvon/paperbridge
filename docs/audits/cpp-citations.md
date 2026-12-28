# Citation store

`get_citations` and `papers refs`, `cited-by` and `related` keep their lists in
`$XDG_DATA_HOME/paperbridge/citegraph.sqlite` (default `~/.local/share`), in the format
of Rust 2.5.0. Either version can use the file of the other.

| Seam | Contract |
| --- | --- |
| Ownership | `citegraph.cpp` has the file, `citations.cpp` the requests. |
| Transactions | One per call to the store, none during a request. A page and its cursor are saved together. |
| Processes | Any number. A page that another process already saved is not saved again. |
| Order | A page comes from one source, in the order in which papers were first seen. |
| Failure | What was stored is returned, with the failure in `diagnostics`. |

## Limits

| Source | Each call | Rate | Each UTC day |
| --- | --- | --- | --- |
| OpenAlex | 12 requests | 10/s | 20,000 |
| Semantic Scholar | 6 requests | 1/s | 5,000 |

These are the limits of Rust 2.5.0. All processes share the rate and the day through the
file. A 429 is retried once. Semantic Scholar does not page past 10,000 (`capped`).

## Identity

- Papers are joined only if a source gives both IDs for one paper. Two DOIs, or an arXiv
  ID and a DOI, are never joined: a preprint and its published paper are linked as `versions`.
- If IDs contradict what is stored, nothing is joined and the note is `identity_conflict`.
  Rust then returns an empty list without a reason.
- Joins are logged and can be undone. What a person separated stays apart. Neither version
  has a command for that yet.

## Differences from Rust 2.5.0

| Case | C++ |
| --- | --- |
| Lists from both sources | A page has one source's list. `edge_sources` shows both. Rust mixes the lists, so an offset can change its meaning. |
| `include: ["contexts"]` | Pages through the Semantic Scholar list, so each hit can have contexts. |
| Papers that OpenAlex cannot describe | Titled `Untitled work W…` and asked for once. Rust returns an empty title and asks on every call. |
| Empty reference lists | Unknown from either source. |
| Lists stored from Semantic Scholar | Used without a request to OpenAlex. |
| Large offsets | Pages of up to 200 rows instead of 25. |
| A file of another version, or not a database | Left unchanged. The answer has the note `citation_store_unavailable`. |

## Checks

`tests/cpp/citations.py` covers the 15 cases of `tests/citations.rs`, a file that Rust
2.5.0 wrote (`tests/fixtures/citegraph-2.5.sql`), six processes on one list, a deadline
between pages, and files that must not be touched.

On 2026-12-24 Rust, through its public library interface, and C++ answered the same nine
questions from the same synthetic services. All answers matched, except for the suggested
next step. Eight were asked again on the file of the other version. They matched too. The
tables were equal but for the mark on papers that OpenAlex cannot describe.

Not checked: live services.
