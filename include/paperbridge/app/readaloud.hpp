#pragma once
#include <paperbridge/app/library.hpp>
#include <paperbridge/app/policy.hpp>

namespace paperbridge {
// Prepares whole documents as text chunks. Nothing here contacts Vox.
struct ReadAloud {
    LibrarySession& library;
    const LocalPolicy& policy;
    std::stop_token stop;
    std::chrono::steady_clock::time_point deadline;
    std::size_t chunkChars;
};
[[nodiscard]] Outcome<nlohmann::json> attachmentChunks(const std::string& key, ReadAloud context);
[[nodiscard]] Outcome<nlohmann::json>
itemChunks(const std::string& key, const std::optional<std::string>& attachment, ReadAloud context);
// Searches the local cache first, then the library when it has too few results.
[[nodiscard]] Outcome<nlohmann::json> searchChunks(const nlohmann::json& args, ReadAloud context);
} // namespace paperbridge
