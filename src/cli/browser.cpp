#include "browser.hpp"
#include "console.hpp"
#include <CLI/CLI.hpp>

namespace paperbridge {
Browser::Browser(CLI::App& app) {
    auto* group = app.add_subcommand("browser", "Start, check or close the Chrome for papers fetch")
                      ->require_subcommand(1, 1)
                      ->fallthrough();
    auto command = [&](const char* name, const char* help) {
        auto* sub = group->add_subcommand(name, help)->fallthrough();
        sub->add_option("--cdp-url", request_.address,
                        "DevTools address on this machine (default http://127.0.0.1:9222)");
        sub->add_option("--profile-dir", request_.profile,
                        "Chrome profile directory (default: Paperbridge's own)");
        return sub;
    };
    start_ = command("start", "Start Chrome on its own profile, so that a sign-in is kept");
    start_->add_option("--chrome", request_.chrome, "Chrome program (default: the installed one)");
    start_->add_flag("--headless", request_.headless, "No window. Sign in once without this first");
    status_ = command("status", "Show the browser and count the gateway's cookies");
    stop_ = command("stop", "Close Chrome cleanly, so that its sign-in is saved");
    stop_->add_flag("--dry-run", request_.dryRun, "Only say what would be closed");
}

std::optional<int> Browser::run(bool json) const {
    if (!*start_ && !*stop_ && !*status_)
        return std::nullopt;
    const auto result = *start_  ? startBrowser(request_)
                        : *stop_ ? stopBrowser(request_)
                                 : browserStatus(request_);
    if (!result)
        return console::report(result.error(), json);
    console::print(*result, json);
    return result->at("status") == "not_stopped" ? 1 : 0;
}
} // namespace paperbridge
