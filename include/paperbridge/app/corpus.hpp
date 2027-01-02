#pragma once

#include <paperbridge/app/discovery.hpp>
#include <paperbridge/app/outcome.hpp>
#include <paperbridge/app/platform.hpp>

#include <cstddef>
#include <filesystem>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace paperbridge {

inline constexpr Failure kInvalidCorpus{"invalid_corpus",
                                        "Check --corpus and its corpus.json records."};

struct CatalogStats {
    std::size_t count = 0;
    std::size_t damaged = 0;
};

struct CachedCorpusStats {
    std::size_t papers = 0;
    std::size_t withPdf = 0;
    std::size_t withFullText = 0;
    std::size_t withYams = 0;
    std::size_t withDoi = 0;
    std::size_t withArxiv = 0;
    std::size_t withAuthors = 0;
    std::size_t withVenue = 0;
    std::size_t withYear = 0;
    std::size_t incompleteMetadata = 0;
    std::size_t damaged = 0;
    std::map<std::string, std::size_t> years;
    std::vector<std::pair<std::string, std::size_t>> topVenues;
};

enum class CatalogRowStatus { Found, NotFound, Ambiguous };

struct CatalogRowLookup {
    CatalogRowStatus status = CatalogRowStatus::NotFound;
    std::string rowJson;
};

[[nodiscard]] std::string contentHash(std::string_view bytes);
[[nodiscard]] Outcome<std::string> loadFile(const std::filesystem::path& file);
[[nodiscard]] Outcome<std::string> loadPdf(const std::filesystem::path& root, std::string_view id,
                                           const std::string& hash);
[[nodiscard]] Outcome<std::string> loadText(const std::filesystem::path& root, std::string_view id,
                                            const std::string& hash);
[[nodiscard]] Outcome<std::size_t> rebuildIndex(const std::filesystem::path& root,
                                                std::span<const CachedPaper> papers);
// Adds stored text that the index lacks. Never removes a row, so parallel imports do not undo
// each other.
[[nodiscard]] Outcome<void> updateIndex(const std::filesystem::path& root,
                                        std::span<const CachedPaper> papers);
// Incrementally indexes a single paper's text if not already present in the FTS5 manifest.
[[nodiscard]] Outcome<void> indexPaper(const std::filesystem::path& root, const CachedPaper& paper);
// Removes a paper's hash from the FTS5 manifest so deleted or replaced records are excluded
// from full-text matches without touching the contentless FTS5 table.
[[nodiscard]] Outcome<void> removeFromIndex(const std::filesystem::path& root,
                                            std::string_view hash);
[[nodiscard]] Outcome<void> matchBodies(const std::filesystem::path& root,
                                        const SearchRequest& request,
                                        std::span<CachedPaper> papers);

// Fast FileStamp-validated reads from the SQLite catalog mirror inside paperbridge-fts.sqlite3.
// Returns std::nullopt on missing index, stale stamp, or unreadable DB (caller falls back to
// corpus.json).
[[nodiscard]] std::optional<CatalogStats>
readCachedCatalogStats(const std::filesystem::path& root);
[[nodiscard]] std::optional<CachedCorpusStats>
readCachedCatalogCorpusStats(const std::filesystem::path& root);
[[nodiscard]] std::optional<std::vector<std::string>>
readCachedCatalogSummaries(const std::filesystem::path& root, std::size_t offset, std::size_t limit,
                           std::size_t* totalOut = nullptr, std::size_t* damagedOut = nullptr);
[[nodiscard]] std::optional<std::vector<CachedPaper>>
readCachedCatalogPapers(const std::filesystem::path& root, std::stop_token stop = {},
                        bool abstracts = false, std::size_t offset = 0,
                        std::size_t limit = std::numeric_limits<std::size_t>::max(),
                        std::size_t* totalOut = nullptr, std::size_t* damagedOut = nullptr);
[[nodiscard]] std::optional<CatalogRowLookup>
readCachedCatalogRow(const std::filesystem::path& root, std::string_view id,
                     bool allowHashPrefix = false, std::string_view doiNorm = {},
                     std::string_view arxivNorm = {}, std::string_view isbnNorm = {});
struct CatalogNormIds {
    std::string doi;
    std::string arxiv;
    std::string isbn;
};

// Best-effort sync of the SQLite catalog mirror when paperbridge-fts.sqlite3 already exists.
// readStamp must be captured before reading corpus.json so concurrent writes cannot stamp stale
// rows with a newer FileStamp.
void syncCatalogCache(const std::filesystem::path& root, const platform::FileStamp& readStamp,
                      std::span<const CachedPaper> papers, std::size_t damaged,
                      std::span<const std::string> summaries = {},
                      std::span<const std::string> rawRows = {},
                      std::span<const CatalogNormIds> normIds = {});

} // namespace paperbridge
