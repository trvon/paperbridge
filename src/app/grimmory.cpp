#include <paperbridge/app/grimmory.hpp>
#include <paperbridge/app/platform.hpp>
#include <paperbridge/app/providers.hpp>

#include <nlohmann/json.hpp>
#include <blake3.h>
#include <pugixml.hpp>
#include "transfer.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <variant>

namespace paperbridge {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
constexpr Failure kFeedError{"invalid_feed", "Expected a Grimmory Atom acquisition feed."};
constexpr Failure kNetworkError{"source_unavailable",
                                "Check the Grimmory OPDS URL and server availability."};
constexpr Failure kSnapshotError{"snapshot_error",
                                 "Check grimmory_snapshot_dir permissions and retry the search."};
constexpr std::size_t kMaxFeed = 2 * 1024 * 1024;
constexpr std::string_view kPrefix = "grimmory:";

std::string bookId(std::string_view root, std::string_view user, std::string_view entry) {
    blake3_hasher hash;
    blake3_hasher_init(&hash);
    for (const auto part : {root, user, entry}) {
        blake3_hasher_update(&hash, part.data(), part.size());
        blake3_hasher_update(&hash, "\0", 1);
    }
    std::array<unsigned char, BLAKE3_OUT_LEN> bytes{};
    blake3_hasher_finalize(&hash, bytes.data(), bytes.size());
    constexpr std::string_view hex = "0123456789abcdef";
    std::string result(kPrefix);
    for (auto byte : bytes) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
    }
    return result;
}

bool validBookId(std::string_view value) {
    if (value.empty() || value.front() == '0')
        return false;
    std::int64_t id{};
    auto end = value.data() + value.size();
    auto result = std::from_chars(value.data(), end, id);
    return result.ec == std::errc{} && result.ptr == end && id > 0;
}

struct Response {
    std::string username;
    std::size_t limit;
    std::string data{};
    bool overflow = false;
};

std::size_t receive(char* bytes, std::size_t size, std::size_t count, void* context) noexcept {
    auto& response = *static_cast<Response*>(context);
    auto& body = response.data;
    if (size != 1 || count > response.limit - body.size()) {
        response.overflow = true;
        return 0;
    }
    try {
        body.append(bytes, count);
        return count;
    } catch (...) {
        return 0;
    }
}

struct Acquisition {
    std::string_view id;
    std::size_t limit;
};

