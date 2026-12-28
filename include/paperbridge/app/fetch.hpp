#pragma once
#include <nlohmann/json_fwd.hpp>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <paperbridge/app/browser.hpp>
#include <paperbridge/app/policy.hpp>
#include <paperbridge/app/providers.hpp>

namespace paperbridge {
// What the command line adds to a fetch, and what the papers of one list share.
struct FetchRun {
    bool store = true;                    // Add the paper to the corpus.
    std::filesystem::path directory;      // Save a copy of the PDF here. Empty: no copy.
    std::optional<BrowserRequest> launch; // Start this browser if none answers.
    bool launched = false;                // It was started, so the caller closes it.
    bool opened = false;                  // The last paper opened a tab.
    bool unreachable = false;             // No browser answered.
    bool signIn = false;                  // A page asked for a sign-in.
    std::set<std::string> closedHosts;    // Route hosts that asked for a sign-in.
    std::set<std::string> refusedHosts;   // Publishers that the library proxy does not cover.
};
// Fetches one paper through the browser that the user signed in to, and imports it. Opens one tab
// at a time and closes it, except on a sign-in page. Never types, and never reads cookies.
[[nodiscard]] Outcome<nlohmann::json> fetchPaper(const LocalPolicy& policy,
                                                 const nlohmann::json& args, ProviderBudget budget,
                                                 FetchRun* run = nullptr);
} // namespace paperbridge
