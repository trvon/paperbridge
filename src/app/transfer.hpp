#pragma once
#include <nlohmann/json_fwd.hpp>
#include <chrono>
#include <cstdint>
#include <stop_token>
#include <string_view>
#include <curl/curl.h>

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

private:
    const char* component_;
    std::uint64_t id_{};
    unsigned attempt_{};
};
[[nodiscard]] nlohmann::json routerSnapshot();
} // namespace paperbridge
