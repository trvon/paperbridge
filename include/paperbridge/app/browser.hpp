#pragma once
#include <nlohmann/json_fwd.hpp>
#include <filesystem>
#include <string>
#include <paperbridge/app/outcome.hpp>

namespace paperbridge {
struct BrowserRequest {
    std::string address = "http://127.0.0.1:9222"; // DevTools, on this machine only.
    std::filesystem::path profile;                 // Empty: browserProfile().
    std::string chrome;                            // Program to start. Empty: look for one.
    bool headless = false, dryRun = false;
};
// The Chrome that keeps the institution's sign-in. It has its own profile, apart from the one that
// the user browses with. All of these need allow_browser.
[[nodiscard]] Outcome<nlohmann::json> startBrowser(const BrowserRequest& request);
// Closes only a browser that runs on the profile.
[[nodiscard]] Outcome<nlohmann::json> stopBrowser(const BrowserRequest& request);
// Counts the gateway's cookies. Their names and values are dropped unread.
[[nodiscard]] Outcome<nlohmann::json> browserStatus(const BrowserRequest& request);
// Opens a link in the user's own browser, or with a program that gets it as its only argument.
[[nodiscard]] Outcome<void> openPage(const std::string& url, const std::string& program);
} // namespace paperbridge
