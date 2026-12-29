#pragma once
#include <nlohmann/json_fwd.hpp>
#include <chrono>
#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <curl/curl.h>
#include <paperbridge/app/outcome.hpp>

namespace paperbridge {
class RoutedRequest {
public:
    explicit RoutedRequest(const char* component) : component_(component) {}
    RoutedRequest(const RoutedRequest&) = delete;
    RoutedRequest& operator=(const RoutedRequest&) = delete;
    [[nodiscard]] CURLcode send(CURL* client, std::stop_token stop,
                                std::chrono::steady_clock::time_point deadline,
                                std::chrono::steady_clock::duration cooldown = {},
                                std::string_view targetUrl = {});

    [[nodiscard]] static bool originOpen(std::string_view targetUrl);
    static void recordSuccess(std::string_view targetUrl);
    static void recordFailure(std::string_view targetUrl,
                              std::chrono::steady_clock::duration cooldown = {},
                              bool immediateOpen = false);

private:
    const char* component_;
    std::uint64_t id_{};
    unsigned attempt_{};
};
[[nodiscard]] std::optional<Failure> detectInterstitial(long status, std::string_view contentType,
                                                        std::string_view body, bool cfMitigated);
[[nodiscard]] std::string configuredProxy();
[[nodiscard]] nlohmann::json routerSnapshot();
} // namespace paperbridge
