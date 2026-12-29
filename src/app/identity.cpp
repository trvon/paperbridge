#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdlib>
#include <memory>
#include <curl/curl.h>
#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/identity.hpp>
#include <paperbridge/app/library.hpp>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
constexpr Failure invalid{
    "invalid_input",
    "Use a DOI, arXiv ID, checksum-valid ISBN or HTTP(S) URL without credentials."};

std::string canonicalUrl(const std::string& value) {
    if ((!value.starts_with("https://") && !value.starts_with("http://")) ||
        value.find_first_of(" \\") != value.npos)
        return {};
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> url(curl_url(), curl_url_cleanup);
    if (!url ||
        curl_url_set(url.get(), CURLUPART_URL, value.c_str(), CURLU_DISALLOW_USER) != CURLUE_OK)
        return {};
    auto part = [&](CURLUPart key) {
        char* raw = nullptr;
        if (curl_url_get(url.get(), key, &raw, CURLU_NO_DEFAULT_PORT) != CURLUE_OK)
            return std::string{};
        std::unique_ptr<char, decltype(&curl_free)> owned(raw, curl_free);
        return std::string(raw);
    };
    auto host = part(CURLUPART_HOST);
    if (host.empty())
        return {};
    for (auto& c : host)
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    if (curl_url_set(url.get(), CURLUPART_HOST, host.c_str(), 0) != CURLUE_OK ||
        curl_url_set(url.get(), CURLUPART_FRAGMENT, nullptr, 0) != CURLUE_OK)
        return {};
    return part(CURLUPART_URL);
}

DocumentId route(const DocumentId& input) {
    if (input.kind != IdentityKind::Url)
        return input;
    const auto& url = input.value;
    if (url.contains('?'))
        return input;
    if (auto id = arxivId(url); !id.empty())
        return {IdentityKind::Arxiv, id};
    for (std::string_view prefix : {"https://doi.org/", "http://doi.org/", "https://dx.doi.org/",
                                    "https://openlibrary.org/isbn/"}) {
        if (!url.starts_with(prefix))
            continue;
        auto id = documentId(prefix.ends_with("isbn/") ? "isbn" : "doi",
                             std::string_view(url).substr(prefix.size()));
        if (id)
            return *id;
    }
    return input;
}

bool matches(const Json& metadata, const DocumentId& wanted) {
    auto field = wanted.kind == IdentityKind::Url ? "source_url" : wanted.field();
    auto it = metadata.find(field);
    if (it != metadata.end() && it->is_string()) {
        auto actual = documentId(wanted.field(), it->get_ref<const std::string&>());
        return actual && actual->value == wanted.value;
    }
    auto url = metadata.find("source_url");
    if (url == metadata.end() || !url->is_string())
        return false;
    const auto& value = url->get_ref<const std::string&>();
    if (wanted.kind == IdentityKind::Arxiv)
        return arxivId(value) == wanted.value;
    if (wanted.kind == IdentityKind::Doi)
        return normalizedDoi(value) == wanted.value;
    return false;
}
} // namespace

const char* DocumentId::field() const {
    switch (kind) {
        case IdentityKind::Doi:
            return "doi";
        case IdentityKind::Arxiv:
            return "arxiv_id";
        case IdentityKind::Isbn:
            return "isbn";
        case IdentityKind::Url:
            return "url";
    }
    std::unreachable();
}

Outcome<DocumentId> documentId(std::string_view field, std::string_view value) {
    if (value.empty() || value.size() > 2048 ||
        std::ranges::any_of(value, [](unsigned char c) { return c < 32 || c == 127; }))
        return std::unexpected(invalid);
    DocumentId id{};
    if (field == "doi")
        id = {IdentityKind::Doi, normalizedDoi(std::string(value))};
    else if (field == "arxiv_id" || field == "arxiv")
        id = {IdentityKind::Arxiv, arxivId(value)};
    else if (field == "isbn")
        id = {IdentityKind::Isbn, canonicalIsbn(value)};
    else if (field == "url")
        id = {IdentityKind::Url, canonicalUrl(std::string(value))};
    else if (field == "pmid")
        return std::unexpected(Failure{
            "invalid_input", "PMID is discovery-only. Open a returned DOI or URL instead."});
    if (id.value.empty())
        return std::unexpected(invalid);
    return id;
}

Outcome<Json> openIdentified(const LocalPolicy& policy, const DocumentId& id, OpenRequest request,
                             LibrarySession& session) try {
    auto lookup = route(id);
    Json resolved = {{id.field(), id.value}, {lookup.field(), lookup.value}};
    if (!request.hitId.empty())
        resolved["hit_id"] = request.hitId;
    if (request.stop.stop_requested())
        return std::unexpected(kCancelled);
    if (std::chrono::steady_clock::now() >= request.deadline)
        return std::unexpected(kTimeout);
    if (std::filesystem::exists(policy.corpus / "corpus.json")) {
        auto catalog = loadCatalog(policy.corpus);
        if (!catalog)
            return std::unexpected(catalog.error());
        std::string key;
        int priority = -1;
        for (const auto& row : **catalog) {
            if (request.stop.stop_requested())
                return std::unexpected(kCancelled);
            if (std::chrono::steady_clock::now() >= request.deadline)
                return std::unexpected(kTimeout);
            const auto& paper = row.at("paper");
            const auto& metadata = paper.at("metadata");
            if (!matches(metadata, id) && (lookup.kind == id.kind || !matches(metadata, lookup)))
                continue;
            auto candidate = metadata.at("id").get<std::string>();
            int rank =
                row.contains("full_text_path") && row.at("full_text_path").is_string() ? 2
                : paper.contains("file") && paper.at("file").value("mime", "") == "application/pdf"
                    ? 1
                    : 0;
            if (rank > priority || (rank == priority && candidate < key)) {
                key = std::move(candidate);
                priority = rank;
            }
        }
        if (priority >= 0) {
            auto local = request;
            local.hitId = {};
            local.paperId = key;
            auto result = openCatalog(policy, **catalog, local);
            if (result) {
                result->at("resolved").update(resolved);
                return result;
            }
            if (std::string_view(result.error().code) != "view_unavailable")
                return std::unexpected(result.error());
        }
    }
    const bool providers = permitted(Permission::Providers);
    if (resolveLibraryPolicy()) {
        auto result = readLibrary(LibraryRead::Open, Json::object(),
                                  {session, request.stop, request.deadline, &request, &id});
        if (result) {
            result->at("resolved").update(resolved);
            result->at("resolved")["source"] = "zotero";
            return result;
        }
        const std::string_view code = result.error().code;
        if (code != "no_identity_match" && code != "view_unavailable")
            return std::unexpected(result.error());
        if (code == "view_unavailable" && !providers)
            return std::unexpected(result.error());
    }
    if (providers)
        return openExternal(lookup, std::move(resolved), request);
    if (request.view != View::Metadata)
        return std::unexpected(Failure{
            "view_unavailable",
            "No exact cached document. Import the paper or supply an authorized library key."});
    return Json{{"resolved", resolved},
                {"metadata", {{id.field(), id.value}}},
                {"metadata_status", "identifier_only"}};
} catch (const Json::exception&) {
    return std::unexpected(kInvalidCorpus);
} catch (const std::filesystem::filesystem_error&) {
    return std::unexpected(kInvalidCorpus);
}
} // namespace paperbridge
