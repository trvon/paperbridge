#pragma once

#include <paperbridge/app/discovery.hpp>
#include <paperbridge/app/outcome.hpp>

#include <filesystem>
#include <span>
#include <string_view>

namespace paperbridge {

inline constexpr Failure kInvalidCorpus{"invalid_corpus",
                                        "Check --corpus and its corpus.json records."};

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

} // namespace paperbridge
