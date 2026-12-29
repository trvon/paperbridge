#include <nlohmann/json.hpp>
#include "mcp.hpp"
#include "console.hpp"
#include "schemas.hpp"
#include "skill.hpp"
#include <paperbridge/app/access.hpp>
#include <paperbridge/app/document.hpp>
#include <paperbridge/app/fetch.hpp>
#include <paperbridge/app/grobid.hpp>
#include <paperbridge/app/identity.hpp>
#include <paperbridge/app/library.hpp>
#include <paperbridge/app/mirror.hpp>
#include <paperbridge/app/providers.hpp>
#include <paperbridge/app/readaloud.hpp>
#include <paperbridge/app/research.hpp>
#include <paperbridge/app/vox.hpp>
#include <paperbridge/app/writes.hpp>

#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
constexpr auto protocol = "2025-06-18";
constexpr std::size_t maxFrame = 1024 * 1024;
constexpr std::size_t maxDocument = 64 * 1024;
enum class Phase { Fresh, Initializing, Ready };

Json integer(int low, int high, int initial) {
    return {{"type", "integer"}, {"minimum", low}, {"maximum", high}, {"default", initial}};
}

struct Context {
    LibrarySession& library;
    const LocalPolicy& policy;
    std::stop_token stop;
    SearchRequest::Clock::time_point submitted;
    std::vector<Json>* found = nullptr; // Results to store after the answer.

    [[nodiscard]] SearchRequest::Clock::time_point deadline(const Json& args,
                                                            int fallback = 6000) const {
        return submitted + std::chrono::milliseconds(args.value("timeout_ms", fallback));
    }
};
// Milliseconds to read a paper. GROBID needs longer, and longer still to start.
int readingTime(bool structure) {
    const auto grobid = structure ? resolveGrobidPolicy() : GrobidPolicy{};
    if (!grobid.on())
        return 6000;
    const auto start = grobid.url.empty() ? std::chrono::seconds(600) : std::chrono::seconds(0);
    return static_cast<int>(
        std::chrono::milliseconds(start + grobid.timeout + std::chrono::seconds(20)).count());
}
using Handler = Outcome<Json>(const Context&, const Json&);
struct Tool {
    Json descriptor;
    Handler* run;
};
using Registry = std::vector<Tool>;
Handler searchPapers, openPaper, prepareVox, prepareItem, prepareSearch;

enum class DocumentTool { Query, Tree, Skill };

bool cachedKey(const std::string& key) {
    return key.size() == 12 && key.find_first_not_of("0123456789abcdef") == key.npos;
}

template <DocumentTool tool> Outcome<Json> documentCall(const Context& context, const Json& args) {
    const auto& key = args.at("item_key").get_ref<const std::string&>();
    const bool cached = cachedKey(key);
    if (cached && args.contains("attachment_key"))
        return std::unexpected(
            Failure{"invalid_input", "Cached IDs do not take a Zotero attachment."});
    OpenRequest request{};
    if (cached)
        request.paperId = key;
    request.view = View::Fulltext;
    request.maxChars = 32000;
    request.retainText = false;
    request.structure = true;
    request.completeStructure = true;
    request.stop = context.stop;
    request.deadline = context.deadline(args, readingTime(!cached));
    if constexpr (tool == DocumentTool::Query) {
        request.selector = args.at("selector").get_ref<const std::string&>();
        if (auto parsed = parseSelector(request.selector); !parsed)
            return std::unexpected(parsed.error());
    }
    if (SearchRequest::Clock::now() >= request.deadline)
        return std::unexpected(kTimeout);
    auto result = cached ? openLocal(context.policy, request)
                         : readLibrary(LibraryRead::Open, args,
                                       {context.library, context.stop, request.deadline, &request});
    if (!result)
        return std::unexpected(result.error());
    if (context.stop.stop_requested())
        return std::unexpected(kCancelled);
    if (SearchRequest::Clock::now() >= request.deadline)
        return std::unexpected(kTimeout);
    auto& value = result->at("structure");
    if constexpr (tool == DocumentTool::Query)
        return Json{{"value", std::move(value)}};
    if constexpr (tool == DocumentTool::Skill)
        return skillScaffold(value, context.stop);
    return std::move(value);
}

template <LibraryRead operation> Outcome<Json> libraryCall(const Context& ctx, const Json& args) {
    return readLibrary(operation, args, {ctx.library, ctx.stop, ctx.deadline(args)});
}

template <WriteTool tool> Outcome<Json> writeCall(const Context& ctx, const Json& args) {
    return changeLibrary(tool, args, {ctx.library, ctx.stop, ctx.deadline(args)});
}

Outcome<Json> validate(const Context& ctx, const Json& args) {
    return validateItem(args, {ctx.stop, ctx.deadline(args)});
}

constexpr std::pair<Handler*, WriteTool> writers[] = {
    {writeCall<WriteTool::CreateItem>, WriteTool::CreateItem},
    {writeCall<WriteTool::UpdateItem>, WriteTool::UpdateItem},
    {writeCall<WriteTool::DeleteItem>, WriteTool::DeleteItem},
    {writeCall<WriteTool::CreateCollection>, WriteTool::CreateCollection},
    {writeCall<WriteTool::UpdateCollection>, WriteTool::UpdateCollection},
    {writeCall<WriteTool::DeleteCollection>, WriteTool::DeleteCollection}};

