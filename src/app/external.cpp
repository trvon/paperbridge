#include <nlohmann/json.hpp>
#include <algorithm>
#include <future>
#include <map>
#include <set>
#include <tuple>
#include <vector>
#include <paperbridge/app/research.hpp>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
const char* name(Provider source) {
    return adapter(source).name;
}

struct Candidate {
    ProviderHit hit;
    Provider source;
    std::string id;
    std::size_t rank;
    std::string kind;
    double score;
    size_t tightness;
    auto order() const {
        return std::tuple{-score, tightness, ~hit.citations.value_or(0), -hit.relevance.value_or(0),
                          rank,   source,    std::string_view(id)};
    }
};

std::vector<std::string_view> splitTerms(std::string_view value) {
    std::vector<std::string_view> result;
    std::size_t i = 0;
    while (i < value.size()) {
        while (i < value.size() && value[i] == ' ')
            ++i;
        const std::size_t start = i;
        while (i < value.size() && value[i] != ' ')
            ++i;
        if (i > start)
            result.push_back(value.substr(start, i - start));
    }
    std::ranges::sort(result);
    result.erase(std::ranges::unique(result).begin(), result.end());
    return result;
}

bool containsWordPhrase(std::string_view title, std::string_view query) {
    if (query.empty() || query.size() > title.size())
        return false;
    std::size_t pos = 0;
    while ((pos = title.find(query, pos)) != title.npos) {
        const bool leftOk = pos == 0 || title[pos - 1] == ' ';
        const bool rightOk = pos + query.size() == title.size() || title[pos + query.size()] == ' ';
        if (leftOk && rightOk)
            return true;
        ++pos;
    }
    return false;
}

std::size_t countSharedTerms(std::string_view title, const std::vector<std::string_view>& terms) {
    if (terms.empty() || title.empty())
        return 0;
    std::vector<bool> matched(terms.size(), false);
    std::size_t count = 0;
    std::size_t i = 0;
    while (i < title.size()) {
        while (i < title.size() && title[i] == ' ')
            ++i;
        const std::size_t start = i;
        while (i < title.size() && title[i] != ' ')
            ++i;
        if (i == start)
            break;
        const std::string_view word = title.substr(start, i - start);
        const auto it = std::ranges::lower_bound(terms, word);
        if (it != terms.end() && *it == word) {
            const auto idx = static_cast<std::size_t>(it - terms.begin());
            if (!matched[idx]) {
                matched[idx] = true;
                ++count;
            }
        }
    }
    return count;
}

void match(Candidate& row, std::string_view query, const std::vector<std::string_view>& terms,
           const std::string& doi, const std::string& arxiv, const std::string& isbn) {
    const auto title = normalizedTitle(row.hit.title);
    if (!arxiv.empty() && row.hit.arxiv == arxiv) {
        row.kind = "exact_arxiv";
        row.score = 1;
    } else if (!doi.empty() && row.hit.doi == doi) {
        row.kind = "exact_doi";
        row.score = 1;
    } else if (!isbn.empty() && row.hit.isbn == isbn) {
        row.kind = "exact_isbn";
        row.score = 1;
    } else if (!row.hit.pmid.empty() && row.hit.pmid == query) {
        row.kind = "exact_pmid";
        row.score = 1;
    } else if (title == query) {
        row.kind = "exact_title";
        row.score = 0.95F;
    } else if (terms.size() > 1 && containsWordPhrase(title, query)) {
        row.kind = "phrase";
        row.score = 0.8F;
        row.tightness = title.size();
    } else {
        const auto count = countSharedTerms(title, terms);
        row.kind = count ? "tokens" : "weak";
        row.score = count ? 0.2 + 0.3 * static_cast<double>(count) / static_cast<double>(terms.size())
                          : 0.2F;
    }
}

bool web(const std::string& value) {
    return value.starts_with("https://") || value.starts_with("http://");
}

