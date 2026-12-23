#include <algorithm>
#include <format>
#include <set>
#include <paperbridge/app/access.hpp>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
constexpr std::size_t pagingCap = 10000; // Both services refuse to page further.

struct Subject {
    std::string hitId;
    std::string openAlex; // Path component, empty when the service cannot look it up.
    std::string scholar;
};

struct Lookup {
    std::string direction;
    std::size_t limit, offset;
    ProviderBudget budget;
};

// One source's page. Offsets count upstream rows, including rows without an identity.
struct Page {
    Json hits = Json::array();
    std::size_t rows = 0;
    std::optional<std::size_t> total;
    bool complete = false;
    bool capped = false;
    std::size_t requests = 0;
    std::string note;
};

Failure unsupported(std::string_view id) {
#define PB_CITATION_HELP(detail)                                                                   \
    "citation lookup needs a DOI, arXiv, PMID, OpenAlex or Semantic Scholar identity" detail       \
    " Use a doi:/arxiv: hit_id from papers search or open_paper metadata."
    if (id.empty())
        return {"invalid_input", PB_CITATION_HELP("; the id is empty.")};
    // Name known schemes. Never repeat other caller input.
    if (id.starts_with("paperseed:"))
        return {"invalid_input", PB_CITATION_HELP("; 'paperseed:' hit_ids carry none.")};
    if (id.starts_with("isbn:"))
        return {"invalid_input", PB_CITATION_HELP("; 'isbn:' hit_ids carry none.")};
    return {"invalid_input", PB_CITATION_HELP(".")};
#undef PB_CITATION_HELP
}

bool digits(std::string_view value) {
    return !value.empty() && value.size() <= 12 &&
           value.find_first_not_of("0123456789") == value.npos;
}

Outcome<Subject> subject(std::string_view id) {
    if (id.empty())
        return std::unexpected(unsupported(id));
    if (id.starts_with("pmid:") && digits(id.substr(5))) {
        const auto number = std::string(id.substr(5));
        return Subject{"pmid:" + number, "pmid:" + number, "PMID:" + number};
    }
    if (id.starts_with("url:"))
        id.remove_prefix(4);
    for (std::string_view prefix : {"https://openalex.org/W", "https://openalex.org/works/W"})
        if (id.starts_with(prefix) && digits(id.substr(prefix.size()))) {
            const auto work = "W" + std::string(id.substr(prefix.size()));
            return Subject{"url:https://openalex.org/" + work, work, {}};
        }
    constexpr std::string_view paper = "https://www.semanticscholar.org/paper/";
    if (id.starts_with(paper)) {
        const auto key = id.substr(id.rfind('/') + 1);
        if (key.size() == 40 && key.find_first_not_of("0123456789abcdef") == key.npos)
            return Subject{"url:" + std::string(id), {}, std::string(key)};
    }
    const auto doi = normalizedDoi(std::string(id));
    constexpr std::string_view preprint = "10.48550/arxiv.";
    auto arxiv = doi.starts_with(preprint) ? arxivId(doi.substr(preprint.size()))
                 : doi.empty()             ? arxivId(id.starts_with("arxiv:") ? id.substr(6) : id)
                                           : std::string{};
    if (!arxiv.empty())
        return Subject{"arxiv:" + arxiv, "doi:" + encodeComponent(std::string(preprint) + arxiv),
                       "ARXIV:" + encodeComponent(arxiv)};
    if (!doi.empty())
        return Subject{"doi:" + doi, "doi:" + encodeComponent(doi), "DOI:" + encodeComponent(doi)};
    return std::unexpected(unsupported(id));
}

Json edge(ProviderHit hit, Provider source, const Lookup& lookup) {
    auto row = compactHit(hit, source, hitId(hit));
    row["next"].push_back("get_citations");
    row["edge_sources"] = Json::array({Json{{"source", adapter(source).name}}});
    row["why"] = Json::array({lookup.direction == "refs"       ? "cited by subject"
                              : lookup.direction == "cited_by" ? "cites subject"
                                                               : "related to subject"});
    return row;
}

