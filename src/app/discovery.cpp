#include <paperbridge/app/discovery.hpp>
#include <paperbridge/app/open.hpp>

#include <utf8proc.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <vector>

namespace paperbridge {
namespace {
bool isPureAscii(std::string_view input) noexcept {
    for (unsigned char c : input) {
        if (c == '\0' || c >= 0x80U)
            return false;
    }
    return true;
}

std::string fold(const std::string& input) {
    if (input.empty())
        return {};
    if (isPureAscii(input)) {
        std::string out;
        out.reserve(input.size());
        for (unsigned char c : input)
            out.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c));
        return out;
    }
    if (input.contains('\0')) {
        return {};
    }
    auto* raw = utf8proc_NFKC_Casefold(reinterpret_cast<const utf8proc_uint8_t*>(input.c_str()));
    std::unique_ptr<utf8proc_uint8_t, decltype(&std::free)> buffer(raw, &std::free);
    return raw ? reinterpret_cast<const char*>(raw) : "";
}

std::string words(const std::string& folded) {
    if (folded.empty())
        return {};
    if (isPureAscii(folded)) {
        std::string result;
        result.reserve(folded.size());
        for (unsigned char c : folded) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
                result.push_back(static_cast<char>(c));
            } else if (!result.empty() && result.back() != ' ') {
                result.push_back(' ');
            }
        }
        if (!result.empty() && result.back() == ' ')
            result.pop_back();
        return result;
    }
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

bool digits(std::string_view value) {
    return !value.empty() && value.find_first_not_of("0123456789") == value.npos;
}

std::string arxivKey(std::string_view input) {
    while (!input.empty() && std::isspace(static_cast<unsigned char>(input.front())))
        input.remove_prefix(1);
    while (!input.empty() && std::isspace(static_cast<unsigned char>(input.back())))
        input.remove_suffix(1);
    std::string lower;
    lower.reserve(input.size());
    for (unsigned char c : input)
        lower.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c));
    std::string_view value = lower;
    for (std::string_view prefix : {"arxiv:", "https://arxiv.org/abs/", "http://arxiv.org/abs/",
                                    "https://arxiv.org/pdf/", "http://arxiv.org/pdf/"}) {
        if (value.starts_with(prefix)) {
            value.remove_prefix(prefix.size());
            break;
        }
    }
    if (value.ends_with(".pdf"))
        value.remove_suffix(4);
    const auto v = value.rfind('v');
    if (v != value.npos && digits(value.substr(v + 1)))
        value = value.substr(0, v);
    const auto slash = value.find('/');
    if (slash != value.npos) {
        if (!slash || slash > 32 || value.size() != slash + 8 ||
            !digits(value.substr(slash + 1)) ||
            !std::isalpha(static_cast<unsigned char>(value[0])) ||
            value.substr(0, slash).find_first_not_of("abcdefghijklmnopqrstuvwxyz.-") != value.npos)
            return {};
    } else if ((value.size() != 9 && value.size() != 10) || value[4] != '.' ||
               !digits(value.substr(0, 4)) || !digits(value.substr(5)))
        return {};
    return std::string(value);
}

std::string isbnKey(std::string_view input) {
    std::string value;
    for (unsigned char c : input) {
        if (c == '-' || std::isspace(c))
            continue;
        value += static_cast<char>(std::toupper(c));
        if (value.size() > 20)
            return {};
    }
    for (std::string_view prefix : {"ISBN10:", "ISBN13:", "ISBN:", "ISBN"})
        if (value.starts_with(prefix)) {
            value.erase(0, prefix.size());
            break;
        }
    if (value.size() == 10) {
        if (!digits(value.substr(0, 9)) ||
            (!digits(value.substr(9)) && value.back() != 'X'))
            return {};
        int sum = 0;
        for (int i = 0; i < 10; ++i)
            sum += (10 - i) * (value[i] == 'X' ? 10 : value[i] - '0');
        if (sum % 11)
            return {};
        value = "978" + value.substr(0, 9);
    } else if (value.size() != 13 || !digits(value) ||
               (!value.starts_with("978") && !value.starts_with("979")))
        return {};
    int sum = 0;
    for (int i = 0; i < 12; ++i)
        sum += (value[i] - '0') * (i % 2 ? 3 : 1);
    const char check = static_cast<char>('0' + (10 - sum % 10) % 10);
    if (value.size() == 12)
        value += check;
    return value.back() == check ? value : std::string{};
}

struct Candidate {
    SearchHit hit;
    std::size_t titleLength;
};
} // namespace

std::string normalizedTitle(const std::string& value) {
    return words(fold(value));
}

