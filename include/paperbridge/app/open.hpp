#pragma once

#include <chrono>
#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>

namespace paperbridge {

enum class Source { Paperseed, Research, Zotero, Arxiv };
enum class View { Metadata, Fulltext };
enum class OpenError {
    InvalidId,
    InvalidBudget,
    SourceUnavailable,
    ViewUnavailable,
    InvalidOffset,
    InvalidText,
    Cancelled
};

template <typename T> using Result = std::expected<T, OpenError>;

struct ParsedPaper; // In grobid.hpp.

// Request views expire when planning returns. The resulting plan owns its ID.
struct OpenRequest {
    std::string_view hitId;
    std::string_view paperId;
    View view = View::Metadata;
    std::size_t maxChars = 8000;
    std::size_t offset = 0;
    std::stop_token stop{};
    bool includeMetadata = false;
    bool clampPastEnd = false;
    bool structure = false;
    bool completeStructure = false; // Ignores maxChars.
    std::string_view selector{};
    bool toc = false;
    bool chunks = false;
    bool wholeChunks = false; // Chunk the complete text, not the returned page.
    bool retainText = true;
    std::optional<unsigned> chapter{};
    std::size_t chunkChars = 1200;
    // What GROBID read, or why it could not. The caller owns both.
    const ParsedPaper* parsed = nullptr;
    const char* parserProblem = nullptr;
    std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(6);
};

struct Capability {
    Source source;
    View view;
};

struct OpenPlan {
    Source source;
    std::string id;
    View view;
    std::size_t maxChars;
    std::size_t offset;
};

struct TextPage {
    std::string content;
    std::size_t returnedChars;
    std::size_t totalChars;
    std::optional<std::size_t> nextOffset;
};

[[nodiscard]] Result<OpenPlan> planOpen(OpenRequest request, std::span<const Capability> available);
[[nodiscard]] Result<TextPage> readPage(std::string_view text, std::size_t offset,
                                        std::size_t maxChars, std::stop_token stop);
[[nodiscard]] Result<TextPage> readPage(std::string_view text, const OpenPlan& plan,
                                        std::stop_token stop = {});

} // namespace paperbridge
