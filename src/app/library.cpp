#include <nlohmann/json.hpp>
#include <algorithm>
#include <charconv>
#include <condition_variable>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <optional>
#include <random>
#include <utility>
#include "transfer.hpp"
#include <paperbridge/app/grobid.hpp>
#include <paperbridge/app/identity.hpp>
#include <paperbridge/app/library.hpp>
#include <paperbridge/app/pdf.hpp>
#include <paperbridge/app/policy.hpp>
#include <paperbridge/app/research.hpp>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
constexpr Failure unavailable{"library_unavailable", "Check library access and retry."};
constexpr Failure malformed{"invalid_response", "Expected a Zotero v3 response."};
thread_local bool* gAuthFailed = nullptr;

struct LibraryBody {
    std::string& data;
    CURL* handle = nullptr;
    bool reserved = false;
};

template <size_t cap>
size_t receive(char* bytes, size_t size, size_t count, void* target) noexcept {
    auto& state = *static_cast<LibraryBody*>(target);
    auto& body = state.data;
    if (size != 1 || count > cap - body.size())
        return 0;
    try {
        if (!state.reserved && state.handle) {
            state.reserved = true;
            curl_off_t cl = -1;
            if (curl_easy_getinfo(state.handle, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &cl) ==
                    CURLE_OK &&
                cl > 0)
                body.reserve(std::min<std::size_t>(static_cast<std::size_t>(cl), cap));
        }
        body.append(bytes, count);
        return count;
    } catch (...) {
        return 0;
    }
}

using namespace std::chrono_literals;

std::string header(CURL* handle, const char* name) {
    curl_header* value = nullptr;
    if (curl_easy_header(handle, name, 0, CURLH_HEADER, -1, &value) != CURLHE_OK)
        return {};
    return value->amount == 1 ? value->value : "invalid";
}

std::optional<unsigned long long> decimal(std::string_view input) {
    unsigned long long n{};
    auto [end, error] = std::from_chars(input.data(), input.data() + input.size(), n);
    if (error != std::errc{} || end != input.data() + input.size())
        return std::nullopt;
    return n;
}

std::chrono::seconds delay(const std::string& input, bool date) {
    if (auto seconds = decimal(input))
        return std::chrono::seconds(std::min(*seconds, 86400ULL));
    if (date && !input.empty()) {
        auto until = curl_getdate(input.c_str(), nullptr);
        if (until != -1)
            return std::chrono::seconds(
                std::clamp<std::time_t>(until - std::time(nullptr), 0, 86400));
    }
    return 0s;
}

Outcome<void> waitForProvider(LibraryBudget budget) {
    auto resume = budget.session.resume;
    if (budget.stop.stop_requested())
        return std::unexpected(kCancelled);
    if (resume >= budget.deadline || Clock::now() >= budget.deadline)
        return std::unexpected(kTimeout);
    if (resume > Clock::now()) {
        std::mutex mutex;
        std::unique_lock lock(mutex);
        std::condition_variable_any changed;
        changed.wait_until(lock, budget.stop, resume, [] { return false; });
    }
    if (budget.stop.stop_requested())
        return std::unexpected(kCancelled);
    return {};
}

Outcome<long> perform(CURL* handle, const std::string& url, curl_slist* headers, std::string& body,
                      LibraryBudget budget, RoutedRequest& route, Clock::duration cooldown) {
    auto ms = std::chrono::ceil<std::chrono::milliseconds>(budget.deadline - Clock::now()).count();
    if (ms <= 0)
        return std::unexpected(kTimeout);
    const long connectMs = static_cast<long>(std::min<long long>(ms, 2000LL));
    LibraryBody sink{body, handle, false};
    if (curl_easy_setopt(handle, CURLOPT_URL, url.c_str()) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_PROXY, "") != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 0L) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_HTTPHEADER, headers) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT_MS, connectMs) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_TIMEOUT_MS, static_cast<long>(ms)) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION,
                         url.ends_with("/file") ? receive<64 * 1024 * 1024>
                                                : receive<4 * 1024 * 1024>) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_WRITEDATA, &sink) != CURLE_OK)
        return std::unexpected(unavailable);
    auto status = route.send(handle, budget.stop, budget.deadline, cooldown, url);
    if (budget.stop.stop_requested())
        return std::unexpected(kCancelled);
    if (status == CURLE_OPERATION_TIMEDOUT || Clock::now() >= budget.deadline)
        return std::unexpected(kTimeout);
    long code = 0;
    if (status != CURLE_OK || curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &code) != CURLE_OK)
        return std::unexpected(unavailable);

    return code;
}

