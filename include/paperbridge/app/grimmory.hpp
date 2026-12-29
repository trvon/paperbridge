#pragma once

#include <paperbridge/app/discovery.hpp>
#include <paperbridge/app/outcome.hpp>
#include <paperbridge/app/policy.hpp>

namespace paperbridge {

struct CatalogBook {
    std::string hitId;
    std::string title;
    std::vector<std::string> authors;
    std::string providerId{};
    std::string doi{};
};

struct CatalogPage {
    std::vector<CatalogBook> books;
    bool hasMore = false;
};

inline constexpr std::size_t kDownloadLimit = 64 * 1024 * 1024;
[[nodiscard]] Outcome<std::size_t> downloadGrimmory(const GrimmoryPolicy& policy,
                                                    std::string_view id,
                                                    const std::filesystem::path& destination,
                                                    std::size_t limit);

[[nodiscard]] Outcome<CatalogPage> searchGrimmory(const GrimmoryPolicy& policy,
                                                  const SearchRequest& request);
[[nodiscard]] Outcome<CatalogBook> openGrimmory(const GrimmoryPolicy& policy,
                                                const std::string& hitId);

} // namespace paperbridge
