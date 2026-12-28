#include <nlohmann/json.hpp>
#include <cstdlib>
#include <paperbridge/app/identity.hpp>
#include <paperbridge/app/pdf.hpp>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
constexpr Failure unavailable{
    "view_unavailable",
    "No supported open PDF for this identifier. Request metadata or import the document."};

Outcome<ProviderHit> exact(const DocumentId& id, const OpenRequest& request) {
    const auto source = id.kind == IdentityKind::Arxiv ? Provider::Arxiv : Provider::OpenLibrary;
    SearchRequest search{id.value, 1, 0, 1, request.stop, request.deadline};
    auto hits = adapter(source).search(source, search, {true, 0});
    if (!hits)
        return std::unexpected(hits.error());
    if (hits->empty())
        return std::unexpected(Failure{"not_found", "No matching provider record."});
    return std::move(hits->front());
}

Outcome<Json> document(Json result, const Json& metadata, const std::string& arxiv,
                       const OpenRequest& request) {
    if (arxiv.empty())
        return std::unexpected(unavailable);
    auto bytes = arxivPdf(arxiv, {request.stop, request.deadline});
    if (!bytes)
        return std::unexpected(bytes.error());
    auto text = extractPdf(*bytes, request.stop, request.deadline);
    if (!text)
        return std::unexpected(text.error());
    result["resolved"]["arxiv_id"] = arxiv;
    result["content_provenance"] = {{"origin", "direct_pdf_text"}, {"retrieval", "arxiv"}};
    OpenPlan plan{Source::Arxiv, arxiv, View::Fulltext, request.maxChars, request.offset};
    return withTextPage(std::move(result), *text, plan, request, metadata.value("title", ""),
                        metadata.value("doi", ""), &metadata);
}
} // namespace

Outcome<Json> openExternal(const DocumentId& id, Json resolved, const OpenRequest& request) try {
    if (id.kind == IdentityKind::Url) {
        if (request.view != View::Metadata)
            return std::unexpected(unavailable);
        return Json{{"resolved", resolved},
                    {"metadata", {{"url", id.value}}},
                    {"metadata_status", "identifier_only"}};
    }
    resolved[id.field()] = id.value;
    Json metadata;
    std::string arxiv;
    if (id.kind == IdentityKind::Doi) {
        auto citation = resolveDoi(id.value, {request.stop, request.deadline}, &arxiv);
        if (!citation)
            return std::unexpected(citation.error());
        metadata = std::move(*citation);
        resolved["source"] = "crossref";
        if (request.view != View::Metadata && !arxiv.empty()) {
            auto hit = exact({IdentityKind::Arxiv, arxiv}, request);
            if (!hit)
                return std::unexpected(hit.error());
            if (hit->doi != id.value)
                return std::unexpected(Failure{"invalid_response",
                                               "arXiv record does not confirm the requested DOI."});
        }
    } else {
        auto hit = exact(id, request);
        if (!hit)
            return std::unexpected(hit.error());
        arxiv = hit->arxiv;
        resolved["source"] =
            adapter(id.kind == IdentityKind::Arxiv ? Provider::Arxiv : Provider::OpenLibrary).name;
        metadata = {{id.field(), id.value},
                    {"title", hit->title},
                    {"authors", hit->authors},
                    {"year", hit->year},
                    {"url", hit->url},
                    {"venue", hit->venue},
                    {"abstract_note", hit->abstractText}};
        if (!hit->doi.empty())
            metadata["doi"] = hit->doi;
    }
    Json result = {{"resolved", std::move(resolved)}};
    if (request.view == View::Metadata || request.includeMetadata) {
        if (auto ok = budgetMetadata(result, metadata, request); !ok)
            return std::unexpected(ok.error());
        if (request.view == View::Metadata)
            return result;
    }
    return document(std::move(result), metadata, arxiv, request);
} catch (const Json::exception&) {
    return std::unexpected(Failure{"invalid_response", "Malformed provider metadata."});
}
} // namespace paperbridge