Outcome<std::string> fetch(const LibraryPolicy& policy, const std::string& path, const Json& params,
                           LibraryBudget budget) {
    const bool file = path.ends_with("/file");
    if (budget.stop.stop_requested())
        return std::unexpected(kCancelled);
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> client(curl_easy_init(), curl_easy_cleanup);
    auto* handle = client.get();
    if (!handle)
        return std::unexpected(unavailable);
    auto url = policy.endpoint + path;
    if (!file && !path.ends_with("/fulltext"))
        url += "?format=json";
    if (!params.empty())
        url += "&include=data";
    for (const auto& [key, value] : params.items()) {
        const auto& raw = value.get_ref<const std::string&>();
        if (raw.size() > 2048 || raw.contains('\0'))
            return std::unexpected(Failure{"invalid_input", "Use filters up to 2048 bytes."});
        const auto begin = raw.find_first_not_of(" \t\n\r");
        if (begin == raw.npos)
            continue;
        const auto length = raw.find_last_not_of(" \t\n\r") - begin + 1;
        std::unique_ptr<char, decltype(&curl_free)> encoded(
            curl_easy_escape(handle, raw.data() + begin, static_cast<int>(length)), curl_free);
        if (!encoded)
            return std::unexpected(unavailable);
        url += "&" + key + "=" + encoded.get();
    }
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(
        curl_slist_append(nullptr, "Zotero-API-Version: 3"), curl_slist_free_all);
    if (!headers || (policy.cloud &&
                     !curl_slist_append(headers.get(), ("Zotero-API-Key: " + policy.key).c_str())))
        return std::unexpected(unavailable);
    auto& pages = budget.session.pages;
    auto cached = file ? pages.end() : std::ranges::find(pages, url, &LibrarySession::Page::url);
    if (cached != pages.end() &&
        !curl_slist_append(headers.get(),
                           ("If-Modified-Since-Version: " + cached->version).c_str()))
        return std::unexpected(unavailable);
    std::string body;
    std::string version;
    RoutedRequest route("zotero");
    for (unsigned attempt = 0;; ++attempt) {
        const auto waitStart = Clock::now();
        if (auto ready = waitForProvider(budget); !ready)
            return std::unexpected(ready.error());
        body.clear();
        auto response =
            perform(handle, url, headers.get(), body, budget, route, Clock::now() - waitStart);
        if (!response)
            return std::unexpected(response.error());
        const long code = *response;
        auto pause = delay(header(handle, "Backoff"), false);
        const bool transient = code == 429 || code == 503;
        if (transient)
            pause = std::max(pause, delay(header(handle, "Retry-After"), true));
        auto& resume = budget.session.resume;
        resume = Clock::now() + pause;
        if (transient) {
            resume = std::max(resume, Clock::now() + 100ms * (1 << attempt));
            if (attempt < 2)
                continue;
            if (code == 429)
                return std::unexpected(
                    Failure{"rate_limited", "Wait before retrying library requests."});
            return std::unexpected(unavailable);
        }
        if (file && code == 200) {
            auto mime = header(handle, "Content-Type");
            mime = mime.substr(0, mime.find(';'));
            if ((mime != "application/pdf" && mime != "application/octet-stream") ||
                !body.starts_with("%PDF-"))
                return std::unexpected(malformed);
            return body;
        }
        version = header(handle, "Last-Modified-Version");
        if (code == 304) {
            if (cached == pages.end() || (!version.empty() && version != cached->version))
                return std::unexpected(malformed);
            body = cached->body;
        } else if (code == 404) {
            return std::unexpected(Failure{
                "not_found", "Library object unavailable. Check the key and library selection."});
        } else if (code == 401 || code == 403) {
            if (gAuthFailed)
                *gAuthFailed = true;
            return std::unexpected(unavailable);
        } else if (code != 200)
            return std::unexpected(unavailable);
        else {
            if (cached != pages.end())
                pages.erase(cached);
            if (decimal(version)) {
                if (pages.size() >= 4)
                    pages.pop_front();
                pages.push_back({url, version, body});
            }
        }
        break;
    }
    return body;
}