Outcome<Page> openAlexPage(const Subject& id, const Lookup& lookup) {
    constexpr auto fields =
        "&select=id,doi,display_name,publication_year,authorships,primary_location";
    Page page;
    ++page.requests;
    auto work = providerJson(Provider::OpenAlex,
                             "/works/" + id.openAlex + "?select=id,referenced_works,related_works",
                             lookup.budget);
    if (!work)
        return std::unexpected(work.error());
    auto shortId = [](const Json& url) {
        const auto& text = url.get_ref<const std::string&>();
        auto key = text.substr(text.rfind('/') + 1);
        if (!key.starts_with('W') || !digits(std::string_view(key).substr(1)))
            throw Failure{"invalid_response", "Expected an OpenAlex work ID."};
        return key;
    };
    if (lookup.direction == "cited_by") {
        const auto key = shortId(work->at("id"));
        const auto first = lookup.offset / lookup.limit + 1;
        // Also covers limits that do not divide the cap: their last page is refused.
        if (first * lookup.limit > pagingCap) {
            page.capped = true;
            page.note = "openalex_offset_cap";
            return page;
        }
        // Upstream pages are numbered. An unaligned offset spans two of them.
        const auto skip = lookup.offset % lookup.limit;
        for (std::size_t n = 0; n < (skip ? 2uz : 1uz); ++n) {
            if ((first + n) * lookup.limit > pagingCap)
                break;
            ++page.requests;
            auto list = providerJson(Provider::OpenAlex,
                                     "/works?filter=cites:" + key +
                                         "&per_page=" + std::to_string(lookup.limit) +
                                         "&page=" + std::to_string(first + n) + fields,
                                     lookup.budget);
            if (!list)
                return std::unexpected(list.error());
            page.total = list->at("meta").at("count").get<std::size_t>();
            const auto& rows = list->at("results");
            for (std::size_t i = n ? 0 : skip; i < rows.size() && page.rows < lookup.limit; ++i) {
                ++page.rows;
                page.hits.push_back(edge(openAlexHit(rows[i], {}), Provider::OpenAlex, lookup));
            }
            if (rows.size() < lookup.limit)
                break;
        }
        page.total = std::max(*page.total, lookup.offset + page.rows);
        page.complete = lookup.offset + page.rows >= *page.total;
        page.capped = !page.complete && lookup.offset + page.rows + lookup.limit > pagingCap;
        if (page.capped)
            page.note = "openalex_offset_cap";
        return page;
    }
    std::vector<std::string> keys;
    std::set<std::string> seen;
    for (const auto& url : work->value(
             lookup.direction == "refs" ? "referenced_works" : "related_works", Json::array()))
        if (auto key = shortId(url); seen.insert(key).second)
            keys.push_back(std::move(key));
    page.total = keys.size();
    page.complete = true;
    if (lookup.offset >= keys.size())
        return page;
    const auto end = std::min(keys.size(), lookup.offset + lookup.limit);
    std::string filter;
    for (auto i = lookup.offset; i < end; ++i)
        filter += (filter.empty() ? "" : "|") + keys[i];
    ++page.requests;
    auto list = providerJson(Provider::OpenAlex,
                             "/works?filter=openalex:" + encodeComponent(filter) +
                                 "&per_page=" + std::to_string(lookup.limit) + fields,
                             lookup.budget);
    if (!list)
        return std::unexpected(list.error());
    std::map<std::string, ProviderHit> found;
    for (const auto& row : list->at("results"))
        found.emplace(shortId(row.at("id")), openAlexHit(row, {}));
    for (auto i = lookup.offset; i < end; ++i) {
        ++page.rows;
        auto& hit = found[keys[i]];
        // Keep works OpenAlex lists but cannot describe, so that offsets stay stable.
        if (hit.title.empty()) {
            hit.title = "Untitled OpenAlex work " + keys[i];
            page.note = "openalex_works_undescribed";
        }
        if (hitId(hit).empty())
            hit.url = "https://openalex.org/" + keys[i];
        page.hits.push_back(edge(std::move(hit), Provider::OpenAlex, lookup));
    }
    return page;
}

