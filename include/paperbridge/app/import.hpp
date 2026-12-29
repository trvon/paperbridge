#pragma once
#include <nlohmann/json.hpp>
#include <chrono>
#include <filesystem>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>
#include <paperbridge/app/outcome.hpp>

namespace paperbridge {

struct ImportRequest {
    std::string bytes;
    // Supplies the file type and, for a new record, the title.
    std::filesystem::path name;
    // Fields to set. A record that already exists keeps every other field.
    nlohmann::ordered_json metadata = nlohmann::ordered_json::object();
    bool fulltext = true;
    // Remove other records that have the DOI in metadata, and their files.
    bool replaceCopies = false;
    std::stop_token stop{};
    std::chrono::steady_clock::time_point deadline;
};

struct Imported {
    nlohmann::ordered_json paper;
    std::vector<std::string> replaced;
    bool extracted = false; // This import read the text. False if it was already stored.
};

// Whether a corpus.json row has the fields that every reader needs, with the right types.
// Readers skip other rows and writers keep them, so one damaged row never blocks the rest.
[[nodiscard]] bool usableRecord(const nlohmann::json& row);
[[nodiscard]] bool usableRecord(const nlohmann::ordered_json& row);
[[nodiscard]] std::string licenseName(std::string_view value);
// Adds or updates one record and returns its "paper" object. Never edits a
// search index.
[[nodiscard]] Outcome<Imported> importPaper(const std::filesystem::path& root,
                                            const ImportRequest& request);
// Removes one record, its files and its share manifest. Returns its "paper" object.
[[nodiscard]] Outcome<nlohmann::ordered_json> removePaper(const std::filesystem::path& root,
                                                          const std::string& id);
// Notes in the record that YAMS has the paper under this hash.
[[nodiscard]] Outcome<void> noteYamsHash(const std::filesystem::path& root, const std::string& id,
                                         const std::string& hash, const std::stop_token& stop);
// Checks that the license allows redistribution and, if save is set, writes seeds/ID.json.
[[nodiscard]] Outcome<nlohmann::ordered_json> sharePaper(const std::filesystem::path& root,
                                                         const std::string& id, bool save);

} // namespace paperbridge