Outcome<Json> get(const LibraryPolicy& policy, const std::string& path, const Json& params,
                  LibraryBudget budget) {
    auto body = fetch(policy, path, params, budget);
    if (!body)
        return std::unexpected(body.error());
    auto result = Json::parse(
        *body,
        [](int depth, Json::parse_event_t, Json&) {
            if (depth > 48)
                throw malformed;
            return true;
        },
        false);
    if (result.is_discarded())
        return std::unexpected(malformed);
    return result;
}

Json compactItem(const Json& row) {
    const auto& data = row.at("data");
    Json creators = Json::array();
    if (data.contains("creators")) {
        if (!data.at("creators").is_array())
            throw malformed;
        for (const auto& creator : data.at("creators")) {
            auto first = creator.value("firstName", "");
            auto last = creator.value("lastName", "");
            auto name =
                creator.value("name", first + (first.empty() || last.empty() ? "" : " ") + last);
            if (!name.empty())
                creators.push_back(name);
        }
    }
    Json hit = {{"key", row.at("key").get<std::string>()},
                {"title", data.value("title", "")},
                {"item_type", data.at("itemType").get<std::string>()},
                {"creators", std::move(creators)}};
    for (auto [src, dst] : {std::pair{"DOI", "doi"}, std::pair{"url", "url"}}) {
        auto value = data.value(src, "");
        if (!value.empty())
            hit[dst] = value;
    }
    const auto date = data.value("date", "");
    const auto year = std::string_view(date).substr(0, 4);
    if (year.size() == 4 && year.find_first_not_of("0123456789") == year.npos)
        hit["year"] = year;
    return hit;
}
struct LibraryKey {
    std::string value;
    static Outcome<LibraryKey> parse(const std::string& key) {
        if (!libraryKey(key))
            return std::unexpected(
                Failure{"invalid_input", "Use an eight-character uppercase Zotero key."});
        return LibraryKey{key};
    }
};

Json collection(const Json& row) {
    const auto& data = row.at("data");
    Json hit = {{"key", row.at("key").get<std::string>()},
                {"version", row.at("version").get<std::size_t>()},
                {"name", data.at("name").get<std::string>()}};
    if (data.contains("parentCollection") && data.at("parentCollection").is_string())
        hit["parent_collection"] = data.at("parentCollection");
    return hit;
}

Json describeItem(const Json& row) {
    auto item = compactItem(row);
    const auto& data = row.at("data");
    item["version"] = row.at("version").get<std::size_t>();
    item["collections"] = data.value("collections", Json::array());
    item["tags"] = Json::array();
    item["creator_details"] = Json::array();
    item["attachments"] = Json::array();
    for (auto [field, name] :
         {std::pair{"date", "date"}, std::pair{"abstractNote", "abstract_note"},
          std::pair{"publicationTitle", "venue"}, std::pair{"ISBN", "isbn"},
          std::pair{"extra", "extra"}}) {
        if (data.contains(field) && data.at(field).is_string() &&
            !data.at(field).get_ref<const std::string&>().empty())
            item[name] = data.at(field);
    }
    for (const auto& c : data.value("creators", Json::array())) {
        item["creator_details"].push_back({{"creator_type", c.value("creatorType", Json(nullptr))},
                                           {"first_name", c.value("firstName", Json(nullptr))},
                                           {"last_name", c.value("lastName", Json(nullptr))},
                                           {"name", c.value("name", Json(nullptr))}});
    }
    for (const auto& tag : data.value("tags", Json::array()))
        item["tags"].push_back({{"tag", tag.at("tag").get<std::string>()},
                                {"type", tag.value("type", Json(nullptr))}});
    return item;
}

bool exactItem(const Json& row, const DocumentId& id) {
    const auto& data = row.at("data");
    const auto type = data.at("itemType").get<std::string>();
    if (type == "note" || type == "attachment" || type == "annotation" ||
        row.value("deleted", 0) != 0)
        return false;
    const auto field = id.kind == IdentityKind::Doi    ? "DOI"
                       : id.kind == IdentityKind::Isbn ? "ISBN"
                                                       : "url";
    auto value = data.find(field);
    if (value == data.end() || !value->is_string())
        return false;
    auto candidate = documentId(id.field(), value->get_ref<const std::string&>());
    return candidate && candidate->value == id.value;
}