void merge(Candidate& retained, Candidate candidate) {
    if (candidate.order() < retained.order())
        std::swap(retained, candidate);
    auto& hit = retained.hit;
    auto& other = candidate.hit;
    if (hit.doi.empty())
        hit.doi = std::move(other.doi);
    if (hit.pmid.empty())
        hit.pmid = std::move(other.pmid);
    if (hit.isbn.empty())
        hit.isbn = std::move(other.isbn);
    if (hit.arxiv.empty())
        hit.arxiv = std::move(other.arxiv);
    if (!hit.arxiv.empty())
        retained.id = "arxiv:" + hit.arxiv;
    if (hit.pdf.empty() || (!hit.openPdf && other.openPdf)) {
        hit.pdf = std::move(other.pdf);
        hit.openPdf = other.openPdf;
    }
    if (hit.venue.empty())
        hit.venue = std::move(other.venue);
    if (hit.year.empty())
        hit.year = std::move(other.year);
    if (hit.abstractText.empty())
        hit.abstractText = std::move(other.abstractText);
    if (hit.authors.empty())
        hit.authors = std::move(other.authors);
}

} // namespace

std::string hitId(const ProviderHit& hit) {
    if (!hit.arxiv.empty())
        return "arxiv:" + hit.arxiv;
    if (!hit.doi.empty())
        return "doi:" + hit.doi;
    if (!hit.isbn.empty())
        return "isbn:" + hit.isbn;
    if (!hit.url.empty())
        return "url:" + hit.url;
    return hit.pmid.empty() ? "" : "pmid:" + hit.pmid;
}

Json compactHit(ProviderHit& hit, Provider source, const std::string& id) {
    Json result = {
        {"hit_id", id},
        {"source", name(source)},
        {"title", hit.title},
        {"ids", Json::object()},
        {"next", Json::array()},
        {"access", {{"cached", false}, {"full_text", false}, {"pdf", !hit.pdf.empty()}}}};
    if (!hit.arxiv.empty())
        result["ids"]["arxiv"] = hit.arxiv;
    if (!hit.pmid.empty())
        result["ids"]["pmid"] = hit.pmid;
    if (!hit.isbn.empty())
        result["ids"]["isbn"] = hit.isbn;
    if (!hit.doi.empty()) {
        result["ids"]["doi"] = hit.doi;
        result["next"].push_back("resolve_doi");
    }
    if (!hit.authors.empty())
        result["authors"] = std::move(hit.authors);
    if (!hit.year.empty())
        result["year"] = hit.year;
    return result;
}

void cutAbstract(std::string& text, SearchDetail detail) {
    std::size_t count = 0;
    for (std::size_t i = 0; detail.abstractMaxChars && i < text.size(); ++i)
        if ((static_cast<unsigned char>(text[i]) & 0xc0) != 0x80 &&
            ++count > detail.abstractMaxChars) {
            text.resize(i);
            return;
        }
}

namespace {
Json project(Candidate& candidate, SearchDetail detail) {
    auto& hit = candidate.hit;
    auto result = compactHit(hit, candidate.source, candidate.id);
    result["match"] = matchInfo(candidate.kind, candidate.score);
    if (!hit.venue.empty())
        result["venue"] = hit.venue;
    // A compact page loses this at the end. See finishPage.
    if (hit.openPdf && !hit.pdf.empty())
        result["oa_pdf_url"] = hit.pdf;
    if (!detail.full)
        return result;
    if (!hit.workType.empty())
        result["work_type"] = hit.workType;
    for (auto [field, id] : {std::pair{"doi", &hit.doi},
                             {"arxiv_id", &hit.arxiv},
                             {"pmid", &hit.pmid},
                             {"isbn", &hit.isbn}})
        if (!id->empty())
            result[field] = *id;
    if (!hit.url.empty())
        result["url"] = hit.url;
    if (!hit.pdf.empty())
        result["pdf_url"] = hit.pdf;
    if (hit.citations)
        result["citation_count"] = *hit.citations;
    if (hit.relevance)
        result["relevance_score"] = *hit.relevance;
    if (!hit.abstractText.empty()) {
        auto& text = hit.abstractText;
        cutAbstract(text, detail);
        result["abstract"] = std::move(text);
    }
    return result;
}
} // namespace

