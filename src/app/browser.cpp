#include <nlohmann/json.hpp>
#include <paperbridge/app/browser.hpp>

#include "devtools.hpp"
#include "pages.hpp"
#include <paperbridge/app/platform.hpp>
#include <paperbridge/app/policy.hpp>

#include <algorithm>
#include <cstdint>
#include <format>
#include <optional>
#include <string_view>
#include <thread>
#include <vector>

namespace paperbridge {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using platform::ProcessId;

constexpr Failure disabled{"browser_disabled",
                           "Browser use is off. allow_browser in config.toml turns it on."};
constexpr Failure profileInUse{
    "browser_profile_in_use",
    "A Chrome without this DevTools address already uses the profile. Close it and try again."};
constexpr Failure foreign{
    "browser_not_ours",
    "Another browser answers at this address. It was left alone. Use --profile-dir if it runs on "
    "a different Paperbridge profile."};

struct Session {
    BrowserAddress address;
    fs::path profile;
};

Outcome<Session> prepare(const BrowserRequest& request) {
    if (!permitted(Permission::Browser))
        return std::unexpected(disabled);
    auto address = browserAddress(request.address);
    if (!address)
        return std::unexpected(address.error());
    std::error_code error;
    auto profile = request.profile.empty() ? browserProfile() : fs::absolute(request.profile);
    if (profile.empty())
        return std::unexpected(Failure{"invalid_config", "Set HOME or use --profile-dir."});
    profile = fs::weakly_canonical(profile, error);
    // The profile that the user browses with must never be driven or closed.
    for (const auto& own : platform::ownChromeProfiles())
        if (const auto root = fs::weakly_canonical(own, error).generic_string();
            (profile.generic_string() + '/').starts_with(root + '/'))
            return std::unexpected(
                Failure{"invalid_input", "This is your own Chrome profile. Use a separate one."});
    return Session{std::move(*address), std::move(profile)};
}

// Connects, and asks the browser for its own process.
Outcome<ProcessId> identify(DevTools& tools, const BrowserAddress& address, Clock::duration limit) {
    const auto deadline = Clock::now() + limit;
    if (auto connected = tools.connect(address, {}, deadline); !connected)
        return std::unexpected(connected.error());
    const auto reply =
        tools.call("", "SystemInfo.getProcessInfo", Json::object(), {}, Clock::now() + 5s);
    if (!reply)
        return std::unexpected(reply.error());
    for (const auto& process : reply->value("processInfo", Json::array()))
        if (process.value("type", "") == "browser")
            return process.value("id", ProcessId{0});
    return ProcessId{0};
}

bool silent(const Failure& failure) {
    const std::string_view code = failure.code;
    return code == "browser_unavailable" || code == "timeout";
}

constexpr Failure notStarted{"browser_not_found", "Could not start this program. Check its path."};

std::string findChrome() {
    const auto places = platform::chromePrograms();
    const auto found = std::ranges::find_if(places, platform::runnable);
    return found == places.end() ? std::string{} : found->string();
}

Json describe(const BrowserRequest& request, const Session& session, const char* status) {
    return {
        {"status", status}, {"endpoint", request.address}, {"profile", session.profile.string()}};
}

std::string day(double seconds) {
    const std::chrono::sys_seconds time{
        std::chrono::seconds(static_cast<std::int64_t>(std::clamp(seconds, 0.0, 253402300799.0)))};
    return std::format("{:%FT%TZ}", time);
}

// Counts the cookies that the browser would send to a host.
Outcome<Json> countCookies(DevTools& tools, const std::string& host) {
    const auto reply = tools.call("", "Storage.getCookies", Json::object(), {}, Clock::now() + 10s);
    if (!reply)
        return std::unexpected(reply.error());
    std::size_t count = 0, passing = 0;
    std::optional<double> first, last;
    const std::string dotHost = "." + host;
    for (const auto& cookie : reply->value("cookies", Json::array())) {
        const auto domain = cookie.value("domain", "");
        const bool sent = domain.starts_with('.') ? dotHost.ends_with(domain) : domain == host;
        if (!sent)
            continue;
        ++count;
        if (cookie.value("session", false)) {
            ++passing;
            continue;
        }
        const auto expires = cookie.value("expires", 0.0);
        first = std::min(first.value_or(expires), expires);
        last = std::max(last.value_or(expires), expires);
    }
    Json result{{"host", host}, {"cookies", count}, {"session_cookies", passing}};
    if (first) {
        result["earliest_expiry"] = day(*first);
        result["latest_expiry"] = day(*last);
    }
    return result;
}
} // namespace

Outcome<void> openPage(const std::string& url, const std::string& program) {
    auto words = program.empty() ? platform::linkOpener() : std::vector{program};
    words.push_back(url);
    auto child = platform::Program::start(std::move(words));
    if (!child)
        return std::unexpected(notStarted);
    // An opener ends at once. A browser started directly may run on.
    for (const auto deadline = Clock::now() + 2s; Clock::now() < deadline;
         std::this_thread::sleep_for(20ms))
        if (const auto status = child->ended())
            return *status == 0 ? Outcome<void>{}
                                : std::unexpected(Failure{"browser_failed",
                                                          "The browser could not open the link."});
    return {};
}

