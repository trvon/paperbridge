#pragma once
#include <nlohmann/json.hpp>
#include <string>
#include "mcp.hpp"
#include <CLI/CLI.hpp>

namespace paperbridge {
// The item and collection commands, which change a cloud Zotero library.
class Changes {
public:
    explicit Changes(CLI::App& app);
    // Runs the parsed command, or returns nothing if another command was parsed.
    [[nodiscard]] std::optional<int> run(Tools& tools, bool json);

private:
    struct Command {
        CLI::App* app;
        const char* tool;
        const char* wrapper; // Argument that holds the fields, or null.
    };
    std::vector<Command> commands;
    nlohmann::json fields = nlohmann::json::object();
    std::string file;
    bool online = false;
};
} // namespace paperbridge
