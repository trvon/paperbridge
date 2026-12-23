#include "transfer.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace paperbridge {
namespace {
using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;
using Count = std::uint64_t;

struct Component {
    Count attempts{}, failures{}, totalQueue{}, maxQueue{}, totalTtfb{}, maxTtfb{};
};
struct Router {
    std::mutex mutex;
    std::condition_variable_any available;
    std::map<std::string, unsigned> origins;
    Count requests{}, attempts{}, retries{}, limited{}, failures{}, active{};
    std::map<std::string, Component> components;
    Json last = nullptr;
};
// Lifetime totals for this server process. Component names come only from adapters.
Router router;

std::string origin(CURL* client) {
    char* raw = nullptr;
    if (curl_easy_getinfo(client, CURLINFO_EFFECTIVE_URL, &raw) != CURLE_OK || !raw)
        return {};
    std::string_view url(raw);
    auto scheme = url.find("://");
    if (scheme == url.npos)
        return {};
    auto root = url.substr(0, url.find_first_of("/?#", scheme + 3));
    return root.contains('@') ? std::string{} : std::string(root);
}

CURLcode perform(CURL* client, std::stop_token stop,
                 std::chrono::steady_clock::time_point deadline) noexcept {
    std::unique_ptr<CURLM, decltype(&curl_multi_cleanup)> multi(curl_multi_init(),
                                                                curl_multi_cleanup);
    if (!multi || curl_multi_add_handle(multi.get(), client) != CURLM_OK)
        return CURLE_FAILED_INIT;
    CURLcode result = CURLE_RECV_ERROR;
    int active = 1;
    while (!stop.stop_requested()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            result = CURLE_OPERATION_TIMEDOUT;
            break;
        }
        if (curl_multi_perform(multi.get(), &active) != CURLM_OK)
            break;
        if (!active) {
            int left = 0;
            if (auto* message = curl_multi_info_read(multi.get(), &left);
                message && message->msg == CURLMSG_DONE)
                result = message->data.result;
            break;
        }
        if (curl_multi_poll(multi.get(), nullptr, 0, 40, nullptr) != CURLM_OK)
            break;
    }
    curl_multi_remove_handle(multi.get(), client);
    return result;
}

} // namespace

CURLcode RoutedRequest::send(CURL* client, std::stop_token stop, Clock::time_point deadline,
                             Clock::duration cooldown) {
    if (stop.stop_requested())
        return CURLE_ABORTED_BY_CALLBACK;
    if (Clock::now() >= deadline)
        return CURLE_OPERATION_TIMEDOUT;
    const auto root = origin(client);
    const auto queued = Clock::now();
    std::unique_lock lock(router.mutex);
    auto ready = [&] {
        auto it = router.origins.find(root);
        return router.active < 8 && (it == router.origins.end() || it->second < 4);
    };
    router.available.wait_until(lock, stop, deadline, ready);
    if (stop.stop_requested())
        return CURLE_ABORTED_BY_CALLBACK;
    if (Clock::now() >= deadline)
        return CURLE_OPERATION_TIMEDOUT;
    auto& metrics = router.components[component_];
    auto& active = router.origins[root];
    ++active;
    const auto queue = static_cast<Count>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - queued).count());
    if (!id_)
        id_ = ++router.requests;
    else
        ++router.retries;
    ++attempt_;
    ++router.attempts;
    ++router.active;
    ++metrics.attempts;
    lock.unlock();

    const auto started = Clock::now();
    const auto result = perform(client, stop, deadline);
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
    long status = 0;
    curl_off_t firstByte = 0;
    curl_easy_getinfo(client, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_getinfo(client, CURLINFO_STARTTRANSFER_TIME_T, &firstByte);
    const Count ttfb =
        firstByte > 0 ? static_cast<Count>(firstByte) / 1000 : static_cast<Count>(elapsed);
    const bool failed = result != CURLE_OK && !stop.stop_requested();
    lock.lock();
    --router.active;
    if (--active == 0)
        router.origins.erase(root);
    router.available.notify_all();
    if (status == 429 || status == 503)
        ++router.limited;
    if (failed) {
        ++router.failures;
        ++metrics.failures;
    }
    metrics.totalQueue += queue;
    metrics.maxQueue = std::max(metrics.maxQueue, queue);
    metrics.totalTtfb += ttfb;
    metrics.maxTtfb = std::max(metrics.maxTtfb, ttfb);
    router.last = {
        {"request_id", id_},
        {"component", component_},
        {"origin", root},
        {"attempt", attempt_},
        {"status", status},
        {"cooldown_ms", std::chrono::duration_cast<std::chrono::milliseconds>(cooldown).count()},
        {"queue_ms", queue},
        {"ttfb_ms", ttfb}};
    return result;
}

Json routerSnapshot() {
    std::lock_guard lock(router.mutex);
    Json components = Json::array();
    for (const auto& [name, c] : router.components) {
        components.push_back({{"component", name},
                              {"attempts", c.attempts},
                              {"transport_failures", c.failures},
                              {"total_queue_ms", c.totalQueue},
                              {"max_queue_ms", c.maxQueue},
                              {"total_ttfb_ms", c.totalTtfb},
                              {"max_ttfb_ms", c.maxTtfb}});
    }
    return {{"requests", router.requests},
            {"attempts", router.attempts},
            {"retries", router.retries},
            {"rate_limited", router.limited},
            {"transport_failures", router.failures},
            {"in_flight", router.active},
            {"last_event", router.last},
            {"components", std::move(components)}};
}
} // namespace paperbridge
