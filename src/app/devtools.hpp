#pragma once
#include <nlohmann/json.hpp>
#include <chrono>
#include <random>
#include <stop_token>
#include <string>
#include <string_view>
#include <paperbridge/app/outcome.hpp>
#include <paperbridge/app/platform.hpp>

namespace paperbridge {

struct BrowserAddress {
    std::string host; // Numeric loopback address.
    unsigned port = 0;
    std::string socketPath; // Empty for an http:// endpoint.
};
// Accepts loopback http:// and ws:// addresses only.
[[nodiscard]] Outcome<BrowserAddress> browserAddress(const std::string& url);

// One websocket to a browser that the user started. Not thread-safe.
class DevTools {
public:
    using Json = nlohmann::json;
    using Time = std::chrono::steady_clock::time_point;

    DevTools() = default;
    DevTools(const DevTools&) = delete;
    DevTools& operator=(const DevTools&) = delete;

    [[nodiscard]] Outcome<void> connect(BrowserAddress address, std::stop_token stop,
                                        Time deadline);
    // Sends one command and waits for its reply. Events are ignored.
    [[nodiscard]] Outcome<Json> call(const std::string& session, const char* method, Json params,
                                     std::stop_token stop, Time deadline);

private:
    [[nodiscard]] Outcome<void> ready(platform::Socket::Event event, std::stop_token stop,
                                      Time deadline) const;
    [[nodiscard]] Outcome<void> send(std::string_view data, std::stop_token stop, Time deadline);
    [[nodiscard]] Outcome<void> fill(std::size_t size, std::stop_token stop, Time deadline);
    [[nodiscard]] Outcome<void> frame(int opcode, std::string_view data, std::stop_token stop,
                                      Time deadline);
    [[nodiscard]] Outcome<std::string> message(std::stop_token stop, Time deadline);

    platform::Socket socket_;
    unsigned next_ = 0;
    std::string input_, partial_;
    std::mt19937 rng_{std::random_device{}()};
};

} // namespace paperbridge
