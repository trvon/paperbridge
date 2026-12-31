#pragma once
#include <nlohmann/json_fwd.hpp>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <paperbridge/app/outcome.hpp>
#include <paperbridge/app/policy.hpp>

namespace paperbridge {

// Finds one stored paper by paperseed:ID, ID, unique hash prefix, DOI, arXiv ID or ISBN.
// Returns its corpus.json row. Fails with not_found if the corpus has no such paper.
[[nodiscard]] Outcome<nlohmann::json> findPaper(const std::filesystem::path& root,
                                                std::string_view id);
// Adds newly stored text to the search index. Returns false if that failed.
bool indexStored(const std::filesystem::path& root);
// Incrementally indexes a single newly imported paper record. Returns false if that failed.
bool indexStoredPaper(const std::filesystem::path& root, const nlohmann::json& paper);
// The public summary of a corpus.json row.
[[nodiscard]] nlohmann::json paperSummary(const std::filesystem::path& root,
                                          const nlohmann::json& row);
// One BibTeX entry from corpus metadata or resolveDoi output.
[[nodiscard]] std::string bibtex(const nlohmann::json& metadata);
// Import fields from Paperbridge or Zotero metadata.
[[nodiscard]] Outcome<nlohmann::ordered_json> importFields(const nlohmann::json& metadata);

struct QuoteRequest {
    std::string text; // Empty returns the whole page.
    std::optional<std::size_t> page;
    std::size_t context = 160;
    std::size_t limit = 10;
    bool matchCase = false;
};
// Exact passages with their page. Pages are separated by form feeds.
[[nodiscard]] Outcome<nlohmann::json> quotes(std::string_view text, const QuoteRequest& request);

// Verifies corpus.json records against stored files/text blobs and detects orphan files.
[[nodiscard]] Outcome<nlohmann::json> verifyCorpus(const std::filesystem::path& root);
// Recovers valid orphan PDFs into corpus.json + FTS5 and prunes invalid non-PDF/orphan text files.
[[nodiscard]] Outcome<nlohmann::json> repairCorpus(const std::filesystem::path& root);
// Exports stored PDFs into a Grimmory-friendly directory tree:
// <outDir>/<A-Z|0-9>/<Author> - <Title> [<id>].pdf
[[nodiscard]] Outcome<nlohmann::json> exportGrimmoryTree(const std::filesystem::path& root,
                                                         const std::filesystem::path& outDir,
                                                         bool hardlink, bool incremental = false);
// Merges usable records and BLAKE3-verified PDFs from srcRoot into dstRoot.
[[nodiscard]] Outcome<nlohmann::json> mergeCorpus(const std::filesystem::path& dstRoot,
                                                  const std::filesystem::path& srcRoot);
// Walks citegraph refs + local PDF reference extraction for <id> and queues missing OA papers
// into mirror-queue.jsonl.
[[nodiscard]] Outcome<nlohmann::json> seedPaperRefs(const LocalPolicy& policy, std::string_view id,
                                                    std::size_t limit, std::stop_token stop = {});
// Backfills missing authors/venue/year/title on stored papers with DOI or arXiv ID via Crossref.
[[nodiscard]] Outcome<nlohmann::json> enrichCorpus(const LocalPolicy& policy, std::size_t limit,
                                                   bool dryRun, std::size_t concurrency = 4,
                                                   std::stop_token stop = {});
// Computes corpus coverage, year distribution, top venues, and on-disk storage footprint.
[[nodiscard]] Outcome<nlohmann::json> corpusStats(const std::filesystem::path& root);

} // namespace paperbridge
