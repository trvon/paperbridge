#pragma once
#include <nlohmann/json.hpp>
#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>
#include <stop_token>
#include <string>
#include <paperbridge/app/open.hpp>
#include <paperbridge/app/outcome.hpp>

namespace paperbridge {
// Owned by one serial execution worker. Raw pages are reprojected for each call.
struct LibrarySession {
    struct Page {
        std::string url;
        std::string version;
        std::string body;
    };
    std::deque<Page> pages;
    std::string endpoint, mode, credential;
    std::chrono::steady_clock::time_point resume{};
};
struct DocumentId;
struct LibraryBudget {
    LibrarySession& session;
    std::stop_token stop;
    std::chrono::steady_clock::time_point deadline;
    const OpenRequest* document = nullptr;
    const DocumentId* identity = nullptr;
};
[[nodiscard]] nlohmann::json backendInfo();
enum class LibraryRead { Items, Collections, Item, Fulltext, Pdf, Open };
[[nodiscard]] Outcome<nlohmann::json> readLibrary(LibraryRead operation, const nlohmann::json& args,
                                                  LibraryBudget budget);

struct KeyOwner {
    std::string userId;
    bool canWrite;
};
// Asks Zotero whose key this is.
[[nodiscard]] Outcome<KeyOwner> keyOwner(const std::string& base, const std::string& key,
                                         std::chrono::steady_clock::time_point deadline);

struct LibraryWrite {
    const char* method = nullptr;
    std::string path;
    nlohmann::json body;
    std::optional<std::uint64_t> version;
};
[[nodiscard]] bool libraryKey(std::string_view value);
[[nodiscard]] Outcome<void> checkWriteAccess();
// Sends one change and never repeats it. Failures after dispatch say whether it may have applied.
[[nodiscard]] Outcome<nlohmann::json> writeLibrary(const LibraryWrite& write, LibraryBudget budget);
} // namespace paperbridge