Outcome<LibraryKey> findItem(const LibraryPolicy& policy, LibraryBudget budget) {
    const auto& id = *budget.identity;
    auto rows =
        get(policy, "/items",
            {{"q", id.value}, {"qmode", "everything"}, {"limit", "50"}, {"start", "0"}}, budget);
    if (!rows)
        return std::unexpected(rows.error());
    if (!rows->is_array() || rows->size() > 50)
        return std::unexpected(malformed);
    for (const auto& row : *rows) {
        if (budget.stop.stop_requested())
            return std::unexpected(kCancelled);
        if (Clock::now() >= budget.deadline)
            return std::unexpected(kTimeout);
        if (exactItem(row, id))
            return LibraryKey::parse(row.at("key").get<std::string>());
    }
    return std::unexpected(
        Failure{"no_identity_match", "No exact library match in the first 50 results."});
}

Outcome<Json> itemDetail(const LibraryPolicy& policy, const LibraryKey& key, LibraryBudget budget) {
    auto path = "/items/" + key.value;
    auto row = get(policy, path, {}, budget);
    if (!row)
        return std::unexpected(row.error());
    if (row->at("key") != key.value)
        return std::unexpected(malformed);
    if (budget.identity && !exactItem(*row, *budget.identity))
        return std::unexpected(
            Failure{"identity_changed", "Library identifier changed. Repeat the lookup."});
    auto item = describeItem(*row);
    // Do not silently omit attachments after a page of notes.
    constexpr std::size_t maxChildren = 1000;
    for (std::size_t start = 0; start <= maxChildren; start += 100) {
        auto children = get(policy, path + "/children",
                            {{"start", std::to_string(start)}, {"limit", "100"}}, budget);
        if (!children)
            return std::unexpected(children.error());
        if (!children->is_array() || children->size() > 100)
            return std::unexpected(malformed);
        if (start + children->size() > maxChildren)
            return std::unexpected(
                Failure{"response_too_large", "Item exceeds the 1000-child read limit."});
        for (const auto& child : *children) {
            if (budget.stop.stop_requested())
                return std::unexpected(kCancelled);
            if (Clock::now() >= budget.deadline)
                return std::unexpected(kTimeout);
            const auto& data = child.at("data");
            if (data.at("itemType") != "attachment")
                continue;
            auto attachment = LibraryKey::parse(child.at("key").get<std::string>());
            if (!attachment || data.value("parentItem", key.value) != key.value)
                return std::unexpected(malformed);
            Json ref = {{"key", attachment->value},
                        {"version", child.at("version").get<std::size_t>()},
                        {"title", data.value("title", "")}};
            if (data.contains("contentType"))
                ref["content_type"] = data.at("contentType").get<std::string>();
            item["attachments"].push_back(std::move(ref));
        }
        if (children->size() < 100)
            break;
    }
    return item;
}

Outcome<Json> readAttachment(const LibraryPolicy& policy, const LibraryKey& attachment,
                             const Json& item, Json result, const OpenRequest& request,
                             LibraryBudget budget, bool indexedOnly) {
    const auto path = "/items/" + attachment.value;
    OpenRequest reading = request;
    ParsedPaper parsed;
    if (const auto grobid = resolveGrobidPolicy(); request.structure && grobid.on()) {
        // Keep some time for the indexed text, in case the service does not answer.
        auto part = budget;
        const auto remaining = std::max(Clock::duration::zero(), budget.deadline - Clock::now());
        part.deadline -= std::min<Clock::duration>(remaining / 4, 5s);
        auto bytes = fetch(policy, path + "/file", {}, part);
        auto tree = bytes ? parsePaper(grobid, *bytes, budget.stop, part.deadline)
                          : Outcome<ParsedPaper>(std::unexpected(bytes.error()));
        if (budget.stop.stop_requested())
            return std::unexpected(kCancelled);
        if (tree) {
            parsed = std::move(*tree);
            reading.parsed = &parsed;
        } else
            reading.parserProblem = tree.error().reason;
        if (tree && !request.retainText && !request.chunks && !request.toc) {
            result["content_provenance"] = {{"origin", "zotero_pdf_text"},
                                            {"retrieval", "zotero_backend"}};
            const std::string title = item.value("title", ""), doi = item.value("doi", ""),
                              key = result.at("resolved").value("item_key", attachment.value);
            auto added = addStructure(
                result, {key, attachment.value, title, doi, "zotero_pdf_text", &item}, {}, reading);
            return added ? Outcome<Json>(std::move(result)) : std::unexpected(added.error());
        }
    }
    auto row = get(policy, path + "/fulltext", {}, budget);
    if (!row && (indexedOnly || std::string_view(row.error().code) != "not_found"))
        return std::unexpected(row.error());
    std::string content;
    if (row)
        content = std::move(row->at("content").get_ref<std::string&>());
    const bool fallback = !indexedOnly && content.find_first_not_of(" \r\n\t") == content.npos;
    if (fallback) {
        auto bytes = fetch(policy, path + "/file", {}, budget);
        if (!bytes)
            return std::unexpected(bytes.error());
        auto text = extractPdf(*bytes, budget.stop, budget.deadline);
        if (!text)
            return std::unexpected(text.error());
        content = std::move(*text);
    }
    result["content_provenance"] = {{"origin", fallback ? "direct_pdf_text" : "zotero_fulltext"},
                                    {"retrieval", "zotero_backend"}};
    OpenPlan plan{Source::Zotero, attachment.value, View::Fulltext, request.maxChars,
                  request.offset};
    auto output = withTextPage(std::move(result), content, plan, reading, item.value("title", ""),
                               item.value("doi", ""), &item);
    if (!output)
        return std::unexpected(output.error());
    if (!fallback && output->contains("fulltext")) {
        auto& body = output->at("fulltext");
        if (row->contains("indexedPages"))
            body["indexed_pages"] = row->at("indexedPages").get<size_t>();
        if (row->contains("totalPages"))
            body["total_pages"] = row->at("totalPages").get<size_t>();
    }

    return output;
}

