#pragma once
#include <paperbridge/app/policy.hpp>
#include <paperbridge/app/providers.hpp>

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <filesystem>
#include <mutex>
#include <set>
#include <stop_token>
#include <string_view>
#include <thread>

namespace paperbridge {

// Whether a search also stores the open-access PDFs of its results.
[[nodiscard]] bool mirrors();
// The results of a page that are not stored yet and that name something to look up.
[[nodiscard]] std::vector<nlohmann::json> mirrorable(const nlohmann::json& page);
// Finds an open-access PDF of a result and stores it. Returns the ID, or why there is none.
[[nodiscard]] Outcome<std::string> mirror(const LocalPolicy& policy, const nlohmann::json& hit,
                                          ProviderBudget budget);

// Durable retry queue for hits that failed transiently during background mirroring.
void enqueueMirrorRetry(const std::filesystem::path& corpus, const nlohmann::json& hit,
                        std::string_view reason);
[[nodiscard]] Outcome<nlohmann::json> mirrorQueueStatus(const std::filesystem::path& corpus);
[[nodiscard]] Outcome<nlohmann::json> drainMirrorQueue(const LocalPolicy& policy,
                                                       std::size_t limit, std::stop_token stop);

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
