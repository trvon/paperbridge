#include "fetch.hpp"
#include "console.hpp"
#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/research.hpp>

#include <algorithm>
#include <atomic>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <thread>
#include <unistd.h>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

std::atomic<bool> interrupted = false;
static_assert(std::atomic<bool>::is_always_lock_free);

// Turns the first Ctrl-C into a stop request, so that tabs and a started Chrome are closed. The
// second one ends the program at once.
class Interrupt {
public:
    explicit Interrupt(std::stop_source& stop) {
        struct sigaction action{};
        action.sa_handler = [](int) { interrupted = true; };
        action.sa_flags = static_cast<int>(SA_RESETHAND);
        for (const int signal : {SIGINT, SIGTERM, SIGHUP})
            sigaction(signal, &action, nullptr);
        std::signal(SIGPIPE, SIG_IGN); // all() sees the failed write instead.
        watcher_ = std::jthread([&stop](const std::stop_token& done) {
            while (!done.stop_requested() && !interrupted)
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            if (interrupted)
                stop.request_stop();
        });
    }

private:
    std::jthread watcher_;
};

// One DOI per line. Skips blank lines, # comments and repeats.
std::vector<std::string> readList(const std::string& text) {
    std::vector<std::string> dois, seen;
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
        const auto begin = line.find_first_not_of(" \t\r");
        if (begin == line.npos || line[begin] == '#')
            continue;
        line = line.substr(begin, line.find_last_not_of(" \t\r") - begin + 1);
        const auto doi = normalizedDoi(line);
        const auto& key = doi.empty() ? line : doi;
        if (std::ranges::contains(seen, key))
            continue;
        seen.push_back(key);
        dois.push_back(line);
    }
    return dois;
}
} // namespace

Fetch::Fetch(CLI::App& papers) {
    app_ =
        papers.add_subcommand("fetch", "Fetch PDFs through your signed-in Chrome and store them")
            ->fallthrough();
    auto* doi = app_->add_option("ID", doi_, "DOI");
    app_->add_option("--doi-file", list_, "File with one DOI per line; # starts a comment")
        ->excludes(doi);
    app_->add_option("--out", run_.directory, "Also save each PDF in this directory");
    app_->add_flag("--no-ingest", noStore_,
                   "Do not store the paper; save the PDF in --out (default: current directory)");
    app_->add_flag("--force", force_, "Fetch again even if the text is already stored");
    app_->add_option("--delay-secs", delay_, "Pause between papers of a list (default 5)")
        ->check(CLI::Range(1, 600));
    app_->add_option("--timeout-ms", limit_, "Time limit per paper (default 120000)")
        ->check(CLI::Range(1, 300000));
    app_->add_option("--cdp-url", browser_.address,
                     "DevTools address (default http://127.0.0.1:9222)");
    auto* launch = app_->add_flag("--launch-browser", launch_,
                                  "Start Chrome if none answers, and close it afterwards");
    app_->add_flag("--headless", browser_.headless, "Start it without a window")->needs(launch);
    app_->add_flag("--keep-browser", keep_, "Leave the started Chrome open")->needs(launch);
    app_->add_option("--profile-dir", browser_.profile, "Chrome profile to start it on")
        ->needs(launch);
    app_->add_option("--chrome", browser_.chrome, "Chrome program to start")->needs(launch);
}

std::optional<int> Fetch::run(const LocalPolicy& policy, bool json) {
    if (!*app_)
        return std::nullopt;
    if (doi_.empty() && list_.empty())
        return console::usage("Give a DOI or --doi-file.", json, "paperbridge papers fetch --help");
    std::vector<std::string> dois{doi_};
    if (!list_.empty()) {
        const auto text = loadFile(list_);
        if (!text)
            return console::report({"invalid_input", "Could not read the DOI file."}, json);
        dois = readList(*text);
        if (dois.empty())
            return console::report({"invalid_input", "The file lists no DOIs."}, json);
    }
    run_.store = !noStore_;
    if (noStore_ && run_.directory.empty())
        run_.directory = ".";
    if (std::error_code error; !run_.directory.empty()) {
        std::filesystem::create_directories(run_.directory, error);
        if (!std::filesystem::is_directory(run_.directory, error) ||
            access(run_.directory.c_str(), W_OK) != 0)
            return console::report({"invalid_input", "Could not use the --out directory."}, json);
    }
    if (launch_)
        run_.launch = browser_;
    const Interrupt interrupt(stop_);
    int status = 1;
    if (!list_.empty())
        status = all(policy, dois, json);
    else if (const auto result = one(policy, doi_); !result)
        status = console::report(result.error(), json);
    else {
        console::print(*result, json);
        status = result->at("status") == "ok" ? 0 : 1;
    }
    // A window that asks for a sign-in stays open for the user.
    if (!run_.launched || keep_ || (run_.signIn && !browser_.headless))
        return status;
    const auto stopped = stopBrowser(browser_);
    if (!stopped || stopped->at("status") == "not_stopped")
        std::cerr << "Chrome did not close. Use paperbridge browser stop.\n";
    return status;
}

Outcome<Json> Fetch::one(const LocalPolicy& policy, const std::string& doi) {
    const ProviderBudget budget{stop_.get_token(),
                                Clock::now() + std::chrono::milliseconds(limit_)};
    return fetchPaper(policy, {{"doi", doi}, {"force", force_}, {"cdp_url", browser_.address}},
                      budget, &run_);
}

int Fetch::all(const LocalPolicy& policy, const std::vector<std::string>& dois, bool json) {
    std::size_t saved = 0, tried = 0;
    for (const auto& doi : dois) {
        const auto next = Clock::now() + std::chrono::seconds(run_.opened ? delay_ : 0);
        while (Clock::now() < next && !stop_.stop_requested())
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (stop_.stop_requested())
            return console::report(kCancelled, json);
        run_.opened = false;
        auto result = one(policy, doi);
        ++tried;
        if (!result) {
            // Anything but a slow paper would stop the others too.
            if (std::string_view(result.error().code) != "timeout")
                return console::report(result.error(), json);
            result = Json{{"doi", doi}, {"status", "failed"}, {"reason", result.error().reason}};
        }
        const auto status = result->at("status").get<std::string>();
        saved += status == "ok";
        if (json)
            std::cout << *result << std::endl;
        else
            std::cout << doi << "  " << status << "  "
                      << result->value("reason", result->value("title", "")) << std::endl;
        if (!std::cout)
            return 1; // Nobody reads the results any more.
        if (run_.unreachable)
            break;
    }
    if (!json || tried < dois.size())
        std::cerr << saved << " of " << dois.size() << " fetched"
                  << (tried < dois.size() ? ". Stopped: no browser answers.\n" : ".\n");
    return saved == dois.size() ? 0 : 1;
}
} // namespace paperbridge
