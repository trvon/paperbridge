#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <ranges>
#include <thread>
#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/research.hpp>
#include <paperbridge/app/yams.hpp>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
struct Bundle {
    std::string title, text;
    bool pdf = false;
};
using Workspace = std::map<std::string, Bundle>;
constexpr Capability views[] = {{Source::Research, View::Metadata},
                                {Source::Research, View::Fulltext}};
constexpr Failure invalid{"invalid_workspace", "Re-export the research snapshot."};

const char* snapshot() {
    const char* path = std::getenv("PAPERBRIDGE_RESEARCH_SNAPSHOT");
    return path && *path ? path : nullptr;
}

Outcome<Workspace> loadWorkspace(const char* path, std::stop_token stop) try {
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

using Deadline = std::chrono::steady_clock::time_point;

struct Fragment {
    std::string hash, path;
};

Outcome<std::vector<Fragment>> fragments(const Outcome<std::string>& output, const char* list) try {
    if (!output)
        return std::unexpected(output.error());
    const auto answer = Json::parse(*output);
    const auto& rows = answer.is_array() ? answer : answer.at(list);
    std::vector<Fragment> found;
    for (const auto& row : rows) {
        auto hash = row.value("hash", ""), path = row.value("path", "");
        std::ranges::replace(path, '\\', '/');
        if (hash.size() == 64 && hash.find_first_not_of("0123456789abcdef") == hash.npos)
            found.push_back({std::move(hash), std::move(path)});
    }
    return found;
} catch (const Json::exception&) {
    return std::unexpected(Failure{"yams_not_ready", "YAMS gave an answer of an unknown form."});
}

// Below a folder named research, a paper is a PDF or a folder paper-NAME. Returns what the
// fragments of one paper have in common, or nothing if the path is something else.
std::string paperOf(const std::string& path) {
    if (!path.contains("/research/"))
        return {};
    if (const auto at = path.find("/paper-"); at != path.npos)
        if (const auto end = path.find('/', at + 1); end != path.npos)
            return path.substr(0, end + 1);
    return path.ends_with(".pdf") ? path : std::string{};
}

constexpr std::string_view kOrder[] = {"main",         "abstract",   "introduction",
                                       "design",       "evaluation", "results",
                                       "related-work", "conclusion", "appendix"};

// Where a file belongs in the paper. The end of kOrder if it is not a known part.
std::size_t part(const std::string& path) {
    const std::filesystem::path name(path);
    const auto kind = name.extension();
    if (kind != ".tex" && kind != ".md" && kind != ".txt")
        return std::size(kOrder);
    return static_cast<std::size_t>(std::ranges::find(kOrder, name.stem().string()) -
                                    std::begin(kOrder));
}

// The best part comes first. Of copies, the one in the outer folder.
void arrange(std::vector<Fragment>& found) {
    std::ranges::stable_sort(found, {}, [](const Fragment& one) {
        return std::pair{part(one.path), std::ranges::count(one.path, '/')};
    });
}

std::string titleOf(const std::string& text, const std::string& path) {
    std::string title;
    if (const auto at = text.find("\\title{"); at != text.npos) {
        int depth = 1;
        for (auto i = at + 7; i < text.size() && depth && title.size() < 500; ++i) {
            const char c = text[i];
            depth += c == '{' ? 1 : c == '}' ? -1 : 0;
            if (c == '\\' && i + 1 < text.size() && text[i + 1] == '\\')
                ++i, title += ' ';
            else if (c != '{' && c != '}')
                title += c == '\n' ? ' ' : c;
        }
    } else if (!path.ends_with(".tex")) {
        // The first line of a PDF or a note is nearly always its title.
        for (const auto part :
             std::views::split(std::string_view(text), '\n') | std::views::take(20)) {
            std::string_view line(part);
            line.remove_prefix(std::min(line.find_first_not_of("# \t\r\f"), line.size()));
            line = line.substr(0, line.find_last_not_of(" \t\r") + 1);
            if (line.size() < 8 || line.starts_with("arXiv:"))
                continue;
            title = line;
            break;
        }
    }
    std::string clean;
    for (const char c : title)
        if (c != ' ' || (!clean.empty() && clean.back() != ' '))
            clean += c;
    if (clean.ends_with(' '))
        clean.pop_back();
    if (!clean.empty() && clean.size() < 500)
        return clean;
    // Without a title: the name of the folder or of the PDF.
    auto paper = paperOf(path);
    if (paper.ends_with('/'))
        paper.pop_back();
    const std::filesystem::path name(paper);
    auto shown = (name.extension() == ".pdf" ? name.stem() : name.filename()).string();
    std::ranges::replace(shown, '_', ' ');
    return shown;
}

Deadline yamsDeadline(Deadline deadline) {
    return std::min(deadline, std::chrono::steady_clock::now() + std::chrono::seconds(20));
}

// One entry for each paper that has a hit. Its ID is its best readable part.
Outcome<Workspace> searchYams(const SearchRequest& request) {
    const Yams yams{request.stop, yamsDeadline(request.deadline)};
    const auto limit = std::clamp(request.perSource * 2, 20uz, 100uz);
    auto rows = fragments(yams({"search", "--query=" + request.query, "--json", "--show-hash",
                                "--limit", std::to_string(limit), "--no-session"}),
                          "results");
    if (!rows)
        return std::unexpected(rows.error());
    std::map<std::string, std::vector<Fragment>> papers;
    for (auto& row : *rows)
        if (auto paper = paperOf(row.path); !paper.empty())
            papers[std::move(paper)].push_back(std::move(row));
    struct PaperTask {
        std::string name;
        std::vector<Fragment> found;
        std::string hash;
        std::string title;
        std::string text;
        bool pdf = false;
        std::optional<Failure> error;
    };
    std::vector<PaperTask> tasks;
    tasks.reserve(papers.size());
    for (auto& [name, found] : papers) {
        arrange(found);
        tasks.push_back({name, std::move(found), {}, {}, {}, false, std::nullopt});
    }

    const std::size_t workerCount =
        std::min<std::size_t>(tasks.size(), std::max<std::size_t>(1, std::min<std::size_t>(
                                                                         std::thread::hardware_concurrency(), 4)));
    std::atomic<std::size_t> cursor{0};
    std::atomic<bool> failed{false};
    auto worker = [&] {
        try {
            while (!failed.load(std::memory_order_relaxed)) {
                const auto idx = cursor.fetch_add(1, std::memory_order_relaxed);
                if (idx >= tasks.size())
                    break;
                auto& task = tasks[idx];
                const Yams workerYams{request.stop, yamsDeadline(request.deadline)};
                std::string text;
                const Fragment* best = &task.found.front();
                for (const auto& one : task.found | std::views::take(3)) {
                    auto read = workerYams.text(one.hash);
                    if (!read) {
                        task.error = read.error();
                        failed.store(true, std::memory_order_relaxed);
                        return;
                    }
                    if (read->empty())
                        continue;
                    text = std::move(*read), best = &one;
                    break;
                }
                task.hash = best->hash;
                task.title = titleOf(text, best->path);
                task.text = std::move(text);
                task.pdf = best->path.ends_with(".pdf");
            }
        } catch (...) {
            failed.store(true, std::memory_order_relaxed);
        }
    };
    if (workerCount <= 1) {
        worker();
    } else {
        std::vector<std::jthread> pool;
        pool.reserve(workerCount);
        for (std::size_t i = 0; i < workerCount; ++i)
            pool.emplace_back(worker);
    }

    Workspace result;
    for (auto& task : tasks) {
        if (task.error)
            return std::unexpected(*task.error);
        if (!task.hash.empty())
            result.try_emplace(std::move(task.hash), std::move(task.title), std::move(task.text),
                               task.pdf);
    }
    if (failed.load(std::memory_order_relaxed))
        return std::unexpected(Failure{"yams_not_ready", "YAMS workspace search failed."});
    return result;
}

Outcome<Bundle> openYams(const std::string& hash, const OpenRequest& request) {
    const Yams yams{request.stop, yamsDeadline(request.deadline)};
    auto found = fragments(yams({"search", "--query=" + hash, "--json", "--show-hash", "--limit",
                                 "1", "--no-session"}),
                           "results");
    if (!found)
        return std::unexpected(found.error());
    // Only papers. An ID must not open the user's other documents.
    if (found->empty() || found->front().hash != hash || paperOf(found->front().path).empty())
        return std::unexpected(Failure{"not_found", "YAMS has no such paper. Search again."});
    const auto path = found->front().path, paper = paperOf(path);
    Bundle bundle{{}, {}, path.ends_with(".pdf")};
    if (paper.ends_with('/')) {
        auto parts = fragments(yams({"list", "--name", paper + "*", "--format", "json",
                                     "--latest-per-name", "--no-snippets", "--limit", "1000"}),
                               "documents");
        if (!parts)
            return std::unexpected(parts.error());
        std::erase_if(*parts, [&](const Fragment& one) {
            return !one.path.starts_with(paper) || part(one.path) == std::size(kOrder);
        });
        arrange(*parts);
        const auto same =
            std::ranges::unique(*parts, {}, [](const Fragment& one) { return part(one.path); });
        parts->erase(same.begin(), same.end());
        if (!parts->empty())
            *found = std::move(*parts);
    }
    for (const auto& one : *found) {
        auto text = yams.text(one.hash);
        if (!text)
            return std::unexpected(text.error());
        if (text->empty())
            continue;
        if (bundle.title.empty() && (found->size() == 1 || part(one.path) == 0))
            bundle.title = titleOf(*text, one.path);
        // The start of a LaTeX file holds only settings.
        constexpr std::string_view body = "\\begin{document}";
        if (const auto at = text->find(body); found->size() > 1 && at != text->npos)
            text->erase(0, at + body.size());
        if (bundle.text.empty() && found->size() > 1 && !bundle.title.empty())
            bundle.text = "# " + bundle.title;
        bundle.text += (bundle.text.empty() ? "" : "\n\n") + *text;
        if (bundle.text.size() > 4 << 20)
            return std::unexpected(Failure{"response_too_large", "This paper is over 4 MiB."});
    }
    if (bundle.title.empty())
        bundle.title = titleOf({}, path);
    return bundle;
}
} // namespace

