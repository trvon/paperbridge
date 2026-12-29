#include <nlohmann/json.hpp>
#include <paperbridge/app/providers.hpp>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
constexpr Failure invalid{"invalid_response", "Expected a provider search page."};

std::string field(const Json& row, const char* key) {
    auto it = row.find(key);
    if (it == row.end())
        return {};
    const auto& value = it->is_array() && !it->empty() ? it->front() : *it;
    if (value.is_number_unsigned())
        return value.dump();
    return value.is_string() ? value.get<std::string>() : std::string{};
}

ProviderHit project(Provider source, const Json& row, SearchDetail detail) {
    if (!row.is_object())
        throw invalid;
    ProviderHit hit;
    hit.title = field(row, "title");
    hit.year = field(row, source == Provider::Core ? "yearPublished" : "year");
    hit.doi = normalizedDoi(field(row, "doi"));
    hit.url = field(row, "url");
    hit.venue = field(row, source == Provider::Ads ? "pub" : "venue");
    if (detail.full)
        hit.abstractText = field(row, "abstract");
    const char* authors = source == Provider::Ads ? "author" : "authors";
    if (row.contains(authors) && row.at(authors).is_array()) {
        for (const auto& author : row.at(authors)) {
            auto name = author.is_string() ? author.get<std::string>() : field(author, "name");
            if (!name.empty())
                hit.authors.push_back(std::move(name));
        }
    }
    const auto count = source == Provider::SemanticScholar || source == Provider::Core
                           ? "citationCount"
                           : "citation_count";
    if (row.contains(count) && row.at(count).is_number_unsigned())
        hit.citations = row.at(count).get<size_t>();
    if (source == Provider::SemanticScholar) {
        if (row.contains("externalIds")) {
            const auto& ids = row.at("externalIds");
            hit.doi = normalizedDoi(field(ids, "DOI"));
            hit.arxiv = arxivId(field(ids, "ArXiv"));
            auto pmid = field(ids, "PubMed");
            if (pmid.size() <= 9 && pmid.find_first_not_of("0123456789") == pmid.npos)
                hit.pmid = pmid;
        }
        if (row.contains("openAccessPdf"))
            hit.pdf = field(row.at("openAccessPdf"), "url");
        if (hit.url.empty() && !field(row, "paperId").empty())
            hit.url =
                "https://www.semanticscholar.org/paper/" + encodeComponent(field(row, "paperId"));
        hit.openPdf = !hit.pdf.empty();
    } else if (source == Provider::Core) {
        hit.pdf = field(row, "downloadUrl");
        hit.openPdf = !hit.pdf.empty();
        if (hit.url.empty() && !field(row, "id").empty())
            hit.url = "https://core.ac.uk/works/" + encodeComponent(field(row, "id"));
    } else if (source == Provider::Ads) {
        auto code = field(row, "bibcode");
        if (!code.empty())
            hit.url = "https://ui.adsabs.harvard.edu/abs/" + encodeComponent(code);
    } else {
        hit.pdf = field(row, "pdf_url");
        if (hit.url.empty())
            hit.url = field(row, "link");
    }
    return hit;
}
} // namespace

ProviderHit semanticScholarHit(const Json& row, SearchDetail detail) {
    return project(Provider::SemanticScholar, row, detail);
}

Outcome<ProviderWindow> keyedWindow(Provider source, const SearchRequest& request,
                                    SearchDetail detail) try {
    const auto q = encodeComponent(request.query);
    const auto limit = std::to_string(request.perSource);
    std::string path, post;
    switch (source) {
        case Provider::SemanticScholar:
            path = "/paper/search?query=" + q + "&limit=" + limit +
                   "&fields=title,authors,year,externalIds,abstract,url,openAccessPdf,venue,"
                   "citationCount";
            break;
        case Provider::Core:
            path = "/search/works";
            post = Json{{"q", request.query}, {"limit", request.perSource}}.dump();
            break;
        case Provider::Ads:
            path = "/search/query?q=" + q + "&rows=" + limit +
                   "&fl=title,author,year,doi,pub,abstract,bibcode,citation_count";
            break;
        case Provider::ScholarApi:
            path = "/search?q=" + q + "&limit=" + limit;
            break;
        default:
            return std::unexpected(invalid);
    }
    auto result = providerJson(source, path, {request.stop, request.deadline}, post);
    if (!result)
        return std::unexpected(result.error());
    const auto& rows = source == Provider::Ads
                           ? result->at("response").at("docs")
                           : result->at(source == Provider::SemanticScholar ? "data" : "results");
    if (!rows.is_array())
        return std::unexpected(invalid);
    ProviderWindow hits;
    for (const auto& row : rows) {
        if (hits.size() >= request.perSource)
            break;
        if (request.stop.stop_requested())
            return std::unexpected(kCancelled);
        if (request.expired())
            return std::unexpected(kTimeout);
        hits.push_back(project(source, row, detail));
    }
    return hits;
} catch (const Json::exception&) {
    return std::unexpected(invalid);
} catch (Failure error) {
    return std::unexpected(error);
}
} // namespace paperbridge
