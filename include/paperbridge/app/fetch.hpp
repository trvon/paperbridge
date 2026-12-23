#pragma once
#include <nlohmann/json.hpp>
#include <paperbridge/app/policy.hpp>
#include <paperbridge/app/providers.hpp>

namespace paperbridge {
// Fetches one paper through the browser that the user signed in to, and imports it. Opens one tab
// at a time and closes it, except on a sign-in page. Never types, and never reads cookies.
[[nodiscard]] Outcome<nlohmann::json> fetchPaper(const LocalPolicy& policy,
                                                 const nlohmann::json& args, ProviderBudget budget);
} // namespace paperbridge