Outcome<Page> scholarPage(const Subject& id, const Lookup& lookup, bool contexts) {
    Page page;
    if (lookup.offset + lookup.limit > pagingCap) {
        page.capped = true;
        page.note = "semantic_scholar_offset_cap";
        return page;
    }
    const bool refs = lookup.direction == "refs";
    ++page.requests;
    auto list = providerJson(
        Provider::SemanticScholar,
        "/paper/" + id.scholar + (refs ? "/references" : "/citations") +
            "?fields=contexts,intents,isInfluential,title,authors,year,externalIds,url,venue" +
            "&offset=" + std::to_string(lookup.offset) + "&limit=" + std::to_string(lookup.limit),
        lookup.budget);
    if (!list)
        return std::unexpected(list.error());
    std::size_t unidentified = 0;
    for (const auto& row : list->at("data")) {
        if (page.rows == lookup.limit)
            break;
        ++page.rows;
        const auto& paper = row.at(refs ? "citedPaper" : "citingPaper");
        if (!paper.is_object() || !paper.contains("paperId") || !paper.at("paperId").is_string()) {
            ++unidentified;
            continue;
        }
        auto hit = semanticScholarHit(paper, {});
        if (hit.title.empty() || hitId(hit).empty()) {
            ++unidentified;
            continue;
        }
        auto result = edge(std::move(hit), Provider::SemanticScholar, lookup);
        auto& evidence = result["edge_sources"][0];
        if (row.contains("intents") && row.at("intents").is_array() && !row.at("intents").empty())
            evidence["intents"] = row.at("intents").get<std::vector<std::string>>();
        if (row.contains("isInfluential") && row.at("isInfluential").is_boolean()) {
            evidence["is_influential"] = row.at("isInfluential");
            if (row.at("isInfluential").get<bool>())
                result["why"].push_back("influential citation");
        }
        if (contexts && row.contains("contexts") && row.at("contexts").is_array())
            for (const auto& text : row.at("contexts"))
                result["contexts"].push_back(
                    {{"source", "semantic_scholar"}, {"text", text.get<std::string>()}});
        page.hits.push_back(std::move(result));
    }
    const auto next = list->find("next");
    page.complete = next == list->end() || next->is_null();
    page.capped = !page.complete && (next->get<std::size_t>() >= pagingCap ||
                                     lookup.offset + page.rows + lookup.limit > pagingCap);
    if (page.capped)
        page.note = "semantic_scholar_offset_cap";
    else if (unidentified)
        page.note = "semantic_scholar_unidentified_rows";
    if (page.complete && !unidentified)
        page.total = lookup.offset + page.rows;
    return page;
}

std::string timestamp() {
    return std::format("{:%FT%TZ}",
                       std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
}
} // namespace