Outcome<Json> libraryDocument(const LibraryPolicy& policy, const Json& args, LibraryBudget budget,
                              LibraryRead operation) {
    const bool textOnly = operation != LibraryRead::Open;
    if (!textOnly && !budget.document)
        return std::unexpected(malformed);
    OpenRequest direct{};
    direct.view = View::Fulltext;
    direct.clampPastEnd = true;
    direct.maxChars = args.value("max_chars", 8000uz);
    direct.offset = args.value("offset", 0uz);
    direct.stop = budget.stop;
    direct.deadline = budget.deadline;
    const auto& request = textOnly ? direct : *budget.document;
    Json result = Json::object();
    std::optional<LibraryKey> attachment;
    if (args.contains("attachment_key")) {
        auto key = LibraryKey::parse(args.at("attachment_key").get<std::string>());
        if (!key)
            return std::unexpected(key.error());
        attachment = *key;
    }
    Json item = Json::object();
    if (budget.identity || args.contains("item_key")) {
        auto key = budget.identity ? findItem(policy, budget)
                                   : LibraryKey::parse(args.at("item_key").get<std::string>());
        if (!key)
            return std::unexpected(key.error());
        auto detail = itemDetail(policy, *key, budget);
        if (!detail)
            return std::unexpected(detail.error());
        item = std::move(*detail);
        result["resolved"]["item_key"] = key->value;
        const auto& children = item.at("attachments");
        if (attachment) {
            if (!std::ranges::any_of(
                    children, [&](const Json& row) { return row.at("key") == attachment->value; }))
                return std::unexpected(
                    Failure{"invalid_input", "Choose an attachment belonging to this item."});
        } else if (request.view != View::Metadata) {
            for (const auto& row : children) {
                if (row.value("content_type", "") == "application/pdf") {
                    attachment = LibraryKey{row.at("key").get<std::string>()};
                    break;
                }
            }
        }
    } else if (attachment &&
               (request.view == View::Metadata || request.includeMetadata || request.structure)) {
        auto row = get(policy, "/items/" + attachment->value, {}, budget);
        if (!row)
            return std::unexpected(row.error());
        const auto& data = row->at("data");
        if (row->at("key") != attachment->value || data.at("itemType") != "attachment")
            return std::unexpected(malformed);
        item = describeItem(*row);
        if (item.at("creator_details").empty())
            item.erase("creator_details");
        if (data.contains("parentItem"))
            item["parent_item"] = data.at("parentItem");
    }
    if (attachment)
        result["resolved"]["attachment_key"] = attachment->value;
    if (request.view == View::Metadata || request.includeMetadata) {
        if (auto ok = budgetMetadata(result, item, request); !ok)
            return std::unexpected(ok.error());
        if (request.view == View::Metadata)
            return result;
    }
    if (!attachment)
        return std::unexpected(
            Failure{"view_unavailable", "No PDF attachment. Select an attachment_key."});
    auto output = readAttachment(policy, *attachment, item, std::move(result), request, budget,
                                 operation == LibraryRead::Fulltext);
    if (!output)
        return std::unexpected(output.error());
    if (textOnly)
        return std::move(output->at("fulltext"));
    return output;
}

} // namespace

