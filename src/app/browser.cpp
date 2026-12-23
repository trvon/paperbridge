#include <paperbridge/app/browser.hpp>

#include "devtools.hpp"
#include "pages.hpp"
#include <paperbridge/app/policy.hpp>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <optional>
#include <ranges>
#include <spawn.h>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <vector>
#include <sys/wait.h>

extern char** environ;

namespace paperbridge {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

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
    if (const auto* home = std::getenv("HOME"))
        for (const auto* own :
             {"Library/Application Support/Google/Chrome", "Library/Application Support/Chromium",
              ".config/google-chrome", ".config/chromium"})
            if (const auto root = fs::weakly_canonical(fs::path(home) / own, error).string();
                (profile.string() + '/').starts_with(root + '/'))
                return std::unexpected(Failure{
                    "invalid_input", "This is your own Chrome profile. Use a separate one."});
    return Session{std::move(*address), std::move(profile)};
}

// The process that holds the profile, from Chrome's lock: a link to HOST-PID.
std::optional<pid_t> holder(const fs::path& profile) {
    std::error_code error;
    const auto target = fs::read_symlink(profile / "SingletonLock", error).string();
    const auto dash = target.rfind('-');
    pid_t pid = 0;
    if (error || dash == target.npos ||
        std::from_chars(target.data() + dash + 1, target.data() + target.size(), pid).ec !=
            std::errc{} ||
        pid <= 0 || (kill(pid, 0) != 0 && errno == ESRCH))
        return std::nullopt;
    return pid;
}

// Connects, and asks the browser for its own process.
Outcome<pid_t> identify(DevTools& tools, const BrowserAddress& address, Clock::duration limit) {
    const auto deadline = Clock::now() + limit;
    if (auto connected = tools.connect(address, {}, deadline); !connected)
        return std::unexpected(connected.error());
    const auto reply =
        tools.call("", "SystemInfo.getProcessInfo", Json::object(), {}, Clock::now() + 5s);
    if (!reply)
        return std::unexpected(reply.error());
    for (const auto& process : reply->value("processInfo", Json::array()))
        if (process.value("type", "") == "browser")
            return process.value("id", 0);
    return 0;
}

bool silent(const Failure& failure) {
    const std::string_view code = failure.code;
    return code == "browser_unavailable" || code == "timeout";
}

std::string findChrome() {
    std::vector<fs::path> places;
#ifdef __APPLE__
    for (const fs::path root : {"/", std::getenv("HOME") ? std::getenv("HOME") : "/"})
        for (const auto* name : {"Google Chrome", "Chromium"})
            places.push_back(root / "Applications" / (std::string(name) + ".app") /
                             "Contents/MacOS" / name);
#endif
    const auto* path = std::getenv("PATH");
    for (const auto* name :
         {"google-chrome-stable", "google-chrome", "chromium", "chromium-browser"})
        for (const auto directory : std::views::split(std::string_view(path ? path : ""), ':'))
            if (!directory.empty() && directory.front() == '/')
                places.push_back(fs::path(std::string_view(directory)) / name);
    const auto found = std::ranges::find_if(
        places, [](const fs::path& place) { return access(place.c_str(), X_OK) == 0; });
    return found == places.end() ? std::string{} : found->string();
}

// Starts a program that outlives this one and shares nothing with it.
Outcome<pid_t> launch(std::vector<std::string> words) {
    std::vector<char*> arguments, variables;
    for (auto& word : words)
        arguments.push_back(word.data());
    arguments.push_back(nullptr);
    // Chrome has no use for Paperbridge's keys.
    for (auto** entry = environ; *entry; ++entry)
        if (!std::string_view(*entry).starts_with("PAPERBRIDGE_"))
            variables.push_back(*entry);
    variables.push_back(nullptr);
    posix_spawnattr_t attributes;
    posix_spawn_file_actions_t actions;
    posix_spawnattr_init(&attributes);
    posix_spawn_file_actions_init(&actions);
    short flags = POSIX_SPAWN_SETSID;
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
    posix_spawnattr_setflags(&attributes, flags);
    // A caller that reads our output must not wait for Chrome to end.
    for (int fd = 0; fd < 3; ++fd)
        posix_spawn_file_actions_addopen(&actions, fd, "/dev/null", O_RDWR, 0);
    pid_t pid = -1;
    const int error =
        posix_spawnp(&pid, arguments[0], &actions, &attributes, arguments.data(), variables.data());
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attributes);
    if (error)
        return std::unexpected(
            Failure{"browser_not_found", "Could not start this program. Check its path."});
    return pid;
}

