#pragma once

#include <chrono>
#include <cstddef>
#include <expected>
#include <stop_token>
#include <string>
#include <vector>
#include <paperbridge/app/open.hpp>

namespace paperbridge {

struct SearchRequest {
    std::string query;
    std::size_t limit = 10;
    std::size_t offset = 0;
    std::size_t perSource = 10;
    std::stop_token stop{};
    using Clock = std::chrono::steady_clock;
    Clock::time_point deadline = Clock::now() + std::chrono::milliseconds(6000);
    bool snippets = false;
    int yearMin = 0;
    int yearMax = 0;
    std::string authorFilter{};
    std::string sortBy{}; // "", "relevance", "year-desc", "year-asc"

    [[nodiscard]] bool expired() const { return Clock::now() >= deadline; }
};

struct CachedPaper {
    std::string id;
    std::string title;
    std::string doi;
    bool fullText;
    bool pdf;
    std::string hash;
    bool bodyMatch = false;
    double bodyScore = 0.0;
    std::vector<std::string> authors{};
    std::string year{}, venue{}, url{};
    std::string abstractText{}; // Only if the caller asked for abstracts.
    bool yams = false;          // YAMS has it too.
    std::string arxivId{};
    std::string isbn{};
    std::string bodySnippet{};
    std::string titleFolded{};
};

struct SearchHit {
    CachedPaper paper;
    std::string kind;
    double score;
};

struct SearchPage {
    std::vector<SearchHit> hits;
    std::size_t total = 0;
};

[[nodiscard]] std::string normalizedTitle(const std::string& value);
[[nodiscard]] std::string foldedTitleWords(std::string_view value);
[[nodiscard]] std::string normalizedDoi(const std::string& value);
enum class SearchError { InvalidQuery, InvalidWindow, InvalidCatalog, Timeout, Cancelled };

[[nodiscard]] std::expected<SearchPage, SearchError> searchCache(const SearchRequest& request,
                                                                 std::vector<CachedPaper> papers,
                                                                 Source source = Source::Paperseed);

} // namespace paperbridge
