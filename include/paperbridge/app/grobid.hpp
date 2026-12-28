#pragma once
#include <paperbridge/app/outcome.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <stop_token>
#include <string>
#include <string_view>

namespace paperbridge {

// A GROBID service that the user runs, or that is started with Docker on this computer.
struct GrobidPolicy {
    std::string url;   // Empty: start one.
    std::string image; // Used only to start one.
    std::chrono::seconds timeout{};
    [[nodiscard]] bool on() const { return !url.empty() || !image.empty(); }
};
// Off if the settings do not name a service, or name an unusable one.
[[nodiscard]] GrobidPolicy resolveGrobidPolicy();

// Has metadata, sections, references and figures, with an empty value for what is not there.
struct ParsedPaper {
    nlohmann::json tree;
};
[[nodiscard]] Outcome<ParsedPaper> parsePaper(const GrobidPolicy& policy, std::string_view pdf,
                                              const std::stop_token& stop,
                                              std::chrono::steady_clock::time_point deadline);
// Reads the XML that GROBID returns.
[[nodiscard]] Outcome<ParsedPaper> parseTei(std::string_view xml);

} // namespace paperbridge
