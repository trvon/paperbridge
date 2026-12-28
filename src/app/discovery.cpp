#include <paperbridge/app/discovery.hpp>
#include <paperbridge/app/open.hpp>

#include <utf8proc.h>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <vector>

namespace paperbridge {
namespace {
std::string fold(const std::string& input) {
    if (input.contains('\0')) {
        return {};
    }
    auto* raw = utf8proc_NFKC_Casefold(reinterpret_cast<const utf8proc_uint8_t*>(input.c_str()));
    std::unique_ptr<utf8proc_uint8_t, decltype(&std::free)> buffer(raw, &std::free);
    return raw ? reinterpret_cast<const char*>(raw) : "";
}

std::string words(const std::string& folded) {
    std::string result;
    result.reserve(folded.size());
    for (std::size_t pos = 0; pos < folded.size();) {
        utf8proc_int32_t scalar;
        const auto width =
            utf8proc_iterate(reinterpret_cast<const utf8proc_uint8_t*>(folded.data() + pos),
                             static_cast<utf8proc_ssize_t>(folded.size() - pos), &scalar);
        if (width <= 0) {
            return {};
        }
        const auto category = utf8proc_category(scalar);
        if (category >= UTF8PROC_CATEGORY_LU && category <= UTF8PROC_CATEGORY_NO) {
            result.append(folded, pos, width);
        } else if (!result.empty() && result.back() != ' ') {
            result += ' ';
        }
        pos += width;
    }
    if (result.ends_with(' ')) {
        result.pop_back();
    }
    return result;
}

std::string doiKey(std::string_view value) {
    for (std::string_view prefix : {"https://doi.org/", "http://doi.org/", "doi:"}) {
        if (value.starts_with(prefix)) {
            value.remove_prefix(prefix.size());
            break;
        }
    }
    const auto slash = value.find('/');
    if (!value.starts_with("10.") || slash == value.npos || slash <= 3 ||
        slash + 1 == value.size() ||
        value.substr(3, slash - 3).find_first_not_of("0123456789") != value.npos ||
        value.find_first_of(" \t\n\r") != value.npos) {
        return {};
    }
    return std::string(value);
}

struct Candidate {
    SearchHit hit;
    std::size_t titleLength;
};
} // namespace

std::string normalizedTitle(const std::string& value) {
    return words(fold(value));
}

std::string normalizedDoi(const std::string& value) {
    return doiKey(fold(value));
}

std::expected<SearchPage, SearchError> searchCache(const SearchRequest& request,
                                                   std::vector<CachedPaper> papers, Source source) {
    if (request.limit == 0 || request.limit > 200 || request.perSource == 0 ||
        request.perSource > 200) {
        return std::unexpected(SearchError::InvalidWindow);
    }
    const auto folded = fold(request.query);
    const auto query = words(folded);
    if (query.empty()) {
        return std::unexpected(SearchError::InvalidQuery);
    }
    const auto doi = doiKey(folded);
    const auto phrase = ' ' + query + ' ';
    std::vector<std::string> tokens;
    for (std::size_t start = 0; start < query.size();) {
        auto end = query.find(' ', start);
        tokens.push_back(' ' + query.substr(start, end - start) + ' ');
        if (end == query.npos) {
            break;
        }
        start = end + 1;
    }
    std::ranges::sort(tokens);
    tokens.erase(std::ranges::unique(tokens).begin(), tokens.end());

    std::unordered_set<std::string> ids;
    ids.reserve(papers.size());
    std::vector<Candidate> candidates;
    candidates.reserve(std::min<std::size_t>(papers.size(), 256));
    const Capability metadata[] = {{source, View::Metadata}};
    std::string hit;
    for (auto& paper : papers) {
        if (request.stop.stop_requested())
            return std::unexpected(SearchError::Cancelled);
        if (request.expired())
            return std::unexpected(SearchError::Timeout);
        hit.assign(source == Source::Research ? "research:" : "paperseed:");
        hit.append(paper.id);
        if (!planOpen({.hitId = hit, .paperId = {}}, metadata) || !ids.insert(paper.id).second) {
            return std::unexpected(SearchError::InvalidCatalog);
        }
        paper.doi = normalizedDoi(paper.doi);
        const auto title = words(fold(paper.title));
        const auto padded = ' ' + title + ' ';
        std::string kind;
        double score = 1.0;
        if (!doi.empty()) {
            if (paper.doi != doi) {
                continue;
            }
            kind = "exact_doi";
        } else if (title == query) {
            kind = "exact_title";
        } else if (padded.contains(phrase)) {
            kind = query.contains(' ') ? "phrase" : "tokens";
            score = 0.9;
        } else {
            auto matches = std::ranges::count_if(
                tokens, [&](const auto& token) { return padded.contains(token); });
            if (matches) {
                kind = "tokens";
                score = 0.8 * static_cast<double>(matches) / tokens.size();
            } else if (paper.bodyMatch) {
                kind = "fulltext";
                score = 0; // One word: after every title.
            } else {
                continue;
            }
            // A phrase inside a paper says more than a title with some of its words.
            if (paper.bodyMatch && tokens.size() > 1 &&
                static_cast<std::size_t>(matches) < tokens.size())
                score = 0.79;
        }
        candidates.push_back({{std::move(paper), std::move(kind), score}, title.size()});
    }
    if (request.stop.stop_requested())
        return std::unexpected(SearchError::Cancelled);
    std::ranges::sort(candidates, {}, [](const Candidate& candidate) {
        return std::tuple{-candidate.hit.score, candidate.titleLength,
                          std::string_view(candidate.hit.paper.id)};
    });

    // Reconcile copies before consuming either the source budget or the page offset.
    SearchPage page;
    std::unordered_set<std::string> seen;
    seen.reserve(candidates.size());
    for (auto& candidate : candidates) {
        const auto& key = candidate.hit.paper.doi;
        if (!key.empty() && !seen.insert(key).second) {
            continue;
        }
        if (page.total >= request.offset && page.hits.size() < request.limit) {
            page.hits.push_back(std::move(candidate.hit));
        }
        if (++page.total == request.perSource) {
            break;
        }
    }
    if (request.expired())
        return std::unexpected(SearchError::Timeout);
    return page;
}

} // namespace paperbridge