Registry tools(bool allowRemote, McpProfile profile) {
    const std::string library = " Requires a configured Zotero library.";
    const std::string providers =
        " Contacts external services unless allow_providers is false in config.toml.";
    Registry registry;
    // Rust has no per-call time budget. Declare the extension rather than accept it silently.
    auto reader = [](const char* name) {
        auto spec = schema::tool(name);
        spec["annotations"]["readOnlyHint"] = true;
        if (auto& fields = spec["inputSchema"]["properties"]; !fields.contains("timeout_ms"))
            fields["timeout_ms"] = integer(1, 60000, 6000);
        return spec;
    };
    auto add = [&](Json spec, Handler* run, const std::string& note = {}) {
        auto& text = spec.at("description").get_ref<std::string&>();
        text += note;
        registry.push_back({std::move(spec), run});
    };
    // Replace contract text that promises views or fallbacks this server lacks.
    auto describe = [&](const char* name, const char* text, Handler* run) {
        auto spec = reader(name);
        spec["description"] = text;
        registry.push_back({std::move(spec), run});
    };
    describe(
        "search_papers",
        "Search the Paperseed cache, the research snapshot and external paper sources. "
        "External sources are used unless allow_providers is false in config.toml; research "
        "reads papers being written from the YAMS store and needs yams on PATH. Diagnostics "
        "name every source left out. Returns "
        "compact hits; use detail=full for abstracts. Page with limit and offset. "
        "timeout_ms covers the whole search. With paperseed_auto_download on, open-access PDFs of "
        "the results are stored afterwards.",
        searchPapers);
    if (allowRemote) {
        auto& spec = registry.front().descriptor;
        spec["description"].get_ref<std::string&>() +=
            " Name grimmory in sources to include it; its searches have no total_count.";
        spec["inputSchema"]["$defs"]["PaperSource"]["oneOf"].push_back({{"const", "grimmory"}});
        spec["outputSchema"]["$defs"]["PaperSource"]["oneOf"].push_back({{"const", "grimmory"}});
        spec["outputSchema"]["properties"]["total_count"]["type"] = {"integer", "null"};
    }
    add(reader("open_paper"), openPaper,
        " Continue with next_offset. Contacts external services unless allow_providers is false in "
        "config.toml. Zotero keys require a configured Zotero library.");
    add(schema::tool("backend_info"),
        [](const Context&, const Json&) -> Outcome<Json> { return backendInfo(); });
    add(
        reader("resolve_doi"),
        [](const Context& ctx, const Json& args) {
            return resolveDoi(args.at("doi").get_ref<const std::string&>(),
                              {ctx.stop, ctx.deadline(args)});
        },
        providers);
    add(reader("search_items"), libraryCall<LibraryRead::Items>, library);
    describe("query_paper",
             "Select a field such as sections[0].text or metadata.title by cached paper "
             "ID or Zotero key. Use open_paper for paging. Has references[0].title and "
             "figures[0].caption only for Zotero papers read by a configured GROBID.",
             documentCall<DocumentTool::Query>);
    if (profile == McpProfile::Full) {
        describe("get_paper_structure",
                 "Read a paper tree by cached ID or Zotero key. Use open_paper for bounded "
                 "outlines. source.kind grobid has references, figures and heading levels; "
                 "every other kind is split from text by known headings.",
                 documentCall<DocumentTool::Tree>);
        describe("prepare_paper_for_skill",
                 "Return a draft Markdown scaffold from untrusted paper text. Review "
                 "before use. Does not save or install skills.",
                 documentCall<DocumentTool::Skill>);
        add(reader("list_collections"), libraryCall<LibraryRead::Collections>, library);
        add(reader("get_item"), libraryCall<LibraryRead::Item>, library);
        describe("get_item_fulltext",
                 "Read indexed attachment text. Pass next_offset unchanged as a UTF-8 byte offset. "
                 "Requires a configured Zotero library.",
                 libraryCall<LibraryRead::Fulltext>);
        describe("get_pdf_text",
                 "Read indexed attachment text first. Missing text can fall back to the library "
                 "PDF. Requires a configured Zotero library.",
                 libraryCall<LibraryRead::Pdf>);
        describe(
            "get_citations",
            "References (direction=refs), citing works (cited_by) or related works (related) "
            "of a paper by hit_id, DOI or arXiv ID. Lists come from OpenAlex, or else Semantic "
            "Scholar, and are stored on this computer. A call sends a limited number of "
            "requests: continue with next_offset, or repeat the call. refresh=true reads a "
            "stored list again. include=[\"contexts\"] needs a Semantic Scholar key and uses "
            "its list order. Needs allow_providers, which is on by default.",
            [](const Context& ctx, const Json& args) {
                return citations(ctx.policy, args, {ctx.stop, ctx.deadline(args, 8000)});
            });
        auto access = schema::tool("resolve_source_access");
        access["description"] =
            "Route a DOI or source URL through the configured OpenURL resolver or EZproxy/"
            "OpenAthens gateway. Provide exactly one of doi or url. For a DOI, asks the resolver "
            "which providers offer the text; mode fallback first takes an open-access PDF from "
            "Unpaywall. Open selected_url only in the user's browser, and only if "
            "browser_open_allowed.";
        add(std::move(access), [](const Context& ctx, const Json& args) {
            return checkedAccess(args, {ctx.stop, ctx.deadline(args, 10000)});
        });
        auto fetch = schema::tool("fetch_paper");
        fetch["inputSchema"]["properties"]["timeout_ms"] = integer(1, 300000, 120000);
        add(
            std::move(fetch),
            [](const Context& ctx, const Json& args) {
                return fetchPaper(ctx.policy, args, {ctx.stop, ctx.deadline(args, 120000)});
            },
            " Requires allow_browser = true in config.toml, except for a paper that the corpus "
            "already has. Replaces older corpus copies "
            "with the same DOI.");
        add(reader("prepare_vox_text"), prepareVox,
            " Attachment keys require a configured Zotero library.");
        add(reader("prepare_item_for_vox"), prepareItem,
            " Also accepts a cached Paperseed ID. Zotero keys require a configured Zotero "
            "library.");
        describe("prepare_search_result_for_vox",
                 "Search the Paperseed cache, then Zotero if a library is configured, pick "
                 "one result by index, and return Vox-ready chunks. Does not search external "
                 "sources. Filters apply to Zotero. Prefer open_paper for plain text.",
                 prepareSearch);
        describe(
            "validate_item",
            "Check a Zotero item payload without saving it. online=true also compares the DOI "
            "with Crossref and needs allow_providers, which is on by default. Zotero can still "
            "reject an unknown item_type or field.",
            validate);
        constexpr const char* names[] = {"create_item",       "update_item",
                                         "delete_item",       "create_collection",
                                         "update_collection", "delete_collection"};
        for (auto [run, tool] : writers) {
            auto spec = schema::tool(names[static_cast<int>(tool)]);
            spec["inputSchema"]["properties"]["timeout_ms"] = integer(1, 60000, 6000);
            const bool create =
                tool == WriteTool::CreateItem || tool == WriteTool::CreateCollection;
            add(std::move(spec), run,
                std::string(create ? "." : ". version is required.") +
                    " Requires backend_mode cloud or hybrid and allow_writes = true in "
                    "config.toml. Never "
                    "repeated automatically: after "
                    "write_unknown, read the library first.");
        }
    }
    return registry;
}