Outcome<Response> fetch(const GrimmoryPolicy& policy,
                        const std::variant<SearchRequest, Acquisition>& operation) {
    if (offlineMode()) {
        return std::unexpected(
            Failure{"provider_disabled", "Grimmory network requests are disabled in offline mode."});
    }
    const char* user = std::getenv("PAPERBRIDGE_GRIMMORY_USERNAME");
    const char* password = std::getenv("PAPERBRIDGE_GRIMMORY_PASSWORD");
    if (policy.root.empty() || !user || !*user || !password || !*password ||
        std::string_view(user).contains(':')) {
        return std::unexpected(Failure{"missing_configuration",
                                       "Set grimmory_opds_url, PAPERBRIDGE_GRIMMORY_USERNAME "
                                       "and PAPERBRIDGE_GRIMMORY_PASSWORD."});
    }
    const auto& root = policy.root;
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> url(curl_url(), curl_url_cleanup);
    const bool local = root.starts_with("http://127.0.0.1:") ||
                       root.starts_with("http://127.0.0.1/") || root.starts_with("http://[::1]:") ||
                       root.starts_with("http://[::1]/");
    if (!url || (!root.starts_with("https://") && !local) || root.contains('\0') ||
        root.find_first_of("?#\\") != root.npos ||
        curl_url_set(url.get(), CURLUPART_URL, root.c_str(), CURLU_DISALLOW_USER) != CURLUE_OK) {
        return std::unexpected(
            Failure{"invalid_config",
                    "Use an HTTPS grimmory_opds_url without credentials, query or fragment."});
    }
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> client(curl_easy_init(), curl_easy_cleanup);
    if (!client) {
        return std::unexpected(kNetworkError);
    }
    auto* handle = client.get();
    const auto* download = std::get_if<Acquisition>(&operation);
    std::string endpoint;
    if (download) {
        endpoint = root + "/" + std::string(download->id) + "/download";
    } else {
        const auto& request = std::get<SearchRequest>(operation);
        std::unique_ptr<char, decltype(&curl_free)> encoded(
            curl_easy_escape(handle, request.query.c_str(), 0), curl_free);
        if (!encoded)
            return std::unexpected(kNetworkError);
        endpoint = root + "/catalog?q=" + encoded.get() +
                   "&page=" + std::to_string(request.offset / request.limit + 1) +
                   "&size=" + std::to_string(request.limit);
    }
    long timeoutMs = 30000;
    if (!download) {
        const auto remaining =
            std::get<SearchRequest>(operation).deadline - SearchRequest::Clock::now();
        // libcurl interprets zero as unlimited, not as an expired deadline.
        timeoutMs = std::chrono::ceil<std::chrono::milliseconds>(remaining).count();
        if (timeoutMs <= 0)
            return std::unexpected(kTimeout);
    }
    Response body{user, download ? download->limit : kMaxFeed};
    if (curl_easy_setopt(handle, CURLOPT_URL, endpoint.c_str()) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_PROTOCOLS_STR, local ? "http" : "https") != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 0L) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_PROXY, "") != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_TIMEOUT_MS, timeoutMs) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_HTTPAUTH, static_cast<long>(CURLAUTH_BASIC)) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_USERNAME, user) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_PASSWORD, password) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, receive) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_WRITEDATA, &body) != CURLE_OK) {
        return std::unexpected(kNetworkError);
    }
    const auto* search = std::get_if<SearchRequest>(&operation);
    auto deadline =
        search ? search->deadline : std::chrono::steady_clock::now() + std::chrono::seconds(30);
    const auto transfer = RoutedRequest("grimmory").send(
        handle, search ? search->stop : std::stop_token{}, deadline, {}, endpoint);
    if (search && search->stop.stop_requested())
        return std::unexpected(kCancelled);
    if (transfer == CURLE_OPERATION_TIMEDOUT)
        return std::unexpected(kTimeout);
    if (transfer != CURLE_OK) {
        if (download && body.overflow) {
            return std::unexpected(Failure{"download_too_large", "Book exceeds --max-bytes."});
        }
        return std::unexpected(kNetworkError);
    }
    long status = 0;
    curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status);
    if (status == 401 || status == 403) {
        return std::unexpected(
            Failure{"authentication_failed",
                    "Check the dedicated Grimmory OPDS account and library access."});
    }
    if (download && status == 404) {
        return std::unexpected(Failure{"not_found", "Check the Grimmory book ID."});
    }
    if (status != 200) {
        return std::unexpected(kNetworkError);
    }
    if (download) {
        char* type = nullptr;
        curl_easy_getinfo(handle, CURLINFO_CONTENT_TYPE, &type);
        std::string_view mime = type ? type : "";
        mime = mime.substr(0, mime.find(';'));
        if (body.data.empty() || (mime != "application/octet-stream" &&
                                  mime != "application/epub+zip" && mime != "application/pdf")) {
            return std::unexpected(
                Failure{"invalid_download", "Expected a nonempty book response."});
        }
    }
    return body;
}