Outcome<KeyOwner> keyOwner(const std::string& base, const std::string& key,
                           std::chrono::steady_clock::time_point deadline) {
    LibrarySession session;
    const auto reply =
        get(LibraryPolicy{"cloud", base, key, true}, "/keys/current", {}, {session, {}, deadline});
    if (!reply) {
        const std::string_view code = reply.error().code;
        if (code == unavailable.code || code == "not_found")
            return std::unexpected(Failure{
                "key_refused",
                "Zotero did not accept the key, or did not answer. Check the key and try again."});
        return std::unexpected(reply.error());
    }
    const auto id = reply->is_object() ? reply->find("userID") : reply->end();
    if (!reply->is_object() || id == reply->end() || !id->is_number_unsigned() || *id == 0u)
        return std::unexpected(malformed);
    const auto writes = Json::json_pointer("/access/user/write");
    return KeyOwner{std::to_string(id->get<std::uint64_t>()),
                    reply->contains(writes) && reply->at(writes) == true};
}

Json backendInfo() {
    const auto policy = resolveLibraryPolicy();
    return {{"mode", policy ? policy->mode : "offline"},     {"read_library", policy.has_value()},
            {"group_libraries", policy && policy->cloud},    {"request_router", routerSnapshot()},
            {"write_basic", checkWriteAccess().has_value()}, {"file_upload", false}};
}

namespace {
void bindSession(LibrarySession& session, const LibraryPolicy& policy) {
    if (session.endpoint == policy.endpoint && session.mode == policy.mode &&
        session.credential == policy.key)
        return;
    session.pages.clear();
    session.endpoint = policy.endpoint;
    session.mode = policy.mode;
    session.credential = policy.key;
}

Outcome<Json> executeRead(LibraryRead operation, const Json& args, LibraryBudget budget) try {
    if (operation == LibraryRead::Items || operation == LibraryRead::Collections) {
        const auto limit = args.value("limit", 10uz);
        if (limit < 1 || limit > 100)
            return std::unexpected(Failure{"invalid_input", "limit must be between 1 and 100."});
    }
    auto policy = resolveLibraryPolicy();
    if (!policy)
        return std::unexpected(Failure{"library_disabled", policy.error()});
    bindSession(budget.session, *policy);
    if (operation == LibraryRead::Open || operation == LibraryRead::Pdf ||
        operation == LibraryRead::Fulltext)
        return libraryDocument(*policy, args, budget, operation);
    if (operation == LibraryRead::Item) {
        auto key = LibraryKey::parse(args.at("key").get<std::string>());
        if (!key)
            return std::unexpected(key.error());
        return itemDetail(*policy, *key, budget);
    }
    const bool collections = operation == LibraryRead::Collections;
    const auto start = args.value("offset", args.value("start", 0uz));
    const auto limit = args.value("limit", 10uz);
    Json params = {{"limit", std::to_string(std::min(100uz, limit + 1))},
                   {"start", std::to_string(start)}};
    for (auto key : {"tag", "qmode", "q"})
        if (args.contains(key))
            params[key] = args.at(key);
    if (args.contains("query"))
        params["q"] = args.at("query");
    if (args.contains("item_type"))
        params["itemType"] = args.at("item_type");
    auto path = collections ? (args.value("top_only", false) ? "/collections/top" : "/collections")
                            : "/items";
    auto rows = get(*policy, path, params, budget);
    if (!rows)
        return std::unexpected(rows.error());
    if (!rows->is_array() || rows->size() > std::min(100uz, limit + 1))
        return std::unexpected(malformed);
    const bool more = rows->size() > limit || rows->size() == 100;
    Json hits = Json::array();
    for (const auto& row : *rows) {
        if (budget.stop.stop_requested())
            return std::unexpected(kCancelled);
        if (Clock::now() >= budget.deadline)
            return std::unexpected(kTimeout);
        if (hits.size() == limit)
            break;
        hits.push_back(collections ? collection(row) : compactItem(row));
    }
    Json result = {{"hits", std::move(hits)}, {"count_kind", "unknown"}, {"total_count", nullptr},
                   {"offset", start},         {"limit", limit},          {"has_more", more}};
    if (!more && start == 0) {
        result["count_kind"] = "exact";
        result["total_count"] = rows->size();
    }
    if (more)
        result["next_offset"] = start + limit;
    if (params.contains("q"))
        result["query"] = params.at("q");
    return result;
} catch (const Json::exception&) {
    return std::unexpected(malformed);
} catch (Failure error) {
    return std::unexpected(error);
}
} // namespace

