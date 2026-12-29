#pragma once
#include <nlohmann/json_fwd.hpp>
#include <chrono>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <paperbridge/app/discovery.hpp>
#include <paperbridge/app/outcome.hpp>

namespace paperbridge {
struct ProviderBudget {
    std::stop_token stop;
    std::chrono::steady_clock::time_point deadline;
};
enum class Provider {
    Crossref,
    OpenAlex,
    Arxiv,
    Dblp,
    OpenReview,
    HuggingFace,
    EuropePmc,
    Pubmed,
    OpenLibrary,
    SemanticScholar,
    Core,
    Ads,
    ScholarApi,
    Unpaywall, // The rest are not search sources.
    Npm
};
[[nodiscard]] std::string canonicalIsbn(std::string_view input);
[[nodiscard]] std::string arxivId(std::string_view input);
[[nodiscard]] Outcome<std::string> providerBody(Provider source, const std::string& path,
                                                ProviderBudget budget);
[[nodiscard]] std::string encodeComponent(std::string_view value);
[[nodiscard]] Outcome<nlohmann::json> providerJson(Provider source, const std::string& path,
                                                   ProviderBudget budget,
                                                   const std::string& post = {});
[[nodiscard]] Outcome<nlohmann::json> resolveDoi(const std::string& input, ProviderBudget budget,
                                                 std::string* arxivHint = nullptr);
// The best open-access PDF that Unpaywall knows. Empty without one, without unpaywall_email or on
// any failure.
[[nodiscard]] std::string openAccessPdf(const std::string& doi, ProviderBudget budget);
struct OpenCopy {
    std::string url, license;
};
// Asks Unpaywall, then OpenAlex. Returns all unique open-access PDF candidates in priority order.
[[nodiscard]] std::vector<OpenCopy> openAccessCopies(const std::string& doi, ProviderBudget budget);
// Asks Unpaywall, then OpenAlex. The URL is empty if neither knows an open PDF.
[[nodiscard]] OpenCopy openAccessCopy(const std::string& doi, ProviderBudget budget);
[[nodiscard]] Outcome<std::string> arxivPdf(const std::string& id, ProviderBudget budget);
struct ProviderHit {
    std::string title, doi, year, url, pdf, venue, abstractText, arxiv, pmid, isbn, workType;
    std::vector<std::string> authors;
    std::optional<std::size_t> citations;
    std::optional<double> relevance;
    bool openPdf = false;
};
struct SearchDetail {
    bool full = false;
    std::size_t abstractMaxChars = 280;
};
// Cut to the asked length, counted in characters. 0 keeps everything.
void cutAbstract(std::string& text, SearchDetail detail);
using ProviderWindow = std::vector<ProviderHit>;
// Parse one upstream record. Malformed records throw.
[[nodiscard]] ProviderHit openAlexHit(const nlohmann::json& row, SearchDetail detail);
[[nodiscard]] ProviderHit semanticScholarHit(const nlohmann::json& row, SearchDetail detail);
// Stable agent-facing ID, empty when the record has no usable identity.
[[nodiscard]] std::string hitId(const ProviderHit& hit);
[[nodiscard]] nlohmann::json compactHit(ProviderHit& hit, Provider source, const std::string& id);
enum class ProviderAuth { None, ApiKey, Bearer };
struct ProviderAdapter {
    Provider source;
    const char* name;
    const char* origin;
    Outcome<ProviderWindow> (*search)(Provider, const SearchRequest&, SearchDetail);
    ProviderAuth auth = ProviderAuth::None;
    const char* credential = nullptr;
};
[[nodiscard]] Outcome<void> checkProviderAccess(Provider source);
// Also needs a usable key, if this provider takes one.
[[nodiscard]] Outcome<void> checkProviderKey(Provider source);
[[nodiscard]] std::span<const ProviderAdapter> providerAdapters();
[[nodiscard]] const ProviderAdapter& adapter(Provider source);
[[nodiscard]] std::optional<Provider> providerByName(std::string_view name);
[[nodiscard]] Outcome<ProviderWindow> keyedWindow(Provider source, const SearchRequest& request,
                                                  SearchDetail detail);
[[nodiscard]] Outcome<ProviderWindow> catalogWindow(Provider source, const SearchRequest& request,
                                                    SearchDetail detail);
[[nodiscard]] Outcome<ProviderWindow> scholarlyWindow(Provider source, const SearchRequest& request,
                                                      SearchDetail detail);
[[nodiscard]] Outcome<nlohmann::json> crossrefCitation(const nlohmann::json& work);
[[nodiscard]] Outcome<ProviderWindow>
bibliographicWindow(Provider source, const SearchRequest& request, SearchDetail detail);
[[nodiscard]] Outcome<nlohmann::json>
externalSearch(const SearchRequest& request, std::vector<Provider> sources, SearchDetail detail);
} // namespace paperbridge