Outcome<CatalogPage> parseCatalog(const std::string& body, const std::string& root,
                                  const char* user, const SearchRequest& request,
                                  std::unordered_map<std::string, std::string>* isbns = nullptr) {
    pugi::xml_document doc;
    if (!doc.load_buffer(body.data(), body.size(), pugi::parse_default, pugi::encoding_utf8)) {
        return std::unexpected(kFeedError);
    }
    const auto feed = doc.document_element();
    if (std::string_view(feed.name()) != "feed" ||
        std::string_view(feed.attribute("xmlns").value()) != "http://www.w3.org/2005/Atom") {
        return std::unexpected(kFeedError);
    }
    CatalogPage page;
    std::size_t index = 0;
    for (auto entry : feed.children("entry")) {
        if (request.stop.stop_requested())
            return std::unexpected(kCancelled);
        if (index++ < request.offset % request.limit) {
            continue;
        }
        const std::string_view id = entry.child_value("id");
        const std::string_view title = entry.child_value("title");
        if (id.empty() || title.empty() || title.size() > 4096 || index > request.limit) {
            return std::unexpected(kFeedError);
        }
        CatalogBook book{bookId(root, user, id), std::string(title), {}};
        constexpr std::string_view prefix = "urn:booklore:book:";
        if (id.starts_with(prefix) && validBookId(id.substr(prefix.size()))) {
            book.providerId = id.substr(prefix.size());
        }
        std::string isbn;
        for (auto identifier : entry.children("dc:identifier")) {
            const auto ns =
                identifier.attribute("xmlns:dc")
                    .as_string(
                        entry.attribute("xmlns:dc").as_string(feed.attribute("xmlns:dc").value()));
            if (std::string_view(ns) == "http://purl.org/dc/elements/1.1/") {
                const char* raw = identifier.child_value();
                if (book.doi.empty())
                    book.doi = normalizedDoi(raw);
                if (isbn.empty())
                    isbn = canonicalIsbn(raw);
                if (!book.doi.empty() && !isbn.empty())
                    break;
            }
        }
        if (isbns && !isbn.empty())
            (*isbns)[book.hitId] = std::move(isbn);
        for (auto author : entry.children("author")) {
            std::string_view name = author.child_value("name");
            if (!name.empty() && name.size() <= 512) {
                book.authors.emplace_back(name);
            }
            if (book.authors.size() == 10) {
                break;
            }
        }
        page.books.push_back(std::move(book));
    }
    // Never fetch a feed-supplied URL, even for pagination.
    page.hasMore = !page.books.empty() && feed.find_child_by_attribute("link", "rel", "next");
    return page;
}

bool saveSnapshot(const fs::path& directory, const CatalogBook& book, std::string_view isbn = {}) {
    Json obj{{"hit_id", book.hitId}, {"title", book.title}, {"authors", book.authors}};
    if (!book.providerId.empty())
        obj["provider_id"] = book.providerId;
    if (!book.doi.empty())
        obj["doi"] = book.doi;
    if (!isbn.empty())
        obj["isbn"] = isbn;
    const auto data = obj.dump();
    return platform::StagedFile(directory, ".book-", data)
        .replace(directory / (book.hitId.substr(kPrefix.size()) + ".json"));
}

std::string toLowerAscii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (unsigned char c : text)
        out += static_cast<char>(std::tolower(c));
    return out;
}

std::vector<std::string> queryWords(std::string_view query) {
    std::vector<std::string> words;
    std::size_t pos = 0;
    while (pos < query.size()) {
        const auto start = query.find_first_not_of(" \t\r\n", pos);
        if (start == query.npos)
            break;
        const auto end = query.find_first_of(" \t\r\n", start);
        words.push_back(toLowerAscii(query.substr(start, end == query.npos ? end : end - start)));
        pos = end == query.npos ? query.size() : end;
    }
    return words;
}

