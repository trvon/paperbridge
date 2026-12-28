#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3;
namespace paperbridge {
// Schemes: doi, arxiv, pmid, openalex and semantic_scholar.
struct WorkId {
    std::string scheme, value;
    bool operator==(const WorkId&) const = default;
};
// A paper as one service describes it.
struct GraphWork {
    std::vector<WorkId> ids; // The service's own ID first.
    std::string title, year, venue;
    std::vector<std::string> authors;
};
struct Citation {
    GraphWork work;
    std::vector<std::string> intents, contexts;
    std::optional<bool> influential;
    std::string raw; // Kept instead if the work has no ID.
};
// Which list: of what paper, in what direction, from what service.
struct ListName {
    WorkId subject;
    std::string direction, source;
};
// One reading of a list. A refresh, or an expired cursor, starts another.
struct Generation {
    std::int64_t work = 0, number = 0, started = 0;
    std::string startedAt, finishedAt{}, cursor{};
    std::optional<std::size_t> total{};
    std::size_t fetched = 0;
    bool complete = false, capped = false;
};
struct ListPage {
    std::vector<Citation> rows;
    std::string cursor;
    std::optional<std::size_t> total{};
    bool complete = false, capped = false;
};
struct Evidence {
    std::string source;
    std::vector<std::string> intents;
    std::optional<bool> influential;
};
struct Context {
    std::string source, text;
};
struct Neighbor {
    GraphWork work;
    bool asked = false; // Its service was asked to describe it.
    std::vector<std::vector<WorkId>> versions;
    std::vector<Evidence> evidence;
    std::vector<Context> contexts;
};
struct Neighbors {
    std::size_t count = 0; // Of the whole list, before offset and limit.
    std::vector<Neighbor> rows;
};
struct RequestRate {
    double perSecond, burst;
    std::int64_t daily;
};

// Citation lists on disk, in the file and format of Paperbridge 2.5. Several processes can use it.
// Each call is one transaction. Any failure throws a Failure.
class CitationGraph {
public:
    // Keeps nothing if the file cannot be used, and never changes a file of another version.
    explicit CitationGraph(const std::filesystem::path& file);
    [[nodiscard]] bool kept() const { return kept_; }

    // Counts one request. Returns the milliseconds to wait before asking again, 0 to go ahead, or
    // nothing if the day's requests are used up.
    [[nodiscard]] std::optional<std::int64_t> take(const std::string& source, RequestRate rate);
    // The service's own ID for a paper.
    [[nodiscard]] std::string sourceId(const WorkId& subject, const std::string& source);
    [[nodiscard]] std::optional<Generation> latest(const ListName& list);
    void describe(const GraphWork& work, const std::string& source);
    // These papers are unknown to their service.
    void markAsked(const std::vector<WorkId>& ids);
    [[nodiscard]] Generation start(const ListName& list, const GraphWork& subject);
    // Adds a page and moves the cursor. Does nothing and returns false if another process already
    // moved it, or started a newer generation.
    [[nodiscard]] bool add(const ListName& list, Generation& generation, const ListPage& page);
    // Distinct papers. With `fresh`, only those that this generation returned.
    [[nodiscard]] Neighbors read(const ListName& list, const Generation& generation,
                                 std::size_t offset, std::size_t limit, bool fresh = false);

private:
    std::unique_ptr<sqlite3, int (*)(sqlite3*)> db_;
    bool kept_ = false;
};
} // namespace paperbridge
