#pragma once
#include <nlohmann/json_fwd.hpp>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <paperbridge/app/outcome.hpp>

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
                                                         bool hardlink);
// Merges usable records and BLAKE3-verified PDFs from srcRoot into dstRoot.
[[nodiscard]] Outcome<nlohmann::json> mergeCorpus(const std::filesystem::path& dstRoot,
                                                  const std::filesystem::path& srcRoot);

} // namespace paperbridge