Json recoveryAction() {
    return Json::array({Json{{"tool", "backend_info"}, {"arguments", Json::object()}}});
}

Json failure(Failure error) {
    const std::string_view code = error.code;
    return {{"error", error.code},
            {"reason", error.reason},
            {"retryable",
             code == "timeout" || code == "rate_limited" || code == "provider_unavailable"},
            {"try", Json::array({"paperbridge status"})},
            {"recovery", recoveryAction()}};
}

Json result(const Json& id, Json value) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(value)}};
}

Json error(const Json& id, int code, const char* reason) {
    Json body = {{"code", code}, {"message", reason}};
    if (code == -32602)
        body["data"] = {{"error", "invalid_input"}, {"reason", reason}, {"retryable", false}};
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", std::move(body)}};
}

Json parameterError(const Json& id, const std::string& reason) {
    auto reply = error(id, -32602, reason.c_str());
    auto& data = reply["error"]["data"];
    // Reading arguments share the open and query help. Everything else has the general help.
    const bool reading = std::ranges::any_of(
        std::initializer_list<const char*>{"open_paper", "selector", "fulltext"},
        [&](const char* topic) { return reason.contains(topic); });
    data["try"] =
        reason.starts_with("citation ")
            ? Json::array({"paperbridge papers refs --help", "paperbridge papers search --help"})
        : reading
            ? Json::array({"paperbridge papers open --help", "paperbridge papers query --help"})
            : Json::array({"paperbridge --help"});
    data["recovery"] = recoveryAction();
    return reply;
}

