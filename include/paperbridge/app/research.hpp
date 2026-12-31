#pragma once
#include <nlohmann/json_fwd.hpp>
#include <memory>
#include <paperbridge/app/grimmory.hpp>
#include <paperbridge/app/providers.hpp>

namespace paperbridge {
// The usable rows of corpus.json. damaged receives the number of rows left out. A server gets the
// same rows again until the file changes.
using Catalog = std::shared_ptr<const nlohmann::json>;
[[nodiscard]] Outcome<Catalog> loadCatalog(const std::filesystem::path& root,
                                           std::size_t* damaged = nullptr);
[[nodiscard]] Outcome<std::vector<CachedPaper>>
cachedPapers(const std::filesystem::path& root, std::stop_token stop = {}, bool abstracts = false,
             std::size_t* damagedOut = nullptr);
// Papers that are being written, in the user's YAMS store or in an exported file.
[[nodiscard]] bool workspaceReady();
[[nodiscard]] Outcome<nlohmann::json> workspaceSearch(const SearchRequest& request);
[[nodiscard]] Outcome<nlohmann::json> openWorkspace(const OpenRequest& request);
[[nodiscard]] Outcome<nlohmann::json> withTextPage(nlohmann::json result, std::string_view text,
                                                   OpenPlan plan, const OpenRequest& request,
                                                   std::string_view title,
                                                   std::string_view doi = {},
                                                   const nlohmann::json* fields = nullptr);
struct DocumentInfo {
    std::string_view item, attachment, title, doi, origin;
    const nlohmann::json* fields = nullptr;
};
[[nodiscard]] Outcome<void> addStructure(nlohmann::json& result, DocumentInfo info,
                                         std::string_view text, const OpenRequest& request);
[[nodiscard]] Outcome<nlohmann::json> skillScaffold(const nlohmann::json& tree,
                                                    std::stop_token stop);
enum class Snapshots { Disabled, Configured };
[[nodiscard]] Outcome<nlohmann::json> catalogSearch(const SearchRequest& query,
                                                    Snapshots snapshots);
[[nodiscard]] Outcome<nlohmann::json> openSnapshot(const OpenRequest& request);
[[nodiscard]] Outcome<nlohmann::json>
openCatalog(const LocalPolicy& policy, const nlohmann::json& catalog, const OpenRequest& request);
[[nodiscard]] Outcome<nlohmann::json> openLocal(const LocalPolicy& policy,
                                                const OpenRequest& request);
[[nodiscard]] Outcome<nlohmann::json>
localSearch(const LocalPolicy& policy, const SearchRequest& request, SearchDetail detail = {});
// Public match kinds are coarser than the reasons used for ranking.
[[nodiscard]] nlohmann::json matchInfo(std::string_view kind, double score);
// Record why a source contributed nothing: list is sources_skipped or sources_failed.
void noteSource(nlohmann::json& page, const char* list, std::string_view source,
                std::string_view reason);
// Mark external hits already held in the local cache.
[[nodiscard]] Outcome<void> annotateCached(const LocalPolicy& policy, nlohmann::json& page,
                                           const SearchRequest& request, SearchDetail detail);
// Bound titles and authors in compact pages.
void finishPage(nlohmann::json& page, SearchDetail detail);
struct Federation {
    bool paperseed = true;
    bool research = false;
    bool grimmory = true;
    std::vector<Provider> external{};
    SearchDetail detail{};
};
[[nodiscard]] Outcome<nlohmann::json> federatedSearch(const LocalPolicy& policy,
                                                      const SearchRequest& request,
                                                      Snapshots snapshots,
                                                      Federation selection = {});
[[nodiscard]] Outcome<void> budgetMetadata(nlohmann::json& result, nlohmann::json item,
                                           const OpenRequest& request);
} // namespace paperbridge
