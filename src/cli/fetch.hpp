#pragma once
#include <optional>
#include <stop_token>
#include <paperbridge/app/fetch.hpp>

namespace CLI {
class App;
}

namespace paperbridge {
// papers fetch, for one paper or a list.
class Fetch {
public:
    explicit Fetch(CLI::App& papers);
    // Runs the parsed command, or returns nothing if another command was parsed.
    [[nodiscard]] std::optional<int> run(const LocalPolicy& policy, bool json);
    [[nodiscard]] CLI::App* app() const { return app_; }

private:
    [[nodiscard]] Outcome<nlohmann::json> one(const LocalPolicy& policy, const std::string& doi);
    int all(const LocalPolicy& policy, const std::vector<std::string>& dois, bool json);

    CLI::App* app_;
    std::string doi_, list_;
    BrowserRequest browser_;
    FetchRun run_;
    std::stop_source stop_;
    int delay_ = 5, limit_ = 120000;
    bool force_ = false, launch_ = false, keep_ = false, noStore_ = false;
};
} // namespace paperbridge