Outcome<std::optional<CatalogPage>> searchSnapshots(const fs::path& directory,
                                                    const SearchRequest& request) {
    std::error_code error;
    if (directory.empty() || !fs::is_directory(fs::symlink_status(directory, error)) || error)
        return std::optional<CatalogPage>{};
    const auto words = queryWords(request.query);
    if (words.empty())
        return std::optional<CatalogPage>{};
    std::vector<CatalogBook> matches;
    bool sawSnapshot = false;
    for (const auto& entry : fs::directory_iterator(directory, error)) {
        if (request.stop.stop_requested())
            return std::unexpected(kCancelled);
        if (request.expired())
            return std::unexpected(kTimeout);
        std::error_code entryError;
        const auto status = fs::symlink_status(entry.path(), entryError);
        if (entryError || !fs::is_regular_file(status) || entry.path().extension() != ".json")
            continue;
        const auto stem = entry.path().stem().string();
        if (stem.size() != 64 || stem.find_first_not_of("0123456789abcdef") != stem.npos)
            continue;
        if (fs::file_size(entry.path(), entryError) > 65536 || entryError)
            continue;
        std::ifstream stream(entry.path());
        const auto data = Json::parse(stream, nullptr, false);
        if (!data.is_object() || !data.contains("hit_id") || !data.at("hit_id").is_string() ||
            !data.contains("title") || !data.at("title").is_string() ||
            !data.contains("authors") || !data.at("authors").is_array() ||
            !std::ranges::all_of(data.at("authors"), &Json::is_string))
            continue;
        const auto hitId = data.at("hit_id").get<std::string>();
        const auto title = data.at("title").get<std::string>();
        if (hitId != std::string(kPrefix) + stem || title.empty() || title.size() > 4096)
            continue;
        std::vector<std::string> authors;
        for (const auto& a : data.at("authors")) {
            const auto& name = a.get_ref<const std::string&>();
            if (!name.empty() && name.size() <= 512 && authors.size() < 10)
                authors.push_back(name);
        }
        sawSnapshot = true;
        CatalogBook book{hitId, title, std::move(authors)};
        if (const auto it = data.find("provider_id");
            it != data.end() && it->is_string() && validBookId(it->get_ref<const std::string&>()))
            book.providerId = it->get<std::string>();
        if (const auto it = data.find("doi"); it != data.end() && it->is_string())
            book.doi = it->get<std::string>();
        std::string isbn;
        if (const auto it = data.find("isbn"); it != data.end() && it->is_string())
            isbn = it->get<std::string>();
        std::string haystack = toLowerAscii(book.title);
        for (const auto& author : book.authors) {
            haystack += '\n';
            haystack += toLowerAscii(author);
        }
        if (!book.doi.empty()) {
            haystack += '\n';
            haystack += toLowerAscii(book.doi);
        }
        if (!isbn.empty()) {
            haystack += '\n';
            haystack += toLowerAscii(isbn);
        }
        if (std::ranges::all_of(words,
                                [&](const std::string& word) { return haystack.contains(word); }))
            matches.push_back(std::move(book));
    }
    if (!sawSnapshot)
        return std::optional<CatalogPage>{};
    std::ranges::sort(matches, [](const CatalogBook& a, const CatalogBook& b) {
        return std::tie(a.title, a.hitId) < std::tie(b.title, b.hitId);
    });
    CatalogPage page;
    const auto begin = std::min(request.offset, matches.size());
    const auto end = std::min(begin + request.limit, matches.size());
    page.books.assign(std::make_move_iterator(matches.begin() + static_cast<std::ptrdiff_t>(begin)),
                      std::make_move_iterator(matches.begin() + static_cast<std::ptrdiff_t>(end)));
    page.hasMore = end < matches.size();
    return std::optional<CatalogPage>{std::move(page)};
}
} // namespace

Outcome<std::size_t> downloadGrimmory(const GrimmoryPolicy& policy, std::string_view id,
                                      const fs::path& destination, std::size_t limit) {
    if (!validBookId(id) || destination.filename().empty() || !limit || limit > kDownloadLimit) {
        return std::unexpected(
            Failure{"invalid_input",
                    "Use a positive Grimmory book ID, output filename and 1..67108864 bytes."});
    }
    constexpr Failure exists{"output_exists", "Choose a new --output path."};
    constexpr Failure io{"output_error", "Check the output directory, permissions and free space."};
    std::error_code error;
    if (const auto status = fs::symlink_status(destination, error); fs::exists(status))
        return std::unexpected(exists);
    else if (status.type() != fs::file_type::not_found)
        return std::unexpected(io);
    auto response = fetch(policy, Acquisition{id, limit});
    if (!response)
        return std::unexpected(response.error());
    const auto& data = response->data;

    // Publish a complete private file without replacing a concurrently created destination.
    using enum platform::StagedFile::Created;
    auto directory = destination.parent_path();
    if (directory.empty())
        directory = ".";
    switch (platform::StagedFile(directory, ".paperbridge-", data).create(destination)) {
        case Exists:
            return std::unexpected(exists);
        case No:
            return std::unexpected(io);
        case Yes:
            break;
    }
    return data.size();
}

