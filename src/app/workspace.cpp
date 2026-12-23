#include <cstdlib>
#include <map>
#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/research.hpp>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
struct Bundle {
    std::string title, text;
};
using Workspace = std::map<std::string, Bundle>;
constexpr Capability views[] = {{Source::Research, View::Metadata},
                                {Source::Research, View::Fulltext}};
constexpr Failure invalid{"invalid_workspace", "Re-export the research snapshot."};

Outcome<Workspace> loadWorkspace(std::stop_token stop) try {
    const char* path = std::getenv("PAPERBRIDGE_RESEARCH_SNAPSHOT");
    if (!path || !*path)
        return std::unexpected(Failure{
            "yams_not_ready", "Set PAPERBRIDGE_RESEARCH_SNAPSHOT to an offline workspace export."});
    if (stop.stop_requested())
        return std::unexpected(kCancelled);
    namespace fs = std::filesystem;
    if (!fs::path(path).is_absolute() || !fs::is_regular_file(fs::symlink_status(path)) ||
        fs::file_size(path) > 4194304)
        return std::unexpected(invalid);
    auto raw = loadFile(path);
    if (!raw)
        return std::unexpected(invalid);
    auto data = Json::parse(*raw, [&](int depth, Json::parse_event_t, Json&) {
        if (depth > 4 || stop.stop_requested())
            throw invalid;
        return true;
    });
    auto& rows = data.at("papers");
    if (data.at("version") != 1 || !rows.is_array() || rows.size() > 200)
        return std::unexpected(invalid);
    Workspace result;
    for (auto& row : rows) {
        auto hash = row.at("hash").get<std::string>();
        auto title = row.at("title").get<std::string>();
        auto text = row.at("text").get<std::string>();
        if (title.empty() || title.size() > 2048 || !planOpen({"research:" + hash, {}}, views) ||
            !result.try_emplace(hash, std::move(title), std::move(text)).second)
            return std::unexpected(invalid);
    }
    return result;
} catch (const Json::exception&) {
    return std::unexpected(invalid);
} catch (const std::filesystem::filesystem_error&) {
    return std::unexpected(invalid);
} catch (Failure error) {
    return std::unexpected(stop.stop_requested() ? kCancelled : error);
}
} // namespace

Outcome<Json> workspaceSearch(const SearchRequest& request) {
    if (request.expired())
        return std::unexpected(kTimeout);
    auto workspace = loadWorkspace(request.stop);
    if (!workspace)
        return std::unexpected(workspace.error());
    std::vector<CachedPaper> papers;
    const auto query = normalizedTitle(request.query);
    for (const auto& [hash, bundle] : *workspace) {
        if (request.stop.stop_requested())
            return std::unexpected(kCancelled);
        if (request.expired())
            return std::unexpected(kTimeout);
        papers.push_back({hash,
                          bundle.title,
                          {},
                          !bundle.text.empty(),
                          false,
                          hash,
                          normalizedTitle(bundle.text).contains(query)});
    }
    auto page = searchCache(request, std::move(papers), Source::Research);
    if (!page) {
        if (page.error() == SearchError::Cancelled)
            return std::unexpected(kCancelled);
        if (page.error() == SearchError::Timeout)
            return std::unexpected(kTimeout);
        return std::unexpected(Failure{"invalid_input", "Check the query and research window."});
    }
    Json hits = Json::array();
    for (const auto& hit : page->hits) {
        const auto& p = hit.paper;
        Json row = {{"source", "research"},
                    {"title", p.title},
                    {"hit_id", "research:" + p.id},
                    {"ids", {{"research_hash", p.id}}},
                    {"match", matchInfo(hit.kind, hit.kind == "tokens" ? 0.5 : hit.score)},
                    {"access",
                     {{"cached", p.fullText},
                      {"content_state", p.fullText ? "ready" : "stale"},
                      {"full_text", p.fullText},
                      {"pdf", false}}}};
        if (p.fullText)
            row["next"] = {"open_paper"};
        hits.push_back(std::move(row));
    }
    const auto next = request.offset + hits.size();
    Json result = {
        {"query", request.query},           {"offset", request.offset},
        {"limit", request.limit},           {"total_count", page->total},
        {"count_kind", "candidate_window"}, {"has_more", next < page->total},
        {"hits", std::move(hits)},          {"diagnostics", {{"sources_ok", {"research"}}}}};
    if (next < page->total)
        result["next_offset"] = next;
    return result;
}

Outcome<Json> openWorkspace(const OpenRequest& request) {
    auto plan = planOpen(request, views);
    if (!plan)
        return std::unexpected(
            Failure{"invalid_input", "Use a research hit_id and valid character budget."});
    auto workspace = loadWorkspace(request.stop);
    if (!workspace)
        return std::unexpected(workspace.error());
    auto it = workspace->find(plan->id);
    if (it == workspace->end())
        return std::unexpected(Failure{"not_found", "Search the current research snapshot again."});
    const auto& bundle = it->second;
    Json result = {{"resolved", {{"hit_id", request.hitId}, {"research_hash", plan->id}}}};
    if (request.view == View::Metadata || request.includeMetadata) {
        auto title = readPage(bundle.title, 0, plan->maxChars, request.stop);
        if (!title)
            return std::unexpected(request.stop.stop_requested() ? kCancelled : invalid);
        result["metadata"] = {{"title", title->content},
                              {"research_hash", plan->id},
                              {"full_text", !bundle.text.empty()}};
        if (request.view == View::Metadata)
            return result;
    }
    if (bundle.text.empty())
        return std::unexpected(Failure{
            "view_unavailable", "Re-index and export this research project before reading."});
    result["content_provenance"] = {{"origin", "research_fulltext"},
                                    {"retrieval", "yams_snapshot"}};
    return withTextPage(std::move(result), bundle.text, *plan, request, bundle.title);
}
} // namespace paperbridge