// Report short view names only. Don't interpolate arbitrary payloads into diagnostics.
std::string viewName(const Json& value) {
    const auto& name = value.get_ref<const std::string&>();
    if (name.size() > 48 ||
        name.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_- ") != name.npos)
        return "<redacted>";
    return name;
}

Json viewError(const Json& id, const Json& value, const Json& choices) {
    const std::string prefix = "failed to deserialize parameters: ";
    if (value.is_string())
        return parameterError(id, prefix + "invalid type: string " + Json(viewName(value)).dump() +
                                      ", expected a sequence");
    if (value.is_array()) {
        for (const auto& entry : value) {
            if (entry.is_number_integer())
                return parameterError(id, prefix + "invalid type: integer `" + entry.dump() +
                                              "`, expected string or map");
            if (!entry.is_string())
                break;
            if (std::ranges::find(choices, entry) != choices.end())
                continue;
            std::string reason =
                prefix + "unknown variant `" + viewName(entry) + "`, expected one of ";
            for (const auto& choice : choices) {
                if (&choice != &choices.front())
                    reason += ", ";
                reason += "`" + choice.get_ref<const std::string&>() + "`";
            }
            return parameterError(id, reason);
        }
    }
    return parameterError(id, "Use an array of supported views in want. Check tools/list.");
}

ReadAloud readAloud(const Context& ctx, const Json& args) {
    return {ctx.library, ctx.policy, ctx.stop, ctx.deadline(args),
            args.value("max_chars_per_chunk", 1200uz)};
}

Outcome<Json> prepareVox(const Context& ctx, const Json& args) {
    const auto context = readAloud(ctx, args);
    Outcome<Json> result;
    if (args.contains("text")) {
        auto chunks =
            voxChunks(args.at("text").get_ref<const std::string&>(), context.chunkChars, ctx.stop);
        if (!chunks)
            return std::unexpected(chunks.error());
        result = Json{{"source", "manual-text"},
                      {"chunk_count", chunks->size()},
                      {"chunks", std::move(*chunks)}};
    } else if (args.contains("attachment_key"))
        result = attachmentChunks(args.at("attachment_key").get<std::string>(), context);
    else
        return std::unexpected(
            Failure{"invalid_input", "Provide either 'text' or 'attachment_key'"});
    if (result && args.contains("source_label"))
        result->at("source") = args.at("source_label");
    return result;
}

Outcome<Json> prepareItem(const Context& ctx, const Json& args) {
    std::optional<std::string> attachment;
    if (args.contains("attachment_key"))
        attachment = args.at("attachment_key").get<std::string>();
    return itemChunks(args.at("item_key").get<std::string>(), attachment, readAloud(ctx, args));
}

Outcome<Json> prepareSearch(const Context& ctx, const Json& args) {
    return searchChunks(args, readAloud(ctx, args));
}

// Choose sources from the cache mode and the optional source list.
Federation selectSources(const Json& args, Json& page) {
    const auto cache = args.value("cache", "auto");
    const bool all = !args.contains("sources");
    const auto names = args.value("sources", Json::array());
    auto named = [&](const char* name) { return std::ranges::find(names, name) != names.end(); };
    const bool only = cache == "only";
    Federation selected;
    selected.detail = {args.value("detail", "compact") == "full",
                       args.value("abstract_max_chars", 280uz)};
    selected.paperseed =
        cache != "off" && (all || only || cache == "include" || named("paperseed"));
    selected.research = all || named("research");
    selected.grimmory = !only && named("grimmory");
    if (!only) {
        // Naming a provider without permission is an error. Defaults leave it out.
        const bool allowed = checkProviderAccess(Provider::Crossref).has_value();
        for (const auto& provider : providerAdapters())
            if (all ? allowed : named(provider.name))
                selected.external.push_back(provider.source);
        if (all && !allowed)
            noteSource(page, "sources_skipped", "external", "provider_disabled");
    }
    if (selected.research && !workspaceReady() &&
        (selected.paperseed || selected.grimmory || !selected.external.empty())) {
        selected.research = false;
        noteSource(page, "sources_skipped", "research", "yams_not_ready");
    }
    return selected;
}

Outcome<Json> searchSources(const Context& context, const SearchRequest& request,
                            const Federation& selected) {
    const auto count = selected.paperseed + selected.research + selected.grimmory;
    if (!count && selected.external.empty())
        return Json{{"query", request.query},
                    {"offset", request.offset},
                    {"limit", request.limit},
                    {"hits", Json::array()},
                    {"total_count", 0},
                    {"has_more", false},
                    {"count_kind", "candidate_window"},
                    {"diagnostics", Json::object()}};
    if (!count)
        return externalSearch(request, selected.external, selected.detail);
    if (count > 1 || !selected.external.empty())
        return federatedSearch(context.policy, request, Snapshots::Disabled, selected);
    if (selected.research)
        return workspaceSearch(request);
    if (selected.grimmory)
        return catalogSearch(request, Snapshots::Disabled);
    return localSearch(context.policy, request, selected.detail);
}

Outcome<Json> searchPapers(const Context& context, const Json& args) {
    if (!args.contains("query") && !args.contains("q"))
        return std::unexpected(Failure{"invalid_input", "query (or q) is required"});
    auto query = args.at(args.contains("query") ? "query" : "q").get<std::string>();
    const auto first = query.find_first_not_of(" \t\r\n");
    if (first == query.npos)
        return std::unexpected(Failure{"invalid_input", "query must not be empty"});
    query = query.substr(first, query.find_last_not_of(" \t\r\n") - first + 1);
    if (query.size() > 2048)
        return std::unexpected(Failure{"invalid_input", "query must be at most 2048 UTF-8 bytes."});
    SearchRequest request{std::move(query), args.value("limit", 10uz), args.value("offset", 0uz),
                          args.value("limit_per_source", 10uz)};
    request.stop = context.stop;
    request.deadline = context.deadline(args, 8000);
    Json notes = {{"diagnostics", Json::object()}};
    const auto selected = selectSources(args, notes);
    auto page = searchSources(context, request, selected);
    if (!page)
        return page;
    if (!selected.paperseed && !selected.external.empty() && args.value("cache", "auto") != "off")
        if (auto marked = annotateCached(context.policy, *page, request, selected.detail); !marked)
            return std::unexpected(marked.error());
    for (const auto& [list, entries] : notes.at("diagnostics").items())
        for (const auto& entry : entries)
            (*page)["diagnostics"][list].push_back(entry);
    if (context.found && mirrors())
        *context.found = mirrorable(*page);
    finishPage(*page, selected.detail);
    return page;
}
Outcome<Json> openPaper(const Context& context, const Json& args) {
    constexpr Failure noIdentifier{
        "invalid_input", "open_paper requires hit_id, doi, arxiv_id, isbn, item_key, paper_id, "
                         "attachment_key, or url."};
    const bool library = args.contains("item_key") || args.contains("attachment_key");
    int supplied = args.contains("hit_id") + args.contains("paper_id") + library;
    const char* identifier = nullptr;
    for (auto field : {"doi", "arxiv_id", "isbn", "url"})
        if (args.contains(field)) {
            ++supplied;
            identifier = field;
        }
    for (auto field :
         {"hit_id", "doi", "arxiv_id", "isbn", "item_key", "paper_id", "attachment_key", "url"})
        if (args.contains(field) && args.at(field) == "")
            return std::unexpected(
                Failure{"invalid_input", "Identifiers must not be empty. Try open_paper { hit_id } "
                                         "using a search result."});
    if (supplied == 0)
        return std::unexpected(noIdentifier);
    if (supplied != 1)
        return std::unexpected(Failure{"invalid_input",
                                       "Provide exactly one target identifier, or item_key plus "
                                       "attachment_key to override its attachment."});
    auto hit = args.value("hit_id", std::string{});
    auto paper = args.value("paper_id", std::string{});
    const auto views = args.value("want", Json::array());
    auto wants = [&](const char* name) { return std::ranges::find(views, name) != views.end(); };
    bool retain = wants("fulltext") || wants("chapter");
    if (wants("chapter") && !args.contains("chapter"))
        return std::unexpected(Failure{
            "invalid_input", "want: [\"chapter\"] requires specifying which chapter to read (e.g. "
                             "chapter: 1). Use want: [\"toc\"] to view available chapters."});
    if (args.contains("chapter") && !retain && !wants("chunks"))
        return std::unexpected(
            Failure{"invalid_input", "chapter was specified, but want did not include \"chapter\", "
                                     "\"fulltext\", or \"chunks\"."});
    if (args.contains("selector") && !wants("structure"))
        return std::unexpected(
            Failure{"invalid_input", "selector requires want: [\"structure\"]."});
    const auto view = retain || wants("chunks") || wants("toc") || wants("structure")
                          ? View::Fulltext
                          : View::Metadata;
    OpenRequest request{hit, paper, view, args.value("max_chars", 8000uz),
                        args.value("offset", 0uz)};
    request.stop = context.stop;
    request.deadline = context.deadline(args, readingTime(wants("structure")));
    request.includeMetadata = wants("metadata");
    request.toc = wants("toc");
    request.structure = wants("structure");
    if (args.contains("selector"))
        request.selector = args.at("selector").get_ref<const std::string&>();
    request.chunks = wants("chunks");
    request.retainText = retain;
    request.chunkChars = args.value("max_chars_per_chunk", 1200uz);
    if (args.contains("chapter"))
        request.chapter = args.at("chapter").get<unsigned>();
    request.clampPastEnd = true;
    if (library)
        return readLibrary(LibraryRead::Open, args,
                           {context.library, context.stop, request.deadline, &request});
    if (hit.starts_with("zotero:")) {
        auto output = readLibrary(LibraryRead::Open, {{"item_key", hit.substr(7)}},
                                  {context.library, context.stop, request.deadline, &request});
        if (output)
            output->at("resolved")["hit_id"] = hit;
        return output;
    }
    if (identifier || (!hit.empty() && !hit.starts_with("paperseed:") &&
                       !hit.starts_with("research:") && !hit.starts_with("grimmory:"))) {
        const auto split = hit.find(':');
        constexpr std::string_view known[] = {"doi", "arxiv", "isbn", "url", "pmid"};
        if (!identifier &&
            (split == hit.npos ||
             std::ranges::find(known, std::string_view(hit).substr(0, split)) == std::end(known)))
            return std::unexpected(noIdentifier);
        const auto value = std::string_view(hit);
        auto id = identifier
                      ? documentId(identifier, args.at(identifier).get_ref<const std::string&>())
                      : documentId(value.substr(0, split), value.substr(split + 1));
        if (!id)
            return std::unexpected(id.error());
        return openIdentified(context.policy, *id, request, context.library);
    }
    if (hit.starts_with("research:"))
        return openWorkspace(request);
    return hit.starts_with("grimmory:") ? openSnapshot(request)
                                        : openLocal(context.policy, request);
}

Json call(LibrarySession& library, const LocalPolicy& policy, const Registry& list, const Json& id,
          const Json& params, std::stop_token stop, SearchRequest::Clock::time_point submitted,
          std::vector<Json>& found) {
    auto it = std::ranges::find_if(list, [&](const Tool& tool) {
        return params.contains("name") && tool.descriptor.at("name") == params.at("name");
    });
    if (it == list.end())
        return parameterError(id, "tool not found");
    auto args = params.value("arguments", Json::object());
    if (it->run == searchPapers && args.contains("sources") && args.at("sources").is_array()) {
        for (auto& source : args.at("sources")) {
            if (!source.is_string())
                continue;
            if (auto name = console::sourceName(source.get_ref<const std::string&>());
                !name.empty())
                source = std::move(name);
        }
    }
    const auto& schema = it->descriptor.at("inputSchema");
    const auto properties = schema.find("properties");
    if (!args.is_object())
        return parameterError(id, "Expected object arguments.");
    if (schema.contains("required")) {
        for (const auto& key : schema.at("required")) {
            const auto& name = key.get_ref<const std::string&>();
            if (!args.contains(name))
                return parameterError(id, "failed to deserialize parameters: missing field `" +
                                              name + "`");
        }
    }
    for (const auto& [key, value] : args.items()) {
        if (properties == schema.end() || !properties->contains(key)) {
            if (schema.value("additionalProperties", true))
                continue;
            return parameterError(id, "Invalid tool arguments. Check tools/list.");
        }
        if (it->run == searchPapers && value.is_number_unsigned()) {
            if (key == "limit" && (value < 1 || value > 50))
                return parameterError(id, "limit must be between 1 and 50.");
            if (key == "limit_per_source" && (value < 1 || value > 200))
                return parameterError(id, "limit_per_source must be between 1 and 200.");
        }
        if (value.is_number_unsigned() && (value < 1 || value > 32000)) {
            const bool open = it->run == openPaper;
            if (key == "max_chars")
                return parameterError(id,
                                      std::string("max_chars must be between 1 and 32000") +
                                          (open ? "; omit it to use the default of 8000." : "."));
            if (key == "max_chars_per_chunk" && open)
                return parameterError(id, "max_chars_per_chunk must be between 1 and 32000.");
        }
        if (!schema::accepts(value, properties->at(key), schema)) {
            if (it->run == openPaper && key == "want")
                return viewError(id, value, schema.at("$defs").at("OpenWant").at("enum"));
            // Write tools wrap their fields. Name the first one missing, as at the top level.
            if (const auto& spec = properties->at(key);
                value.is_object() && spec.contains("$ref")) {
                const Json::json_pointer target(spec.at("$ref").get<std::string>().substr(1));
                for (const auto& field : schema.at(target).value("required", Json::array()))
                    if (!value.contains(field.get_ref<const std::string&>()))
                        return parameterError(id,
                                              "failed to deserialize parameters: missing field `" +
                                                  field.get<std::string>() + "`");
            }
            return parameterError(id, "Invalid tool arguments. Check tools/list.");
        }
    }
    // Validation admits null only for optional arguments. Treat it as absent.
    for (auto arg = args.begin(); arg != args.end();)
        arg = arg->is_null() ? args.erase(arg) : std::next(arg);
    auto output = it->run({library, policy, stop, submitted, &found}, args);
    if (!output && it->run == openPaper) {
        const std::string_view code = output.error().code;
        if (code == "chapter_not_found")
            return parameterError(id, "Chapter " + args.at("chapter").dump() +
                                          " was not found in the content body. Use want: "
                                          "[\"fulltext\"] or [\"structure\"] to read or search the "
                                          "document text directly.");
        if (code == "not_found" &&
            (args.contains("paper_id") ||
             args.value("hit_id", std::string{}).starts_with("paperseed:"))) {
            const auto key = args.contains("paper_id")
                                 ? args.at("paper_id").get<std::string>()
                                 : args.at("hit_id").get<std::string>().substr(
                                       std::string_view("paperseed:").size());
            return parameterError(
                id, "Cached paper '" + key +
                        "' is missing or unreadable. Try search_papers { query, cache: "
                        "\"only\" } and open a returned paperseed hit_id.");
        }
    }
    if (const auto* writer =
            std::ranges::find(writers, it->run, &std::pair<Handler*, WriteTool>::first);
        !output && writer != std::end(writers)) {
        const std::string_view code = output.error().code;
        if (code == "invalid_change")
            return parameterError(id, changeProblems(writer->second, args));
        if (code == "read_only_backend")
            return parameterError(id, "'" + it->descriptor.at("name").get<std::string>() +
                                          "' is not available for the active local backend. Switch "
                                          "to a cloud Zotero Web API configuration to use write "
                                          "operations.");
    }
    if (!output && std::string_view(output.error().code) == "invalid_input")
        return parameterError(id, output.error().reason);
    // Only advertise operations available in the negotiated profile.
    if (output && it->run == searchPapers && output->contains("hits") &&
        std::ranges::any_of(
            list, [](const Tool& tool) { return tool.run == documentCall<DocumentTool::Tree>; })) {
        for (auto& hit : output->at("hits"))
            if (hit.at("source") == "paperseed")
                hit["next"].push_back("get_paper_structure");
    }
    auto data = output ? std::move(*output) : failure(output.error());
    auto text = data.dump();
    const bool document = it->run == documentCall<DocumentTool::Query> ||
                          it->run == documentCall<DocumentTool::Tree> ||
                          it->run == documentCall<DocumentTool::Skill>;
    if (document && text.size() > maxDocument) {
        data = failure({"response_too_large", "The answer is over 64 KiB. Read it in pages."});
        const auto& key = args.at("item_key").get_ref<const std::string&>();
        Json page = {{cachedKey(key) ? "paper_id" : "item_key", key},
                     {"want", Json::array({"structure"})},
                     {"max_chars", 1000}};
        for (const auto* name : {"attachment_key", "selector"})
            if (args.contains(name))
                page[name] = args.at(name);
        data["try"] = Json::array({"paperbridge papers open --help"});
        data["recovery"] = Json::array({{{"tool", "open_paper"}, {"arguments", std::move(page)}}});
        text = data.dump();
    }
    if (text.size() > maxFrame) {
        data = failure({"response_too_large", "Reduce limit or max_chars and retry."});
        text = data.dump();
    }
    return result(id,
                  {{"isError", !output || data.contains("error")},
                   {"structuredContent", data},
                   {"content", Json::array({Json{{"type", "text"}, {"text", std::move(text)}}})}});
}

bool publish(const std::string& line) {
    static std::mutex output;
    std::lock_guard guard(output);
    std::cout << line << '\n' << std::flush;
    return static_cast<bool>(std::cout);
}

// Reader owns protocol state. The worker holds one generation by shared ownership;
// cancellation removes that generation, never a later reuse of the same wire ID.
class Calls {
    struct Job {
        Json id;
        std::string key;
        Json params;
        std::stop_source stop;
        Job(const Json& wireId, Json input)
            : id(wireId), key(id.dump()), params(std::move(input)) {}
        SearchRequest::Clock::time_point submitted = SearchRequest::Clock::now();
    };

    const LocalPolicy& policy;
    const Registry& list;
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<std::shared_ptr<Job>> pending;
    bool closing = false;
    Mirror* mirror = nullptr;
    std::jthread worker;

    void run() {
        LibrarySession library;
        std::unique_lock lock(mutex);
        for (;;) {
            changed.wait(lock, [&] { return closing || !pending.empty(); });
            if (pending.empty())
                return;
            auto job = pending.front();
            lock.unlock();
            std::string line;
            std::vector<Json> found;
            try {
                line = call(library, policy, list, job->id, job->params, job->stop.get_token(),
                            job->submitted, found)
                           .dump();
            } catch (const std::exception&) {
                library.pages.clear();
                line = error(job->id, -32603, "Internal error").dump();
            }
            lock.lock();
            if (job->stop.stop_requested()) {
                library.pages.clear();
                continue;
            }
            // Retirement commits this reply. A later cancellation cannot retract it.
            pending.pop_front();
            changed.notify_all();
            lock.unlock();
            publish(line);
            if (!found.empty() && mirror)
                mirror->add(std::move(found));
            lock.lock();
        }
    }

public:
    Calls(const LocalPolicy& local, const Registry& schemas, Mirror* background = nullptr)
        : policy(local), list(schemas), mirror(background), worker([this] { run(); }) {}

    ~Calls() {
        std::unique_lock lock(mutex);
        closing = true;
        changed.notify_all();
        // Allow piped requests to finish, but don't wait out a stalled network deadline.
        changed.wait_for(lock, std::chrono::seconds(1), [&] { return pending.empty(); });
        for (auto& job : pending)
            job->stop.request_stop();
        pending.clear();
    }

    void cancel(const Json& id) {
        if (!id.is_string() && !id.is_number_integer())
            return;
        std::lock_guard lock(mutex);
        const auto key = id.dump();
        auto it = std::ranges::find_if(pending, [&](const auto& job) { return job->key == key; });
        if (it != pending.end()) {
            (*it)->stop.request_stop();
            pending.erase(it);
        }
    }

    bool holds(const Json& id) {
        std::lock_guard lock(mutex);
        const auto key = id.dump();
        return std::ranges::any_of(pending, [&](const auto& job) { return job->key == key; });
    }

    std::optional<Json> submit(const Json& id, Json params) {
        std::lock_guard lock(mutex);
        if (pending.size() >= 8)
            return error(id, -32000, "Too many pending tool calls");
        pending.push_back(std::make_shared<Job>(id, std::move(params)));
        changed.notify_one();
        return std::nullopt;
    }
};

// A browser fetch can take minutes. It has its own worker, so it does not hold up other calls.
// One worker also means one browser tab at a time.
struct Lanes {
    Mirror mirror;
    Calls calls, fetches;

    Lanes(const LocalPolicy& policy, const Registry& list)
        : mirror(policy), calls(policy, list, &mirror), fetches(policy, list) {}

    void cancel(const Json& id) {
        calls.cancel(id);
        fetches.cancel(id);
    }
    // Only the reader thread submits, so the ID cannot be taken between the check and the call.
    std::optional<Json> submit(const Json& id, Json params) {
        if (calls.holds(id) || fetches.holds(id))
            return error(id, -32600, "Request ID already in use");
        const bool fetch = params.contains("name") && params.at("name") == "fetch_paper";
        return (fetch ? fetches : calls).submit(id, std::move(params));
    }
};

std::optional<Json> dispatch(Lanes& calls, Phase& phase, const Registry& list, const Json& msg) {
    if (!msg.is_object() || !msg.contains("jsonrpc") || msg.at("jsonrpc") != "2.0" ||
        !msg.contains("method") || !msg.at("method").is_string())
        return error(nullptr, -32600, "Invalid request");
    const auto& method = msg.at("method");
    if (!msg.contains("id")) {
        if (method == "notifications/cancelled" && phase == Phase::Ready &&
            msg.contains("params") && msg.at("params").contains("requestId"))
            calls.cancel(msg.at("params").at("requestId"));
        if (method == "notifications/initialized" && phase == Phase::Initializing)
            phase = Phase::Ready;
        return std::nullopt;
    }
    const auto& id = msg.at("id");
    if (!id.is_number_integer() && !id.is_string())
        return error(nullptr, -32600, "Invalid id");
    auto params = msg.value("params", Json::object());
    if (!params.is_object())
        return error(id, -32602, "Expected object params");
    if (method == "ping")
        return result(id, Json::object());
    if (method == "initialize" && phase == Phase::Fresh) {
        if (!params.contains("protocolVersion") || !params.at("protocolVersion").is_string() ||
            !params.contains("capabilities") || !params.at("capabilities").is_object() ||
            !params.contains("clientInfo") || !params.at("clientInfo").is_object())
            return error(id, -32602, "Supply protocolVersion, capabilities and clientInfo.");
        phase = Phase::Initializing;
        return result(
            id, {{"protocolVersion", protocol},
                 {"capabilities", {{"tools", Json::object()}, {"prompts", Json::object()}}},
                 {"serverInfo", {{"name", "paperbridge"}, {"version", PAPERBRIDGE_VERSION}}}});
    }
    if (phase != Phase::Ready)
        return error(id, -32002, "Initialize the session first.");
    constexpr auto guide = "paperbridge_skill";
    if (method == "prompts/list") {
        Json descriptor = {{"name", guide},
                           {"description", "Operating guide for the paperbridge MCP server "
                                           "(canonical CLI recipes, config keys, gotchas)"}};
        return result(id, {{"prompts", Json::array({descriptor})}});
    }
    if (method == "prompts/get") {
        if (!params.contains("name") || !params.at("name").is_string() ||
            (params.contains("arguments") && !params.at("arguments").is_object()))
            return error(id, -32602, "Expected prompt name and optional arguments object.");
        if (params.at("name") != guide) {
            const auto message = "unknown prompt '" + params.at("name").get<std::string>() + "'";
            return Json{{"jsonrpc", "2.0"},
                        {"id", id},
                        {"error", {{"code", -32602}, {"message", message}}}};
        }
        Json message = {{"role", "user"}, {"content", {{"type", "text"}, {"text", kSkill}}}};
        return result(id, {{"description", "paperbridge operating guide"},
                           {"messages", Json::array({message})}});
    }
    if (method == "tools/list") {
        Json descriptors = Json::array();
        for (const auto& entry : list)
            descriptors.push_back(entry.descriptor);
        return result(id, {{"tools", std::move(descriptors)}});
    }
    if (method == "tools/call")
        return calls.submit(id, std::move(params));
    return error(id, -32601, "Method not found");
}

struct TooDeep {};
} // namespace