Outcome<CatalogPage> searchGrimmory(const GrimmoryPolicy& policy, const SearchRequest& request) {
    if (request.limit == 0 || request.limit > 50 || request.offset > 1000000 ||
        request.query.find_first_not_of(" \t\r\n") == request.query.npos ||
        request.query.size() > 2048) {
        return std::unexpected(Failure{"invalid_input", "Check the query, limit and offset."});
    }
    auto body = fetch(policy, request);
    if (!body) {
        const std::string_view code = body.error().code;
        if (code == "source_unavailable" || code == "timeout" || code == "provider_disabled") {
            auto cached = searchSnapshots(policy.snapshots, request);
            if (!cached)
                return std::unexpected(cached.error());
            if (*cached)
                return std::move(**cached);
        }
        return std::unexpected(body.error());
    }
    std::unordered_map<std::string, std::string> isbns;
    auto page = parseCatalog(body->data, policy.root, body->username.c_str(), request, &isbns);
    if (request.expired())
        return std::unexpected(kTimeout);
    if (!page || policy.snapshots.empty() || page->books.empty()) {
        return page;
    }
    std::error_code error;
    fs::create_directories(policy.snapshots, error);
    if (error || !fs::is_directory(fs::symlink_status(policy.snapshots, error))) {
        return std::unexpected(kSnapshotError);
    }
    for (const auto& book : page->books) {
        const auto it = isbns.find(book.hitId);
        const std::string_view isbn = it == isbns.end() ? std::string_view{} : it->second;
        if (!saveSnapshot(policy.snapshots, book, isbn)) {
            return std::unexpected(kSnapshotError);
        }
    }
    return page;
}

Outcome<CatalogBook> openGrimmory(const GrimmoryPolicy& policy, const std::string& hitId) {
    if (!hitId.starts_with(kPrefix) || hitId.size() != kPrefix.size() + 64 ||
        hitId.find_first_not_of("0123456789abcdef", kPrefix.size()) != hitId.npos) {
        return std::unexpected(
            Failure{"invalid_input", "Use a Grimmory hit_id returned by search."});
    }
    const auto path = policy.snapshots / (hitId.substr(kPrefix.size()) + ".json");
    std::error_code error;
    if (policy.snapshots.empty() ||
        !fs::is_directory(fs::symlink_status(policy.snapshots, error)) ||
        !fs::is_regular_file(fs::symlink_status(path, error)) ||
        fs::file_size(path, error) > 65536) {
        return std::unexpected(
            Failure{"not_found", "Configure grimmory_snapshot_dir and repeat the search."});
    }
    std::ifstream stream(path);
    const auto data = Json::parse(stream, nullptr, false);
    if (!data.is_object() || !data.contains("hit_id") || data.at("hit_id") != hitId ||
        !data.contains("title") || !data.at("title").is_string() || !data.contains("authors") ||
        !data.at("authors").is_array() ||
        !std::ranges::all_of(data.at("authors"), &Json::is_string)) {
        return std::unexpected(kSnapshotError);
    }
    CatalogBook book{hitId, data.at("title").get<std::string>(),
                     data.at("authors").get<std::vector<std::string>>()};
    if (const auto it = data.find("provider_id"); it != data.end() && it->is_string())
        book.providerId = it->get<std::string>();
    if (const auto it = data.find("doi"); it != data.end() && it->is_string())
        book.doi = it->get<std::string>();
    return book;
}
} // namespace paperbridge
