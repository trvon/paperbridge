#pragma once
#include <paperbridge/app/outcome.hpp>

#include <nlohmann/json_fwd.hpp>

#include <chrono>
#include <filesystem>
#include <stop_token>
#include <string>
#include <vector>

namespace paperbridge {

// Runs the user's own yams, which knows where their store is.
struct Yams {
    std::stop_token stop;
    std::chrono::steady_clock::time_point deadline;

    [[nodiscard]] static bool installed();
    [[nodiscard]] Outcome<std::string> operator()(const std::vector<std::string>& arguments) const;
    // The text of a document. Empty if YAMS knows it but no longer has it.
    [[nodiscard]] Outcome<std::string> text(const std::string& hash) const;
};

// Also adds a stored paper to YAMS and notes its hash there, if paperseed_yams_enabled is on.
// Sets yams_indexed in the result then. A failure leaves the paper stored.
void copyToYams(const std::filesystem::path& root, const std::string& id, std::stop_token stop,
                nlohmann::json& result);

} // namespace paperbridge