struct Tools::State {
    const LocalPolicy& policy;
    LibrarySession library{};
    Registry list = tools(true, McpProfile::Full);
    std::vector<Json> found{};
};

Tools::Tools(const LocalPolicy& policy, int timeout)
    : state(new State{policy}), timeoutMs(timeout) {}
Tools::~Tools() = default;

Outcome<Json> Tools::run(std::string_view name, const Json& given) {
    // Arguments must look like those from the wire, where a count is unsigned.
    auto args = Json::parse(given.dump(), nullptr, false);
    const auto it = std::ranges::find_if(
        state->list, [&](const Tool& tool) { return tool.descriptor.at("name") == name; });
    if (it == state->list.end())
        return std::unexpected(Failure{"internal_error", "Unknown tool."});
    const auto& schema = it->descriptor.at("inputSchema");
    if (timeoutMs && schema.at("properties").contains("timeout_ms"))
        args["timeout_ms"] = static_cast<unsigned>(timeoutMs);
    if (!schema::accepts(args, schema, schema))
        return std::unexpected(
            Failure{"invalid_input", "A field is missing, out of range or not supported."});
    return it->run({state->library, state->policy, {}, SearchRequest::Clock::now(), &state->found},
                   args);
}

void Tools::storeFound(
    const std::function<void(const Json& hit, const Outcome<std::string>& id)>& each) {
    const auto sweepDeadline = SearchRequest::Clock::now() + std::chrono::minutes(5);
    for (const auto& hit : std::exchange(state->found, {})) {
        const auto now = SearchRequest::Clock::now();
        if (now >= sweepDeadline)
            break;
        const auto hitDeadline = std::min(now + std::chrono::seconds(45), sweepDeadline);
        each(hit, mirror(state->policy, hit, {{}, hitDeadline}));
    }
}

