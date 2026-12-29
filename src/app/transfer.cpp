#include "transfer.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <ranges>
#include <string>
#include <paperbridge/app/platform.hpp>
#include <paperbridge/app/settings.hpp>

namespace paperbridge {
namespace {
using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;
using Count = std::uint64_t;

struct Component {
    Count attempts{}, failures{}, totalQueue{}, maxQueue{}, totalTtfb{}, maxTtfb{};
};
struct OriginHealth {
    unsigned consecutiveFailures{};
    Clock::time_point openUntil{};
};
struct Router {
    std::mutex mutex;
    std::mutex healthIoMutex;
    std::once_flag healthLoadOnce;
    std::condition_variable_any available;
    std::map<std::string, unsigned> origins;
    std::map<std::string, OriginHealth> health;
    Count requests{}, attempts{}, retries{}, limited{}, failures{}, active{};
    std::map<std::string, Component> components;
    Json last = nullptr;
};
constexpr std::size_t kMaxHealthEntries = 256;
bool circuitBreakerDisabled() noexcept {
    return std::getenv("PAPERBRIDGE_PROVIDER_FIXTURE_PORT") != nullptr;
}
std::int64_t unixNowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}
std::filesystem::path healthFilePath() {
    if (circuitBreakerDisabled())
        return {};
    const auto base = platform::dataBase();
    if (base.empty())
        return {};
    return base / "paperbridge/provider_health.json";
}
// Lifetime totals for this server process. Component names come only from adapters.
Router& router() {
    static Router instance;
    return instance;
}

std::string originOf(std::string_view url) {
    auto scheme = url.find("://");
    if (scheme == url.npos)
        return {};
    auto root = url.substr(0, url.find_first_of("/?#", scheme + 3));
    return root.contains('@') ? std::string{} : std::string(root);
}

void pruneHealthLocked(Router& state, Clock::time_point now) {
    for (auto it = state.health.begin(); it != state.health.end();) {
        if (it->second.openUntil <= now && it->second.consecutiveFailures < 3)
            it = state.health.erase(it);
        else
            ++it;
    }
    while (state.health.size() >= kMaxHealthEntries) {
        auto oldest = std::ranges::min_element(
            state.health, [](const auto& a, const auto& b) {
                return a.second.openUntil < b.second.openUntil;
            });
        state.health.erase(oldest);
    }
}

void ensureHealthLoaded(Router& state) {
    if (circuitBreakerDisabled())
        return;
    std::call_once(state.healthLoadOnce, [&] {
        std::map<std::string, OriginHealth> loaded;
        try {
            namespace fs = std::filesystem;
            const auto file = healthFilePath();
            if (file.empty())
                return;
            const auto dir = file.parent_path();
            if (platform::isLink(dir) || platform::isLink(file))
                return;
            std::error_code ec;
            const auto st = fs::symlink_status(file, ec);
            if (ec || !fs::is_regular_file(st))
                return;
            const auto size = fs::file_size(file, ec);
            if (ec || size == 0 || size > 1uz * 1024 * 1024)
                return;
            std::ifstream stream(file, std::ios::binary);
            if (!stream)
                return;
            const auto parsed = Json::parse(stream, nullptr, false);
            if (!parsed.is_object())
                return;
            const auto safeSysNow = std::max<std::int64_t>(unixNowSeconds(), 0);
            const auto steadyNow = Clock::now();
            for (const auto& [key, val] : parsed.items()) {
                if (loaded.size() >= kMaxHealthEntries)
                    break;
                if (key.empty() || originOf(key) != key || !val.is_number_integer())
                    continue;
                if (val.is_number_unsigned() &&
                    val.get<std::uint64_t>() >
                        static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
                    continue;
                const auto epochUntil = val.get<std::int64_t>();
                if (epochUntil <= safeSysNow)
                    continue;
                const auto remaining = std::min<std::int64_t>(epochUntil - safeSysNow, 86400);
                loaded[key].openUntil = steadyNow + std::chrono::seconds(remaining);
            }
        } catch (...) {
        }
        if (loaded.empty())
            return;
        const std::lock_guard lock(state.mutex);
        const auto now = Clock::now();
        for (const auto& [key, entry] : loaded) {
            if (const auto it = state.health.find(key); it != state.health.end()) {
                it->second.openUntil = std::max(it->second.openUntil, entry.openUntil);
            } else {
                if (state.health.size() >= kMaxHealthEntries)
                    pruneHealthLocked(state, now);
                if (state.health.size() < kMaxHealthEntries)
                    state.health.emplace(key, entry);
            }
        }
    });
}

using HealthSnapshot = std::vector<std::pair<std::string, Clock::time_point>>;

HealthSnapshot snapshotHealthLocked(const Router& state) {
    const auto steadyNow = Clock::now();
    HealthSnapshot snapshot;
    snapshot.reserve(state.health.size());
    for (const auto& [root, entry] : state.health) {
        if (entry.openUntil > steadyNow)
            snapshot.emplace_back(root, entry.openUntil);
    }
    return snapshot;
}

void writeHealthSnapshot(Router& state, const HealthSnapshot& snapshot) {
    const std::lock_guard ioLock(state.healthIoMutex);
    try {
        namespace fs = std::filesystem;
        const auto file = healthFilePath();
        if (file.empty())
            return;
        const auto dir = file.parent_path();
        if (platform::isLink(dir) || platform::isLink(file))
            return;
        std::error_code ec;
        fs::create_directories(dir, ec);
        if (ec || platform::isLink(dir) || platform::isLink(file))
            return;
        const auto sysNow = unixNowSeconds();
        const auto steadyNow = Clock::now();
        Json out = Json::object();
        for (const auto& [root, openUntil] : snapshot) {
            if (openUntil <= steadyNow)
                continue;
            const auto remaining = std::clamp<std::int64_t>(
                std::chrono::ceil<std::chrono::seconds>(openUntil - steadyNow).count(), 0, 86400);
            if (remaining > 0 && sysNow <= std::numeric_limits<std::int64_t>::max() - remaining)
                out[root] = sysNow + remaining;
        }
        platform::StagedFile staged(dir, ".health-", out.dump());
        if (staged.ready() && !platform::isLink(file))
            static_cast<void>(staged.replace(file));
    } catch (...) {
    }
}

std::string origin(CURL* client, std::string_view targetUrl) {
    if (!targetUrl.empty())
        return originOf(targetUrl);
    char* raw = nullptr;
    if (curl_easy_getinfo(client, CURLINFO_EFFECTIVE_URL, &raw) != CURLE_OK || !raw)
        return {};
    return originOf(raw);
}

CURLcode perform(CURL* client, std::stop_token stop,
                 std::chrono::steady_clock::time_point deadline) noexcept {
    std::unique_ptr<CURLM, decltype(&curl_multi_cleanup)> multi(curl_multi_init(),
                                                                curl_multi_cleanup);
    if (!multi || curl_multi_add_handle(multi.get(), client) != CURLM_OK)
        return CURLE_FAILED_INIT;
    std::stop_callback wake(stop, [raw = multi.get()] { curl_multi_wakeup(raw); });
    CURLcode result = CURLE_RECV_ERROR;
    int active = 1;
    while (!stop.stop_requested()) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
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
        const auto remainingMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        const int waitMs = static_cast<int>(std::clamp<long long>(remainingMs, 1, 40));
        if (curl_multi_poll(multi.get(), nullptr, 0, waitMs, nullptr) != CURLM_OK)
            break;
    }
    if (stop.stop_requested())
        result = CURLE_ABORTED_BY_CALLBACK;
    curl_multi_remove_handle(multi.get(), client);
    return result;
}

} // namespace

