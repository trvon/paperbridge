#pragma once
#include <nlohmann/json.hpp>
#include <memory>
#include <string_view>
#include <paperbridge/app/outcome.hpp>
#include <paperbridge/app/policy.hpp>

namespace paperbridge {
enum class McpProfile { Core, Full };
// Runs the server's tools in this process, with the same limits and permissions.
class Tools {
public:
    // The time limit replaces the default of each tool, unless it is 0.
    Tools(const LocalPolicy& policy, int timeoutMs);
    ~Tools();
    [[nodiscard]] Outcome<nlohmann::json> run(std::string_view name, const nlohmann::json& args);

private:
    struct State;
    std::unique_ptr<State> state;
    int timeoutMs;
};
int serveMcp(const LocalPolicy& policy, bool allowGrimmory, McpProfile profile);
} // namespace paperbridge