bool workspaceReady() {
    return snapshot() || Yams::installed();
}

Outcome<Json> workspaceSearch(const SearchRequest& request) {
    if (request.expired())
        return std::unexpected(kTimeout);
    const auto* file = snapshot();
    auto workspace = file ? loadWorkspace(file, request.stop) : searchYams(request);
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
                          !file || normalizedTitle(bundle.text).contains(query)});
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
                      {"pdf", workspace->at(p.id).pdf}}}};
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
    const auto* file = snapshot();
    Bundle bundle;
    if (file) {
        auto workspace = loadWorkspace(file, request.stop);
        if (!workspace)
            return std::unexpected(workspace.error());
        auto it = workspace->find(plan->id);
        if (it == workspace->end())
            return std::unexpected(
                Failure{"not_found", "Search the current research snapshot again."});
        bundle = std::move(it->second);
    } else {
        auto opened = openYams(plan->id, request);
        if (!opened)
            return std::unexpected(opened.error());
        bundle = std::move(*opened);
    }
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
        return std::unexpected(
            Failure{"view_unavailable",
                    "YAMS no longer has this text. Add the files again with yams add."});
    result["content_provenance"] = {{"origin", "research_fulltext"},
                                    {"retrieval", file ? "yams_snapshot" : "yams"}};
    return withTextPage(std::move(result), bundle.text, *plan, request, bundle.title);
}
} // namespace paperbridge