CURLcode RoutedRequest::send(CURL* client, std::stop_token stop, Clock::time_point deadline,
                             Clock::duration cooldown, std::string_view targetUrl) {
    if (stop.stop_requested())
        return CURLE_ABORTED_BY_CALLBACK;
    if (Clock::now() >= deadline)
        return CURLE_OPERATION_TIMEDOUT;
    static const auto certificates = platform::certificateFile();
    if (!certificates.empty() &&
        curl_easy_setopt(client, CURLOPT_CAINFO, certificates.c_str()) != CURLE_OK)
        return CURLE_SSL_CACERT_BADFILE;
    const auto root = origin(client, targetUrl);
    const auto queued = Clock::now();
    auto& state = router();
    std::unique_lock lock(state.mutex);
    auto ready = [&] {
        auto it = state.origins.find(root);
        return state.active < 8 && (it == state.origins.end() || it->second < 4);
    };
    state.available.wait_until(lock, stop, deadline, ready);
    if (stop.stop_requested())
        return CURLE_ABORTED_BY_CALLBACK;
    if (Clock::now() >= deadline)
        return CURLE_OPERATION_TIMEDOUT;
    auto& metrics = state.components[component_];
    auto& active = state.origins[root];
    ++active;
    const auto queue = static_cast<Count>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - queued).count());
    if (!id_)
        id_ = ++state.requests;
    else
        ++state.retries;
    ++attempt_;
    ++state.attempts;
    ++state.active;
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
    --state.active;
    if (--active == 0)
        state.origins.erase(root);
    state.available.notify_all();
    if (status == 429 || status == 503)
        ++state.limited;
    if (failed) {
        ++state.failures;
        ++metrics.failures;
    }
    metrics.totalQueue += queue;
    metrics.maxQueue = std::max(metrics.maxQueue, queue);
    metrics.totalTtfb += ttfb;
    metrics.maxTtfb = std::max(metrics.maxTtfb, ttfb);
    state.last = {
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

bool RoutedRequest::originOpen(std::string_view targetUrl) {
    if (circuitBreakerDisabled())
        return false;
    const auto root = originOf(targetUrl);
    if (root.empty())
        return false;
    auto& state = router();
    ensureHealthLoaded(state);
    std::lock_guard lock(state.mutex);
    const auto it = state.health.find(root);
    return it != state.health.end() && Clock::now() < it->second.openUntil;
}

void RoutedRequest::recordSuccess(std::string_view targetUrl) {
    const auto root = originOf(targetUrl);
    if (root.empty())
        return;
    auto& state = router();
    ensureHealthLoaded(state);
    std::optional<HealthSnapshot> snapshot;
    {
        std::lock_guard lock(state.mutex);
        const auto it = state.health.find(root);
        if (it == state.health.end())
            return;
        const bool wasOpen = it->second.openUntil > Clock::now();
        state.health.erase(it);
        if (wasOpen)
            snapshot = snapshotHealthLocked(state);
    }
    if (snapshot)
        writeHealthSnapshot(state, *snapshot);
}

void RoutedRequest::recordFailure(std::string_view targetUrl, Clock::duration cooldown,
                                  bool immediateOpen) {
    if (circuitBreakerDisabled())
        return;
    const auto root = originOf(targetUrl);
    if (root.empty())
        return;
    auto& state = router();
    ensureHealthLoaded(state);
    std::optional<HealthSnapshot> snapshot;
    {
        std::lock_guard lock(state.mutex);
        const auto now = Clock::now();
        if (!state.health.contains(root) && state.health.size() >= kMaxHealthEntries)
            pruneHealthLocked(state, now);
        auto& entry = state.health[root];
        const auto previousOpenUntil = entry.openUntil;
        if (entry.consecutiveFailures < 1000)
            ++entry.consecutiveFailures;
        if (immediateOpen) {
            const auto pause =
                cooldown > Clock::duration::zero() ? cooldown : std::chrono::seconds(30);
            entry.openUntil = std::max(entry.openUntil, now + pause);
        } else if (entry.consecutiveFailures >= 3) {
            const auto pause =
                cooldown > Clock::duration::zero() ? cooldown : std::chrono::seconds(60);
            entry.openUntil = std::max(entry.openUntil, now + pause);
        }
        if (entry.openUntil > previousOpenUntil)
            snapshot = snapshotHealthLocked(state);
    }
    if (snapshot)
        writeHealthSnapshot(state, *snapshot);
}

// Applies to provider APIs and link resolvers; direct open-access PDF downloads keep
// CURLOPT_PROXY="" so they remain bound to the SSRF-checked public socket opener.
std::string configuredProxy() {
    if (std::getenv("PAPERBRIDGE_PROVIDER_FIXTURE_PORT") != nullptr)
        return {};
    const auto* setting = findSetting("http_proxy");
    if (!setting)
        return {};
    if (const char* envVal = std::getenv("PAPERBRIDGE_HTTP_PROXY")) {
        std::string raw(envVal);
        if (raw.empty() || valueProblem(*setting, raw) != nullptr)
            return {};
        return raw;
    }
    struct ProxyCache {
        std::mutex mutex;
        std::filesystem::path path;
        std::optional<platform::FileStamp> stamp;
        std::string value;
        bool initialized = false;
    };
    static ProxyCache cache;
    const auto cfgPath = configPath();
    const auto stamp = cfgPath.empty() ? std::nullopt : platform::fileStamp(cfgPath);
    {
        const std::lock_guard lock(cache.mutex);
        if (cache.initialized && cache.path == cfgPath && cache.stamp == stamp)
            return cache.value;
    }
    std::string resolved;
    if (const auto found = readSetting(*setting);
        found && !found->wrongType && found->value && !found->value->empty() &&
        valueProblem(*setting, *found->value) == nullptr)
        resolved = *found->value;
    {
        const std::lock_guard lock(cache.mutex);
        cache.path = cfgPath;
        cache.stamp = stamp;
        cache.value = resolved;
        cache.initialized = true;
    }
    return resolved;
}

std::optional<Failure> detectInterstitial(long status, std::string_view contentType,
                                          std::string_view body, bool cfMitigated) {
    const auto sample = body.substr(0, std::min<std::size_t>(body.size(), 8192));
    std::string lower;
    lower.reserve(sample.size());
    for (unsigned char c : sample)
        lower.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c));

    auto hasAny = [&](std::initializer_list<std::string_view> markers) {
        return std::ranges::any_of(markers, [&](std::string_view m) { return lower.contains(m); });
    };

    std::string lowerType;
    lowerType.reserve(contentType.size());
    for (unsigned char c : contentType)
        lowerType.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c));
    const auto first = lower.find_first_not_of(" \t\r\n");
    const auto trimmed =
        first == lower.npos ? std::string_view{} : std::string_view(lower).substr(first);
    const bool isHtml = lowerType.contains("text/html") ||
                        trimmed.starts_with("<!doctype html") || trimmed.starts_with("<html");

    const bool hasBotMarker = hasAny({"just a moment", "attention required", "checking your browser",
                                      "anubis", "enable javascript", "captcha",
                                      "verify you are human", "cf-browser-verification",
                                      "ddos-guard"});

    if ((status == 403 || status == 503) && (cfMitigated || (isHtml && hasBotMarker)))
        return Failure{"bot_challenge",
                       "Provider blocked the request with an anti-bot or WAF challenge."};

    if (status == 200) {
        if (isHtml &&
            (cfMitigated || hasBotMarker ||
             hasAny({"sign in", "log in", "login", "access denied", "institutional login",
                     "shibboleth", "wayf", "interstitial"})))
            return Failure{"html_interstitial",
                           "Provider returned an HTML login or challenge page instead of data."};
    }
    return std::nullopt;
}

Json routerSnapshot() {
    auto& state = router();
    std::lock_guard lock(state.mutex);
    Json components = Json::array();
    for (const auto& [name, c] : state.components) {
        components.push_back({{"component", name},
                              {"attempts", c.attempts},
                              {"transport_failures", c.failures},
                              {"total_queue_ms", c.totalQueue},
                              {"max_queue_ms", c.maxQueue},
                              {"total_ttfb_ms", c.totalTtfb},
                              {"max_ttfb_ms", c.maxTtfb}});
    }
    return {{"requests", state.requests},
            {"attempts", state.attempts},
            {"retries", state.retries},
            {"rate_limited", state.limited},
            {"transport_failures", state.failures},
            {"in_flight", state.active},
            {"last_event", state.last},
            {"components", std::move(components)}};
}
} // namespace paperbridge
