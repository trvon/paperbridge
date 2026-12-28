#pragma once
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <paperbridge/app/library.hpp>
#include <paperbridge/app/providers.hpp>

namespace paperbridge {
enum class WriteTool {
    CreateItem,
    UpdateItem,
    DeleteItem,
    CreateCollection,
    UpdateCollection,
    DeleteCollection
};
// Changes the configured cloud library. Requires PAPERBRIDGE_ALLOW_WRITES=1.
[[nodiscard]] Outcome<nlohmann::json> changeLibrary(WriteTool tool, const nlohmann::json& args,
                                                    LibraryBudget budget);
// Joined argument issues behind an invalid_change failure. Repeats no caller text.
[[nodiscard]] std::string changeProblems(WriteTool tool, const nlohmann::json& args);
[[nodiscard]] Outcome<nlohmann::json> validateItem(const nlohmann::json& args,
                                                   ProviderBudget budget);
} // namespace paperbridge