Outcome<Json> externalSearch(const SearchRequest& request, std::vector<Provider> sources,
                             SearchDetail detail) {
    auto query = normalizedTitle(request.query);
    if (query.empty() || request.query.size() > 2048 || request.limit < 1 || request.limit > 50 ||
        request.perSource < 1 || request.perSource > 200 || sources.empty())
        return std::unexpected(Failure{
            "invalid_input", "Use a searchable query and a fixed source window of 1..200."});
    std::ranges::sort(sources);
    if (std::ranges::adjacent_find(sources) != sources.end())
        return std::unexpected(Failure{"invalid_input", "Specify each provider once."});
    const auto terms = splitTerms(query);
    const auto doi = normalizedDoi(request.query);
    const auto arxiv = arxivId(request.query);
    const auto isbn = canonicalIsbn(request.query);
    std::map<std::string, Candidate> pool;
    Json ok = Json::array(), failed = Json::array(), skipped = Json::array();
    std::vector<std::future<Outcome<ProviderWindow>>> pending;
    for (auto source : sources)
        pending.push_back(
            std::async(sources.size() == 1 ? std::launch::deferred : std::launch::async,
                       adapter(source).search, source, std::cref(request), detail));
    for (size_t i = 0; i < sources.size(); ++i) {
        const auto source = sources[i];
        auto rows = pending[i].get();
        if (request.stop.stop_requested())
            return std::unexpected(kCancelled);
        if (!rows) {
            if (std::string_view(rows.error().code) == "provider_disabled")
                return std::unexpected(rows.error());
            const std::string_view code = rows.error().code;
            auto& diagnostics =
                (code == "missing_api_key" || code == "invalid_api_key") ? skipped : failed;
            diagnostics.push_back({{"source", name(source)}, {"reason", code}});
            continue;
        }
        ok.push_back(name(source));
        size_t rank = 0;
        for (auto& hit : *rows) {
            if (request.stop.stop_requested())
                return std::unexpected(kCancelled);
            ++rank;
            if (!web(hit.pdf))
                hit.pdf.clear();
            if (!web(hit.url))
                hit.url.clear();
            if (hit.title.empty())
                continue;
            const auto id = hitId(hit);
            if (id.empty())
                continue;
            Candidate candidate{std::move(hit), source, id, rank, {}, 0, 0};
            match(candidate, query, terms, doi, arxiv, isbn);
            auto [it, inserted] = pool.try_emplace(id, std::move(candidate));
            if (!inserted)
                merge(it->second, std::move(candidate));
        }
    }
    if (ok.empty() && request.expired())
        return std::unexpected(kTimeout);
    // Link DOI-only rows after all versions and mirrors have contributed their IDs.
    for (auto& [id, candidate] : pool) {
        if (candidate.hit.arxiv.empty() || candidate.hit.doi.empty())
            continue;
        if (auto doiRow = pool.extract("doi:" + candidate.hit.doi); !doiRow.empty())
            merge(candidate, std::move(doiRow.mapped()));
    }
    std::vector<Candidate> ranked;
    for (auto& [id, hit] : pool)
        ranked.push_back(std::move(hit));
    std::ranges::sort(ranked, {}, &Candidate::order);
    Json hits = Json::array();
    auto index = request.offset;
    while (index < ranked.size() && hits.size() < request.limit)
        hits.push_back(project(ranked[index++], detail));
    Json result = {{"query", request.query},
                   {"limit", request.limit},
                   {"offset", request.offset},
                   {"hits", std::move(hits)},
                   {"count_kind", "candidate_window"},
                   {"total_count", ranked.size()},
                   {"has_more", index < ranked.size()},
                   {"diagnostics", {{"sources_ok", ok}}}};
    if (index < ranked.size())
        result["next_offset"] = index;
    if (!skipped.empty())
        result["diagnostics"]["sources_skipped"] = std::move(skipped);
    if (!failed.empty())
        result["diagnostics"]["sources_failed"] = std::move(failed);
    if (ok.empty()) {
        result["error"] = "sources_failed";
        result["reason"] = "No selected provider succeeded. Check diagnostics.";
        result["retryable"] = false;
    }
    return result;
}
} // namespace paperbridge