Outcome<Json> startBrowser(const BrowserRequest& request) try {
    const auto session = prepare(request);
    if (!session)
        return std::unexpected(session.error());
    const auto& [address, profile] = *session;
    {
        DevTools tools;
        const auto running = identify(tools, address, 2s);
        if (running) {
            auto result = describe(request, *session, "already_running");
            result["own_profile"] = platform::profileHolder(profile) == *running;
            if (result.at("own_profile") == false)
                result["next"] = "This browser runs on another profile. papers fetch would use "
                                 "it. Choose another port with --cdp-url for a separate one.";
            return result;
        }
        if (!silent(running.error()))
            return std::unexpected(running.error());
    }
    if (!address.socketPath.empty())
        return std::unexpected(Failure{"invalid_input", "No browser answers at this ws:// address. "
                                                        "Start one with an http:// address."});
    if (platform::profileHolder(profile))
        return std::unexpected(profileInUse);
    const auto chrome = request.chrome.empty() ? findChrome() : request.chrome;
    if (chrome.empty())
        return std::unexpected(Failure{
            "browser_not_found", "No Chrome or Chromium found. Install one or use --chrome."});
    if (fs::create_directories(profile))
        fs::permissions(profile, fs::perms::owner_all);
    // The flag keeps session cookies, which hold most sign-ins. The equivalent setting, written to
    // the profile from outside, did not keep them when tried with Chrome on macOS.
    std::vector<std::string> words{chrome,
                                   "--remote-debugging-port=" + std::to_string(address.port),
                                   "--user-data-dir=" + profile.string(),
                                   "--no-first-run",
                                   "--no-default-browser-check",
                                   "--restore-last-session"};
    if (request.headless)
        words.push_back("--headless=new");
    auto child = platform::Program::start(std::move(words));
    if (!child)
        return std::unexpected(notStarted);
    const auto deadline = Clock::now() + 30s;
    while (Clock::now() < deadline) {
        std::this_thread::sleep_for(100ms);
        DevTools tools;
        const auto running = identify(tools, address, 1s);
        if (running && platform::profileHolder(profile) == *running) {
            auto result = describe(request, *session, "started");
            result["headless"] = request.headless;
            if (!request.headless)
                result["next"] = "Sign in to your institution in the window that opened, then use "
                                 "papers fetch.";
            return result;
        }
        if (child->ended())
            return std::unexpected(Failure{"browser_unavailable",
                                           "Chrome ended before it was ready. Without a "
                                           "display, use --headless."});
    }
    child->terminate();
    return std::unexpected(
        Failure{"browser_unavailable", "Chrome did not answer within 30 seconds and was closed."});
} catch (const fs::filesystem_error&) {
    return std::unexpected(
        Failure{"invalid_input", "Could not create the browser profile. Check its directory."});
} catch (const Json::exception&) {
    return std::unexpected(Failure{"browser_protocol", "The browser sent an unexpected reply."});
}

Outcome<Json> stopBrowser(const BrowserRequest& request) try {
    const auto session = prepare(request);
    if (!session)
        return std::unexpected(session.error());
    const auto& [address, profile] = *session;
    DevTools tools;
    const auto running = identify(tools, address, 2s);
    if (!running) {
        if (!silent(running.error()))
            return std::unexpected(running.error());
        if (platform::profileHolder(profile))
            return std::unexpected(profileInUse);
        return describe(request, *session, "not_running");
    }
    if (*running <= 0 || platform::profileHolder(profile) != *running)
        return std::unexpected(foreign);
    if (request.dryRun)
        return describe(request, *session, "would_stop");
    // The browser may end before it replies.
    (void)tools.call("", "Browser.close", Json::object(), {}, Clock::now() + 5s);
    const auto deadline = Clock::now() + 15s;
    while (platform::profileHolder(profile) && Clock::now() < deadline)
        std::this_thread::sleep_for(50ms);
    if (!platform::profileHolder(profile))
        return describe(request, *session, "stopped");
    auto result = describe(request, *session, "not_stopped");
    result["next"] = "Close its window. Until it ends, a new sign-in may not be saved.";
    return result;
} catch (const Json::exception&) {
    return std::unexpected(Failure{"browser_protocol", "The browser sent an unexpected reply."});
}

Outcome<Json> browserStatus(const BrowserRequest& request) try {
    const auto session = prepare(request);
    if (!session)
        return std::unexpected(session.error());
    const auto& [address, profile] = *session;
    const auto institution = resolveInstitutionPolicy();
    if (!institution)
        return std::unexpected(Failure{"invalid_config", institution.error()});
    DevTools tools;
    const auto running = identify(tools, address, 2s);
    if (!running && !silent(running.error()))
        return std::unexpected(running.error());
    std::error_code error;
    auto result = describe(request, *session, running ? "running" : "not_running");
    result["profile_exists"] = fs::exists(profile, error);
    if (!running) {
        result["next"] = platform::profileHolder(profile)
                             ? "A Chrome without this DevTools address uses the "
                               "profile. Close it, then use browser start."
                             : "Use browser start, then sign in in its window.";
        return result;
    }
    result["own_profile"] = platform::profileHolder(profile) == *running;
    if (!institution->gateway.empty()) {
        auto cookies = countCookies(tools, pages::parse(institution->gateway).host);
        if (!cookies)
            return std::unexpected(cookies.error());
        if (cookies->at("cookies") == 0)
            result["next"] = "There is no sign-in for the gateway. Sign in in the browser window.";
        result["gateway"] = std::move(*cookies);
    }
    return result;
} catch (const Json::exception&) {
    return std::unexpected(Failure{"browser_protocol", "The browser sent an unexpected reply."});
}
} // namespace paperbridge
