#pragma once
#include <paperbridge/app/policy.hpp>
#include <paperbridge/app/providers.hpp>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <set>
#include <thread>

namespace paperbridge {

// Whether a search also stores the open-access PDFs of its results.
[[nodiscard]] bool mirrors();
// The results of a page that are not stored yet and that name something to look up.
[[nodiscard]] std::vector<nlohmann::json> mirrorable(const nlohmann::json& page);
// Finds an open-access PDF of a result and stores it. Returns the ID, or why there is none.
[[nodiscard]] Outcome<std::string> mirror(const LocalPolicy& policy, const nlohmann::json& hit,
                                          ProviderBudget budget);

// Stores results in the background, so that a search does not wait. Failures are not reported:
// papers fetch says why a paper cannot be stored.
class Mirror {
public:
    explicit Mirror(const LocalPolicy& policy);
    void add(std::vector<nlohmann::json> hits);

private:
    void run(const std::stop_token& stop);

    const LocalPolicy& policy_;
    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::deque<nlohmann::json> waiting_;
    std::set<std::string> seen_;
    std::jthread worker_; // Last: it uses the rest.
};

} // namespace paperbridge