Outcome<Json> readLibrary(LibraryRead operation, const Json& args, LibraryBudget budget) {
    // Pages are tentative until all responses have passed projection and budget checks.
    const auto savedEndpoint = budget.session.endpoint;
    const auto savedMode = budget.session.mode;
    const auto savedCredential = budget.session.credential;
    auto savedPages = budget.session.pages;
    bool authFailed = false;
    struct AuthGuard {
        bool*& slot;
        bool* previous;
        ~AuthGuard() { slot = previous; }
    } guard{gAuthFailed, std::exchange(gAuthFailed, &authFailed)};

    auto result = executeRead(operation, args, budget);
    if (budget.stop.stop_requested())
        result = std::unexpected(kCancelled);
    else if (Clock::now() >= budget.deadline)
        result = std::unexpected(kTimeout);
    if (!result) {
        const std::string_view code = result.error().code;
        const bool sameSession = budget.session.endpoint == savedEndpoint &&
                                 budget.session.mode == savedMode &&
                                 budget.session.credential == savedCredential;
        const bool transient =
            !authFailed &&
            (code == kTimeout.code || code == "rate_limited" || code == unavailable.code);
        if (transient && sameSession)
            budget.session.pages = std::move(savedPages);
        else
            budget.session.pages.clear();
    }
    return result;
}

bool libraryKey(std::string_view value) {
    return value.size() == 8 &&
           value.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") == value.npos;
}

Outcome<void> checkWriteAccess() {
    const auto policy = resolveLibraryPolicy(LibraryUse::Change);
    if (!policy)
        return std::unexpected(Failure{"library_disabled", policy.error()});
    if (!policy->cloud)
        return std::unexpected(
            Failure{"read_only_backend", "The local backend does not accept changes."});
    if (!permitted(Permission::Writes))
        return std::unexpected(
            Failure{"writes_disabled",
                    "Set allow_writes = true in config.toml to allow changes to the library."});
    return {};
}