Outcome<Json> citations(const LocalPolicy& policy, const Json& args, ProviderBudget budget) try {
    const Lookup lookup{args.at("direction").get<std::string>(), args.value("limit", 10uz),
                        args.value("offset", 0uz), budget};
    if (lookup.limit < 1 || lookup.limit > 25)
        return std::unexpected(Failure{"invalid_input", "limit must be between 1 and 25."});
    if (lookup.offset > 100000)
        return std::unexpected(Failure{"invalid_input", "citation offset must be at most 100000."});
    const auto id = subject(args.at("hit_id").get_ref<const std::string&>());
    if (!id)
        return std::unexpected(id.error());
    if (auto allowed = checkProviderAccess(Provider::OpenAlex); !allowed)
        return std::unexpected(allowed.error());

    const bool contexts = !args.value("include", Json::array()).empty();
    Json result = {{"hit_id", id->hitId},
                   {"direction", lookup.direction},
                   {"limit", lookup.limit},
                   {"offset", lookup.offset},
                   {"hits", Json::array()},
                   {"count_kind", "unknown"},
                   {"total_count", nullptr},
                   {"has_more", false},
                   {"truncated", true},
                   {"coverage", Json::array()},
                   {"diagnostics", Json::object()}};
    auto& diagnostics = result["diagnostics"];
    std::optional<Page> chosen;
    // Contexts exist only in Semantic Scholar. It leads when they are requested.
    std::vector<Provider> order{Provider::OpenAlex};
    if (lookup.direction != "related")
        order.insert(contexts ? order.begin() : order.end(), Provider::SemanticScholar);
    for (auto source : order) {
        const bool alex = source == Provider::OpenAlex;
        const auto* name = adapter(source).name;
        if ((alex ? id->openAlex : id->scholar).empty()) {
            noteSource(result, "sources_skipped", name, "unsupported_id");
            continue;
        }
        const auto started = timestamp();
        // A malformed reply is that source's failure. The other may still answer.
        auto page = [&]() -> Outcome<Page> {
            try {
                return alex ? openAlexPage(*id, lookup) : scholarPage(*id, lookup, contexts);
            } catch (const Json::exception&) {
                return std::unexpected(
                    Failure{"invalid_response", "Expected a citation provider result."});
            } catch (Failure error) {
                return std::unexpected(error);
            }
        }();
        if (budget.stop.stop_requested())
            return std::unexpected(kCancelled);
        if (!page) {
            const std::string_view code = page.error().code;
            noteSource(result,
                       code == "missing_api_key" || code == "invalid_api_key" ? "sources_skipped"
                                                                              : "sources_failed",
                       name, code);
            continue;
        }
        if (page->requests)
            diagnostics["budget"].push_back({{"source", name},
                                             {"limit", alex ? 3 : 1},
                                             {"used", page->requests},
                                             {"exhausted", false}});
        if (!page->note.empty())
            diagnostics["notes"].push_back(page->note);
        // An empty reference list usually means OpenAlex did not parse one.
        const bool empty = alex && lookup.direction == "refs" && page->total == 0uz;
        if (empty)
            diagnostics["notes"].push_back("openalex_refs_empty");
        diagnostics["sources_ok"].push_back(name);
        if (chosen && page->hits.empty())
            break;
        Json coverage = {{"source", name},
                         {"generation", 1},
                         {"fetched", page->rows},
                         {"complete", page->complete},
                         {"capped", page->capped},
                         {"started_at", started},
                         {"finished_at", timestamp()}};
        if (page->total)
            coverage["total_reported"] = *page->total;
        result["coverage"] = Json::array({std::move(coverage)});
        chosen = std::move(*page);
        if (!empty)
            break;
    }
    if (!chosen)
        return result;
    const auto next = lookup.offset + chosen->rows;
    const bool listed = chosen->complete && chosen->total;
    result["has_more"] =
        listed ? next < *chosen->total : !chosen->complete && !chosen->capped && chosen->rows > 0;
    if (result["has_more"] == true)
        result["next_offset"] = next;
    result["truncated"] = !chosen->complete;
    if (chosen->total) {
        result["total_count"] = *chosen->total;
        result["count_kind"] = chosen->complete ? "exact" : "estimate";
    }
    for (auto& hit : chosen->hits)
        hit["truncated"] = !chosen->complete;
    result["hits"] = std::move(chosen->hits);
    SearchRequest request;
    request.stop = budget.stop;
    request.deadline = budget.deadline;
    if (auto marked = annotateCached(policy, result, request, {}); !marked)
        return std::unexpected(marked.error());
    finishPage(result, {});
    return result;
} catch (const Json::exception&) {
    return std::unexpected(Failure{"invalid_response", "Expected a citation provider result."});
} catch (Failure error) {
    return std::unexpected(error);
}
} // namespace paperbridge
