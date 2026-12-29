#pragma once
#include <optional>

namespace CLI {
class App;
}

namespace paperbridge {
// Updates a copy that npm installed.
class Update {
public:
    explicit Update(CLI::App& app);
    // Runs the parsed command, or returns nothing if another command was parsed.
    [[nodiscard]] std::optional<int> run(bool json) const;

private:
    CLI::App* update_;
};
// One line on a terminal's stderr if npm has a newer version. Asks npm at most once a day, and only
// for a copy that npm installed. Needs allow_providers and update_check_enabled.
void mentionUpdate();
} // namespace paperbridge