std::string foldedTitleWords(std::string_view value) {
    return words(fold(std::string(value)));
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
    constexpr std::string_view preprint = "10.48550/arxiv.";
    const auto arxiv = doi.starts_with(preprint)
                           ? arxivKey(std::string_view(doi).substr(preprint.size()))
                       : doi.empty() ? arxivKey(request.query)
                                     : std::string{};
    const auto isbn = doi.empty() && arxiv.empty() ? isbnKey(request.query) : std::string{};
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

    const auto authorNeedle =
        request.authorFilter.empty() ? std::string{} : words(fold(request.authorFilter));
    auto parseYear = [](std::string_view y) -> int {
        if (y.size() < 4)
            return 0;
        int val = 0;
        if (std::from_chars(y.data(), y.data() + 4, val).ec != std::errc{} || val < 1000 ||
            val > 2999)
            return 0;
        return val;
    };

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
        if (request.yearMin > 0 || request.yearMax > 0) {
            const int y = parseYear(paper.year);
            if (y == 0 || (request.yearMin > 0 && y < request.yearMin) ||
                (request.yearMax > 0 && y > request.yearMax))
                continue;
        }
        if (!request.authorFilter.empty()) {
            if (authorNeedle.empty())
                continue;
            bool matchedAuthor = false;
            for (const auto& a : paper.authors) {
                if (words(fold(a)).contains(authorNeedle)) {
                    matchedAuthor = true;
                    break;
                }
            }
            if (!matchedAuthor)
                continue;
        }
        if (!paper.doi.empty())
            paper.doi = normalizedDoi(paper.doi);
        if (!paper.arxivId.empty())
            paper.arxivId = arxivKey(paper.arxivId);
        if (!paper.isbn.empty())
            paper.isbn = isbnKey(paper.isbn);
        const std::string computedTitle =
            paper.titleFolded.empty() ? words(fold(paper.title)) : std::string{};
        const std::string_view title =
            paper.titleFolded.empty() ? std::string_view(computedTitle)
                                      : std::string_view(paper.titleFolded);
        std::string padded;
        padded.reserve(title.size() + 2);
        padded.push_back(' ');
        padded.append(title);
        padded.push_back(' ');
        std::string kind;
        double score = 1.0;
        if (!doi.empty()) {
            if (paper.doi == doi) {
                kind = "exact_doi";
            } else if (!arxiv.empty() && paper.arxivId == arxiv) {
                kind = "exact_arxiv";
            } else {
                continue;
            }
        } else if (!arxiv.empty()) {
            if (paper.arxivId != arxiv) {
                continue;
            }
            kind = "exact_arxiv";
        } else if (!isbn.empty()) {
            if (paper.isbn != isbn) {
                continue;
            }
            kind = "exact_isbn";
        } else if (title == query) {
            kind = "exact_title";
        } else if (padded.contains(phrase)) {
            kind = query.contains(' ') ? "phrase" : "tokens";
            score = 0.9;
        } else {
            auto matches = std::ranges::count_if(
                tokens, [&](const auto& token) { return padded.contains(token); });
            const double bodyScore =
                std::isfinite(paper.bodyScore) ? std::clamp(paper.bodyScore, 0.0, 0.78) : 0.0;
            if (matches) {
                kind = "tokens";
                score = 0.8 * static_cast<double>(matches) / tokens.size();
            } else if (paper.bodyMatch) {
                kind = "fulltext";
                score = bodyScore; // Single-term body match: below every title match, BM25-ranked.
            } else {
                continue;
            }
            // A body match for a multi-term query beats a partial title match while preserving
            // BM25 ordering strictly below full-title token matches (0.8).
            if (paper.bodyMatch && tokens.size() > 1 &&
                static_cast<std::size_t>(matches) < tokens.size())
                score = 0.79 + 0.009 * bodyScore;
        }
        candidates.push_back({{std::move(paper), std::move(kind), score}, title.size()});
    }
    if (request.stop.stop_requested())
        return std::unexpected(SearchError::Cancelled);
    if (request.sortBy == "year-desc") {
        std::ranges::sort(candidates, {}, [&](const Candidate& candidate) {
            const int y = parseYear(candidate.hit.paper.year);
            return std::tuple{-y, -candidate.hit.score, candidate.titleLength,
                              std::string_view(candidate.hit.paper.id)};
        });
    } else if (request.sortBy == "year-asc") {
        std::ranges::sort(candidates, {}, [&](const Candidate& candidate) {
            const int y = parseYear(candidate.hit.paper.year);
            return std::tuple{y == 0 ? 1 : 0, y, -candidate.hit.score, candidate.titleLength,
                              std::string_view(candidate.hit.paper.id)};
        });
    } else {
        std::ranges::sort(candidates, {}, [](const Candidate& candidate) {
            return std::tuple{-candidate.hit.score, candidate.titleLength,
                              std::string_view(candidate.hit.paper.id)};
        });
    }

    // Reconcile copies before consuming either the source budget or the page offset.
    SearchPage page;
    std::unordered_set<std::string> seen;
    seen.reserve(candidates.size());
    for (auto& candidate : candidates) {
        const auto& paper = candidate.hit.paper;
        bool duplicate = false;
        if (!paper.doi.empty() && !seen.insert("doi:" + paper.doi).second)
            duplicate = true;
        if (!paper.arxivId.empty() && !seen.insert("arxiv:" + paper.arxivId).second)
            duplicate = true;
        if (!paper.isbn.empty() && !seen.insert("isbn:" + paper.isbn).second)
            duplicate = true;
        if (duplicate) {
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
