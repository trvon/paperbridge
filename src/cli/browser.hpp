#pragma once
#include <optional>
#include <paperbridge/app/browser.hpp>

namespace CLI {
class App;
}

namespace paperbridge {
// The browser commands, for the Chrome that papers fetch uses.
class Browser {
public:
    explicit Browser(CLI::App& app);
    // Runs the parsed command, or returns nothing if another command was parsed.
    [[nodiscard]] std::optional<int> run(bool json) const;

private:
    CLI::App *start_, *stop_, *status_;
    BrowserRequest request_;
};
} // namespace paperbridge