Json describe(const BrowserRequest& request, const Session& session, const char* status) {
    return {
        {"status", status}, {"endpoint", request.address}, {"profile", session.profile.string()}};
}

std::string day(double seconds) {
    const auto time = static_cast<std::time_t>(std::clamp(seconds, 0.0, 253402300799.0));
    std::tm parts{};
    char text[32];
    gmtime_r(&time, &parts);
    return {text, std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &parts)};
}

// Counts the cookies that the browser would send to a host.
Outcome<Json> countCookies(DevTools& tools, const std::string& host) {
    const auto reply = tools.call("", "Storage.getCookies", Json::object(), {}, Clock::now() + 10s);
    if (!reply)
        return std::unexpected(reply.error());
    std::size_t count = 0, passing = 0;
    std::optional<double> first, last;
    for (const auto& cookie : reply->value("cookies", Json::array())) {
        const auto domain = cookie.value("domain", "");
        const bool sent = domain.starts_with('.') ? ("." + host).ends_with(domain) : domain == host;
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
#ifdef __APPLE__
    const std::string standard = "/usr/bin/open";
#else
    const std::string standard = "xdg-open";
#endif
    const auto child = launch({program.empty() ? standard : program, url});
    if (!child)
        return std::unexpected(child.error());
    // An opener ends at once. A browser started directly may run on.
    int status = 0;
    for (const auto deadline = Clock::now() + 2s; Clock::now() < deadline;
         std::this_thread::sleep_for(20ms))
        if (waitpid(*child, &status, WNOHANG) == *child)
            return status == 0 ? Outcome<void>{}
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
            result["own_profile"] = holder(profile) == *running;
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
    if (holder(profile))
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
    const auto child = launch(std::move(words));
    if (!child)
        return std::unexpected(child.error());
    const auto deadline = Clock::now() + 30s;
    while (Clock::now() < deadline) {
        std::this_thread::sleep_for(100ms);
        DevTools tools;
        const auto running = identify(tools, address, 1s);
        if (running && holder(profile) == *running) {
            auto result = describe(request, *session, "started");
            result["headless"] = request.headless;
            if (!request.headless)
                result["next"] = "Sign in to your institution in the window that opened, then use "
                                 "papers fetch.";
            return result;
        }
        if (waitpid(*child, nullptr, WNOHANG) == *child)
            return std::unexpected(Failure{"browser_unavailable",
                                           "Chrome ended before it was ready. Without a "
                                           "display, use --headless."});
    }
    kill(*child, SIGTERM);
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
        if (holder(profile))
            return std::unexpected(profileInUse);
        return describe(request, *session, "not_running");
    }
    if (*running <= 0 || holder(profile) != *running)
        return std::unexpected(foreign);
    if (request.dryRun)
        return describe(request, *session, "would_stop");
    // The browser may end before it replies.
    (void)tools.call("", "Browser.close", Json::object(), {}, Clock::now() + 5s);
    const auto deadline = Clock::now() + 15s;
    while (holder(profile) && Clock::now() < deadline)
        std::this_thread::sleep_for(50ms);
    if (!holder(profile))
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
        result["next"] = holder(profile) ? "A Chrome without this DevTools address uses the "
                                           "profile. Close it, then use browser start."
                                         : "Use browser start, then sign in in its window.";
        return result;
    }
    result["own_profile"] = holder(profile) == *running;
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
