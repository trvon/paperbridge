#pragma once
#include <optional>
#include <string>

namespace CLI {
class App;
}

namespace paperbridge {
// The config commands, which read and change config.toml.
class Config {
public:
    explicit Config(CLI::App& app);
    // Runs the parsed command, or returns nothing if another command was parsed.
    [[nodiscard]] std::optional<int> run(bool json);

private:
    int init(bool json);
    int get(bool json);
    int change(bool json);
    int check(bool json);
    int snippet();

    CLI::App *init_, *get_, *set_, *unset_, *check_, *path_, *snippet_;
    std::string key_, value_, keyFile_, target_, binary_ = "paperbridge", profile_ = "core";
    bool showSecret_ = false, dryRun_ = false;
};
} // namespace paperbridge
