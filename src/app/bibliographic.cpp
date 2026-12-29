#include <nlohmann/json.hpp>
#include <algorithm>
#include <map>
#include <paperbridge/app/providers.hpp>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
constexpr Failure invalid{"invalid_response", "Expected a bibliographic provider result."};

std::string text(const Json& object, const char* key) {
    auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string{};
}

std::string abstractText(const Json& index) {
    if (!index.is_object())
        return {};
    std::map<unsigned, std::string_view> tokens;
    for (const auto& [word, positions] : index.items()) {
        if (!positions.is_array())
            continue;
        for (const auto& pos : positions) {
            if (tokens.size() >= 65536)
                return {};
            if (pos.is_number_unsigned() && pos < 65536)
                tokens.emplace(pos.get<unsigned>(), word);
        }
    }
    std::string result;
    for (auto [position, word] : tokens) {
        if (result.size() + word.size() > 1024 * 1024)
            return {};
        if (!result.empty())
            result += ' ';
        result += word;
    }
    return result;
}

} // namespace

ProviderHit openAlexHit(const Json& row, SearchDetail detail) {
    ProviderHit hit;
    hit.title = text(row, "title");
    if (hit.title.empty())
        hit.title = text(row, "display_name");
    hit.doi = normalizedDoi(text(row, "doi"));
    constexpr std::string_view preprint = "10.48550/arxiv.";
    if (hit.doi.starts_with(preprint))
        hit.arxiv = arxivId(std::string_view(hit.doi).substr(preprint.size()));
    hit.url = text(row, "id");
    if (row.contains("publication_year") && row.at("publication_year").is_number_unsigned())
        hit.year = row.at("publication_year").dump();
    if (row.contains("authorships") && row.at("authorships").is_array()) {
        for (const auto& author : row.at("authorships")) {
            if (!author.contains("author"))
                continue;
            auto name = text(author.at("author"), "display_name");
            if (!name.empty())
                hit.authors.push_back(std::move(name));
        }
    }
    if (row.contains("primary_location")) {
        const auto& primary = row.at("primary_location");
        if (primary.contains("source"))
            hit.venue = text(primary.at("source"), "display_name");
        hit.pdf = text(primary, "pdf_url");
        if (auto landing = text(primary, "landing_page_url"); !landing.empty() && !hit.doi.empty())
            hit.url = landing;
    }
    if (hit.pdf.empty() && row.contains("best_oa_location"))
        hit.pdf = text(row.at("best_oa_location"), "pdf_url");
    if (row.contains("cited_by_count") && row.at("cited_by_count").is_number_unsigned())
        hit.citations = row.at("cited_by_count").get<size_t>();
    if (row.contains("relevance_score") && row.at("relevance_score").is_number())
        hit.relevance = row.at("relevance_score").get<double>();
    if (detail.full && row.contains("abstract_inverted_index"))
        hit.abstractText = abstractText(row.at("abstract_inverted_index"));
    return hit;
}

namespace {
ProviderHit crossref(const Json& row, SearchDetail detail) {
    auto work = crossrefCitation(row);
    if (!work)
        throw work.error();
    ProviderHit hit;
    hit.title = text(*work, "title");
    hit.doi = text(*work, "doi");
    hit.authors = work->at("authors").get<std::vector<std::string>>();
    hit.year = text(*work, "year");
    hit.url = text(*work, "url");
    hit.venue = text(*work, "container_title");
    if (detail.full)
        hit.abstractText = text(*work, "abstract_note");
    if (row.contains("is-referenced-by-count") &&
        row.at("is-referenced-by-count").is_number_unsigned())
        hit.citations = row.at("is-referenced-by-count").get<size_t>();
    return hit;
}
} // namespace

Outcome<ProviderWindow> bibliographicWindow(Provider source, const SearchRequest& request,
                                            SearchDetail detail) try {
    const bool alex = source == Provider::OpenAlex;
    const auto doi = normalizedDoi(request.query);
    const auto term = encodeComponent(doi.empty() ? request.query : doi);
    const auto size = std::min(request.perSource, alex ? 100uz : 200uz);
    const ProviderBudget budget{request.stop, request.deadline};
    ProviderWindow hits;
    for (size_t start = 0; start < request.perSource; start += size) {
        std::string path;
        if (!doi.empty())
            path = (alex ? "/works/https://doi.org/" : "/works/") + term;
        else if (alex) {
            path = "/works?search=" + term + "&per_page=" + std::to_string(size);
            if (start)
                path += "&page=" + std::to_string(1 + start / size);
        } else
            path = "/works?query.bibliographic=" + term + "&rows=" + std::to_string(size);
        auto response = providerJson(source, path, budget);
        if (!response) {
            if (!doi.empty() && std::string_view(response.error().code) == "not_found")
                return hits;
            return std::unexpected(response.error());
        }
        const auto& data = alex ? *response : response->at("message");
        if (!doi.empty()) {
            auto hit = alex ? openAlexHit(data, detail) : crossref(data, detail);
            if (hit.doi != doi)
                return std::unexpected(invalid);
            hits.push_back(std::move(hit));
            break;
        }
        const auto& rows = data.at(alex ? "results" : "items");
        if (!rows.is_array())
            return std::unexpected(invalid);
        for (size_t i = 0; i < std::min({rows.size(), size, request.perSource - start}); ++i) {
            if (request.stop.stop_requested())
                return std::unexpected(kCancelled);
            if (request.expired())
                return std::unexpected(kTimeout);
            hits.push_back(alex ? openAlexHit(rows[i], detail) : crossref(rows[i], detail));
        }
        if (rows.size() < size)
            break;
    }
    return hits;
} catch (const Json::exception&) {
    return std::unexpected(invalid);
} catch (Failure error) {
    return std::unexpected(error);
}
} // namespace paperbridge