namespace {
constexpr Failure uncertain{"write_unknown", "The change may have been saved. Read the library "
                                             "before trying again."};
constexpr Failure unread{"write_saved", "The change was saved, but reading the result failed. Do "
                                        "not repeat it."};

// Upstream messages can repeat library content. Report static reasons only.
Failure refusal(long code) {
    switch (code) {
        case 403:
            return {"access_denied", "The API key cannot change this library."};
        case 404:
            return {"not_found",
                    "Library object unavailable. Check the key and library selection."};
        case 409:
            return {"library_locked", "The library is locked. Try again later."};
        case 412:
        case 428:
            return {"version_conflict",
                    "The object changed. Read it again and use its new version."};
        case 429:
            return {"rate_limited", "Wait before retrying library requests."};
        default:
            return code >= 400 && code < 500
                       ? Failure{"write_rejected", "Zotero rejected the change. Check its fields."}
                       : uncertain;
    }
}

std::string writeToken() {
    constexpr char hex[] = "0123456789abcdef";
    std::random_device random;
    std::string token;
    while (token.size() < 32)
        token += hex[random() & 15];
    return token;
}

Outcome<std::string> dispatch(const LibraryPolicy& policy, const LibraryWrite& write,
                              const std::string& payload, LibraryBudget budget) {
    const auto waitStart = Clock::now();
    if (auto ready = waitForProvider(budget); !ready)
        return std::unexpected(ready.error());
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> client(curl_easy_init(), curl_easy_cleanup);
    auto* handle = client.get();
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(
        curl_slist_append(nullptr, "Zotero-API-Version: 3"), curl_slist_free_all);
    auto add = [&](const std::string& line) {
        return headers && curl_slist_append(headers.get(), line.c_str());
    };
    if (!handle || !add("Zotero-API-Key: " + policy.key) ||
        !add(write.version ? "If-Unmodified-Since-Version: " + std::to_string(*write.version)
                           : "Zotero-Write-Token: " + writeToken()) ||
        (!payload.empty() && !add("Content-Type: application/json")) ||
        curl_easy_setopt(handle, CURLOPT_CUSTOMREQUEST, write.method) != CURLE_OK)
        return std::unexpected(unavailable);
    if (!payload.empty() &&
        (curl_easy_setopt(handle, CURLOPT_POSTFIELDSIZE_LARGE,
                          static_cast<curl_off_t>(payload.size())) != CURLE_OK ||
         curl_easy_setopt(handle, CURLOPT_POSTFIELDS, payload.c_str()) != CURLE_OK))
        return std::unexpected(unavailable);
    std::string body;
    RoutedRequest route("zotero");
    const auto code = perform(handle, policy.endpoint + write.path, headers.get(), body, budget,
                              route, Clock::now() - waitStart);
    // Cached pages may predate the change even when its outcome is unknown.
    budget.session.pages.clear();
    if (!code) {
        long sent = 0;
        curl_off_t uploaded = 0;
        curl_off_t pretransfer = 0;
        curl_easy_getinfo(handle, CURLINFO_REQUEST_SIZE, &sent);
        curl_easy_getinfo(handle, CURLINFO_SIZE_UPLOAD_T, &uploaded);
        curl_easy_getinfo(handle, CURLINFO_PRETRANSFER_TIME_T, &pretransfer);
        return std::unexpected(
            (sent > 0 || uploaded > 0 || pretransfer > 0) ? uncertain : code.error());
    }
    auto pause = delay(header(handle, "Backoff"), false);
    if (*code == 429 || *code == 503)
        pause = std::max({pause, delay(header(handle, "Retry-After"), true), 1s});
    budget.session.resume = Clock::now() + pause;
    if (*code != 200 && *code != 204)
        return std::unexpected(refusal(*code));
    return body;
}

Outcome<Json> executeWrite(const LibraryWrite& write, LibraryBudget budget) {
    if (auto allowed = checkWriteAccess(); !allowed)
        return std::unexpected(allowed.error());
    const auto policy = resolveLibraryPolicy(LibraryUse::Change);
    if (!policy)
        return std::unexpected(Failure{"library_disabled", policy.error()});
    bindSession(budget.session, *policy);
    const bool collections = write.path.starts_with("/collections");
    const std::string_view method = write.method;
    auto body = write.body;
    if (method == "PUT") {
        auto current = get(*policy, write.path, {}, budget);
        if (!current)
            return std::unexpected(current.error());
        if (current->at("version").get<std::uint64_t>() != write.version)
            return std::unexpected(refusal(412));
        auto merged = current->at("data");
        merged.update(body);
        body = std::move(merged);
    }
    if (method == "POST")
        body = Json::array({std::move(body)});
    const auto payload = body.is_null() ? std::string{} : body.dump();
    auto reply = dispatch(*policy, write, payload, budget);
    if (!reply)
        return std::unexpected(reply.error());
    // The change is saved from here on, unless a create reports otherwise.
    try {
        if (method == "DELETE")
            return Json{{"deleted", true}};
        if (method == "POST") {
            const auto saved = Json::parse(*reply);
            if (const auto failed = saved.find("failed"); failed != saved.end() && !failed->empty())
                return std::unexpected(refusal(failed->front().at("code").get<long>()));
            const auto& row = saved.at("successful").at("0");
            return collections ? collection(row) : describeItem(row);
        }
        const auto key = LibraryKey::parse(write.path.substr(write.path.rfind('/') + 1));
        if (!key)
            return std::unexpected(unread);
        if (!collections) {
            auto item = itemDetail(*policy, *key, budget);
            return item ? std::move(item) : std::unexpected(unread);
        }
        auto row = get(*policy, write.path, {}, budget);
        if (!row)
            return std::unexpected(unread);
        return collection(*row);
    } catch (const Json::exception&) {
        return std::unexpected(method == "POST" ? uncertain : unread);
    } catch (const Failure&) {
        return std::unexpected(method == "POST" ? uncertain : unread);
    }
}
} // namespace

Outcome<Json> writeLibrary(const LibraryWrite& write, LibraryBudget budget) try {
    auto result = executeWrite(write, budget);
    if (!result && result.error().code == std::string_view("version_conflict") &&
        budget.session.mode == "hybrid")
        result.error().reason = "The cloud library has another version than this computer. Let "
                                "Zotero sync, then read the object again.";
    return result;
} catch (const Json::exception&) {
    return std::unexpected(malformed); // Only the read before a collection update gets here.
} catch (Failure error) {
    return std::unexpected(error);
}
} // namespace paperbridge
