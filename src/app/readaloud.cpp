#include <nlohmann/json.hpp>
#include <algorithm>
#include <paperbridge/app/readaloud.hpp>
#include <paperbridge/app/research.hpp>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
constexpr Failure outOfRange{"invalid_input",
                             "result_index is out of range for the returned results."};

OpenRequest wholeText(const ReadAloud& context) {
    OpenRequest request{};
    request.view = View::Fulltext;
    request.maxChars = 32000;
    request.chunks = true;
    request.wholeChunks = true;
    request.chunkChars = context.chunkChars;
    request.stop = context.stop;
    request.deadline = context.deadline;
    return request;
}

LibraryBudget budget(const ReadAloud& context, const OpenRequest* request = nullptr) {
    return {context.library, context.stop, context.deadline, request};
}

bool cachedId(const std::string& key) {
    return key.size() == 12 && key.find_first_not_of("0123456789abcdef") == key.npos;
}

Json labelled(Json chunks, std::string source) {
    chunks["source"] = std::move(source);
    return chunks;
}

Outcome<Json> cachedItem(const std::string& key, const ReadAloud& context) {
    auto request = wholeText(context);
    request.paperId = key;
    request.includeMetadata = true;
    auto read = openLocal(context.policy, request);
    if (!read)
        return std::unexpected(read.error());
    const auto& meta = read->at("metadata");
    const auto& text = read->at("fulltext");
    const auto title = meta.at("title");
    Json attachment = {{"key", key}, {"title", title}};
    for (auto [from, to] : {std::pair{"mime", "content_type"}, std::pair{"stored_path", "path"}})
        if (meta.contains(from) && meta.at(from).is_string())
            attachment[to] = meta.at(from);
    return Json{{"item_key", key},
                {"item_title", title},
                {"attachment", std::move(attachment)},
                {"indexed_chars", text.at("total_chars")},
                {"total_chars", text.at("total_chars")},
                {"vox", labelled(std::move(read->at("chunks")), "paperseed:" + key)}};
}

Outcome<Json> cachedSelection(const Json& hit, const ReadAloud& context) {
    const auto key = hit.at("hit_id").get<std::string>().substr(sizeof("paperseed:") - 1);
    auto prepared = cachedItem(key, context);
    if (!prepared)
        return std::unexpected(prepared.error());
    Json selected = {{"key", key},
                     {"item_type", "cached_paper"},
                     {"title", hit.at("title")},
                     {"creators", hit.value("authors", Json::array())}};
    if (hit.contains("ids") && hit.at("ids").contains("doi"))
        selected["doi"] = hit.at("ids").at("doi");
    return Json{{"selected_item", std::move(selected)}, {"prepared", std::move(*prepared)}};
}

Outcome<Json> librarySelection(const Json& args, std::size_t index, std::size_t& count,
                               const ReadAloud& context) {
    Json query = {{"query", args.at("q")},
                  {"limit", std::clamp(args.value("search_limit", 5uz), 1uz, 100uz)}};
    for (auto filter : {"qmode", "item_type", "tag"})
        if (args.contains(filter))
            query[filter] = args.at(filter);
    auto page = readLibrary(LibraryRead::Items, query, budget(context));
    if (!page)
        return std::unexpected(page.error());
    auto& hits = page->at("hits");
    count = hits.size();
    if (index >= count)
        return std::unexpected(outOfRange);
    auto prepared = itemChunks(hits.at(index).at("key").get<std::string>(), std::nullopt, context);
    if (!prepared)
        return std::unexpected(prepared.error());
    return Json{{"selected_item", std::move(hits.at(index))}, {"prepared", std::move(*prepared)}};
}
} // namespace

Outcome<Json> attachmentChunks(const std::string& key, ReadAloud context) {
    const auto request = wholeText(context);
    auto read =
        readLibrary(LibraryRead::Open, {{"attachment_key", key}}, budget(context, &request));
    if (!read)
        return std::unexpected(read.error());
    return labelled(std::move(read->at("chunks")), "attachment:" + key);
}

Outcome<Json> itemChunks(const std::string& key, const std::optional<std::string>& attachment,
                         ReadAloud context) {
    if (cachedId(key)) {
        if (attachment)
            return std::unexpected(
                Failure{"invalid_input", "Cached IDs do not take a Zotero attachment."});
        return cachedItem(key, context);
    }
    auto request = wholeText(context);
    request.includeMetadata = true;
    Json args = {{"item_key", key}};
    if (attachment)
        args["attachment_key"] = *attachment;
    auto read = readLibrary(LibraryRead::Open, args, budget(context, &request));
    if (!read)
        return std::unexpected(read.error());
    const auto chosen = read->at("resolved").at("attachment_key").get<std::string>();
    const auto& meta = read->at("metadata");
    Json source = {{"key", chosen}, {"title", ""}};
    for (const auto& entry : meta.value("attachments", Json::array()))
        if (entry.at("key") == chosen)
            source = entry;
    Json result = {
        {"item_key", key},
        {"item_title", meta.value("title", "")},
        {"attachment", std::move(source)},
        {"vox", labelled(std::move(read->at("chunks")), "item:" + key + "/attachment:" + chosen)}};
    for (auto field : {"indexed_pages", "total_pages"})
        if (read->at("fulltext").contains(field))
            result[field] = read->at("fulltext").at(field);
    return result;
}

Outcome<Json> searchChunks(const Json& args, ReadAloud context) {
    const auto query = args.at("q").get<std::string>();
    if (query.find_first_not_of(" \t\r\n") == query.npos)
        return std::unexpected(Failure{"invalid_input", "Parameter 'q' cannot be empty"});
    const auto index = args.value("result_index", 0uz);
    const auto limit = std::clamp(args.value("search_limit", 5uz), 1uz, 50uz);
    SearchRequest local{query, limit, 0, limit};
    local.stop = context.stop;
    local.deadline = context.deadline;
    auto cached = localSearch(context.policy, local);
    if (!cached)
        return std::unexpected(cached.error());
    const auto& hits = cached->at("hits");
    auto count = hits.size();
    auto result = index < count ? cachedSelection(hits.at(index), context)
                                : librarySelection(args, index, count, context);
    if (!result) {
        // Without library access, a local result list is the whole range.
        if (!hits.empty() && std::string_view(result.error().code) == "library_disabled")
            return std::unexpected(outOfRange);
        return result;
    }
    result->update({{"query", query}, {"result_index", index}, {"result_count", count}});
    return result;
}
} // namespace paperbridge