int serveMcp(const LocalPolicy& policy, bool allowGrimmory, McpProfile profile) {
    const auto list = tools(allowGrimmory, profile);
    std::cin.tie(nullptr);
    Lanes calls{policy, list};
    Phase phase = Phase::Fresh;
    std::string line;
    char ch;
    while (std::cin.get(ch)) {
        if (ch != '\n') {
            if (line.size() <= maxFrame)
                line += ch;
            continue;
        }
        Json msg;
        std::optional<Json> reply;
        try {
            if (line.size() > maxFrame)
                reply = error(nullptr, -32600, "Frame exceeds 1 MiB");
            else {
                msg = Json::parse(
                    line,
                    [](int depth, Json::parse_event_t, Json&) {
                        if (depth > 64)
                            throw TooDeep{};
                        return true;
                    },
                    false);
                if (msg.is_discarded())
                    reply = error(nullptr, -32700, "Parse error");
                else
                    reply = dispatch(calls, phase, list, msg);
            }
        } catch (const TooDeep&) {
            reply = error(nullptr, -32600, "Excessive nesting");
        } catch (const std::exception&) {
            reply =
                error(msg.contains("id") ? msg.at("id") : Json(nullptr), -32603, "Internal error");
        }
        line.clear();
        if (reply && !publish(reply->dump()))
            return 1;
    }
    return std::cin.bad() ? 1 : 0;
}
} // namespace paperbridge
