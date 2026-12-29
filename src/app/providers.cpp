#include <nlohmann/json.hpp>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include "transfer.hpp"
#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/platform.hpp>
#include <paperbridge/app/policy.hpp>
#include <paperbridge/app/providers.hpp>
#include <paperbridge/app/settings.hpp>

namespace paperbridge {
namespace {
using Clock = std::chrono::steady_clock;
constexpr ProviderAdapter registry[] = {
    {Provider::Crossref, "crossref", "https://api.crossref.org", bibliographicWindow},
    {Provider::OpenAlex, "openalex", "https://api.openalex.org", bibliographicWindow},
    {Provider::Arxiv, "arxiv", "https://export.arxiv.org", scholarlyWindow},
    {Provider::Dblp, "dblp", "https://dblp.org", scholarlyWindow},
    {Provider::OpenReview, "openreview", "https://api2.openreview.net", scholarlyWindow},
    {Provider::HuggingFace, "hugging_face", "https://huggingface.co/api", scholarlyWindow},
    {Provider::EuropePmc, "europe_pmc", "https://www.ebi.ac.uk/europepmc/webservices/rest",
     catalogWindow},
    {Provider::Pubmed, "pubmed", "https://eutils.ncbi.nlm.nih.gov/entrez/eutils", catalogWindow},
    {Provider::OpenLibrary, "openlibrary", "https://openlibrary.org", catalogWindow},
    {Provider::SemanticScholar, "semantic_scholar", "https://api.semanticscholar.org/graph/v1",
     keyedWindow, ProviderAuth::ApiKey, "semantic_scholar_api_key"},
    {Provider::Core, "core", "https://api.core.ac.uk/v3", keyedWindow, ProviderAuth::Bearer,
     "core_api_key"},
    {Provider::Ads, "ads", "https://api.adsabs.harvard.edu/v1", keyedWindow, ProviderAuth::Bearer,
     "ads_api_token"},
    {Provider::ScholarApi, "scholarapi", "https://scholarapi.net/api/v1", keyedWindow,
     ProviderAuth::ApiKey, "scholarapi_key"}};
constexpr ProviderAdapter unpaywall{Provider::Unpaywall, "unpaywall",
                                    "https://api.unpaywall.org/v2", nullptr};
constexpr ProviderAdapter npm{Provider::Npm, "npm", "https://registry.npmjs.org", nullptr};
constexpr Failure disabled{"provider_disabled",
                           "Set allow_providers = true in config.toml to use external sources."};
constexpr Failure unavailable{"provider_unavailable", "Provider request failed. Retry later."};
constexpr Failure invalid{"invalid_response", "Expected bounded provider JSON."};

bool isFixtureMode() noexcept {
    return std::getenv("PAPERBRIDGE_PROVIDER_FIXTURE_PORT") != nullptr;
}

std::string mirrorEnvName(Provider source) {
    std::string env = "PAPERBRIDGE_MIRROR_";
    for (const char c : std::string_view(adapter(source).name))
        env += c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
    return env;
}

bool hasProviderMirror(Provider source) {
    const auto env = mirrorEnvName(source);
    const auto* mirror = std::getenv(env.c_str());
    return mirror != nullptr && *mirror != '\0';
}

bool isLoopbackMirror(std::string_view url) {
    std::string_view rest;
    if (url.starts_with("http://127.0.0.1:"))
        rest = url.substr(std::string_view("http://127.0.0.1:").size());
    else if (url.starts_with("http://[::1]:"))
        rest = url.substr(std::string_view("http://[::1]:").size());
    else
        return false;
    const auto slash = rest.find('/');
    const auto portPart = slash == rest.npos ? rest : rest.substr(0, slash);
    if (portPart.empty() || portPart.front() == '0')
        return false;
    unsigned port{};
    const auto [end, ec] =
        std::from_chars(portPart.data(), portPart.data() + portPart.size(), port);
    return ec == std::errc{} && end == portPart.data() + portPart.size() && port > 0 &&
           port <= 65535;
}

Outcome<std::string> validateMirrorUrl(std::string_view raw) {
    std::string url(raw);
    if (url.empty() || url.size() > 2048 ||
        std::ranges::any_of(url, [](unsigned char c) { return c <= 0x20 || c >= 0x7F; }) ||
        url.contains('\\') || url.contains('?') || url.contains('#') || url.contains("/../") ||
        url.ends_with("/.."))
        return std::unexpected(
            Failure{"invalid_configuration",
                    "Provider mirror URL must be an HTTPS or loopback HTTP origin without "
                    "query, fragment, or whitespace."});
    while (url.ends_with('/'))
        url.pop_back();
    if (!isHttpsEndpoint(url) && !isLoopbackMirror(url))
        return std::unexpected(
            Failure{"invalid_configuration",
                    "Provider mirror URL must be an HTTPS endpoint or http://127.0.0.1:<port> "
                    "or http://[::1]:<port>."});
    return url;
}

Outcome<std::string> origin(Provider source) {
    if (!permitted(Permission::Providers))
        return std::unexpected(disabled);
    if (const auto* fixture = std::getenv("PAPERBRIDGE_PROVIDER_FIXTURE_PORT")) {
        std::string_view value = fixture;
        unsigned port{};
        auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), port);
        if (ec != std::errc{} || end != value.data() + value.size() || !port || port > 65535)
            return std::unexpected(
                Failure{"invalid_configuration", "Expected a numeric provider fixture port."});
        return "http://127.0.0.1:" + std::to_string(port) + "/" + adapter(source).name;
    }
    const auto env = mirrorEnvName(source);
    if (const auto* mirror = std::getenv(env.c_str()); mirror && *mirror != '\0')
        return validateMirrorUrl(mirror);
    return adapter(source).origin;
}

struct Response {
    std::string body;
    size_t limit;
    CURL* handle = nullptr;
    bool reserved = false;
    bool overflow = false;
};
size_t receive(char* bytes, size_t size, size_t count, void* context) noexcept {
    auto& response = *static_cast<Response*>(context);
    auto& body = response.body;
    if (size != 1 || count > response.limit - body.size()) {
        response.overflow = true;
        return 0;
    }
    try {
        if (!response.reserved && response.handle) {
            response.reserved = true;
            curl_off_t cl = -1;
            if (curl_easy_getinfo(response.handle, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &cl) ==
                    CURLE_OK &&
                cl > 0)
                body.reserve(std::min<std::size_t>(static_cast<std::size_t>(cl), response.limit));
        }
        body.append(bytes, count);
        return count;
    } catch (...) {
        return 0;
    }
}
} // namespace

Outcome<void> checkProviderAccess(Provider source) {
    if (auto base = origin(source); !base)
        return std::unexpected(base.error());
    return {};
}
std::span<const ProviderAdapter> providerAdapters() {
    return registry;
}
const ProviderAdapter& adapter(Provider source) {
    if (source == Provider::Unpaywall)
        return unpaywall;
    if (source == Provider::Npm)
        return npm;
    auto found = std::ranges::find(registry, source, &ProviderAdapter::source);
    if (found == std::end(registry))
        throw std::logic_error("Unregistered provider");
    return *found;
}
std::optional<Provider> providerByName(std::string_view name) {
    if (name == "oa" || name == "open_alex")
        name = "openalex";
    if (name == "or" || name == "open_review")
        name = "openreview";
    if (name == "hf" || name == "huggingface")
        name = "hugging_face";
    if (name == "ol" || name == "open_library")
        name = "openlibrary";
    if (name == "europepmc" || name == "epmc")
        name = "europe_pmc";
    if (name == "pub_med" || name == "pm")
        name = "pubmed";
    if (name == "scholar_api" || name == "scholar" || name == "scolarapi")
        name = "scholarapi";
    if (name == "semanticscholar" || name == "s2")
        name = "semantic_scholar";
    if (name == "nasa_ads" || name == "nasaads")
        name = "ads";
    for (const auto& entry : registry)
        if (name == entry.name)
            return entry.source;
    return std::nullopt;
}

std::string encodeComponent(std::string_view value) {
    constexpr char digits[] = "0123456789ABCDEF";
    std::string result;
    result.reserve(value.size());
    for (unsigned char c : value) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~')
            result += c;
        else {
            result += '%';
            result += digits[c >> 4];
            result += digits[c & 15];
        }
    }
    return result;
}

namespace {
// Settings that some services take in the address. All are optional.
Outcome<std::string> identified(Provider source, std::string path, bool fixture,
                                std::string& credential) {
    auto add = [&](const char* parameter, const char* field) -> Outcome<std::string> {
        auto value = providerCredential(field, fixture);
        if (!value)
            return std::unexpected(Failure{"invalid_configuration", value.error()});
        if (!value->empty())
            path += (path.contains('?') ? "&" : "?") + std::string(parameter) + "=" +
                    encodeComponent(*value);
        return std::move(*value);
    };
    if (source == Provider::OpenAlex || source == Provider::Pubmed) {
        auto key = add("api_key", source == Provider::Pubmed ? "ncbi_api_key" : "openalex_api_key");
        if (!key)
            return key;
        credential = std::move(*key);
    }
    if (source == Provider::OpenAlex)
        if (auto email = add("mailto", "unpaywall_email"); !email)
            return email;
    return path;
}

Outcome<std::string> providerKey(Provider source, bool fixture) {
    auto key = providerCredential(adapter(source).credential, fixture);
    if (!key)
        return std::unexpected(Failure{"invalid_configuration", key.error()});
    if (key->empty())
        return std::unexpected(Failure{"missing_api_key", "Configure a key for this provider."});
    if (key->size() > 512 ||
        !std::ranges::all_of(*key, [](unsigned char c) { return c >= 33 && c <= 126; }))
        return std::unexpected(
            Failure{"invalid_api_key", "Check the selected provider credential."});
    return std::move(*key);
}

std::string responseHeader(CURL* handle, const char* name) {
    curl_header* value = nullptr;
    if (curl_easy_header(handle, name, 0, CURLH_HEADER, -1, &value) != CURLHE_OK || !value ||
        !value->value)
        return {};
    return value->value;
}

std::chrono::seconds parseRetryAfter(CURL* handle) {
    using namespace std::chrono_literals;
    const auto raw = responseHeader(handle, "Retry-After");
    if (raw.empty())
        return 30s;
    unsigned long long seconds{};
    auto [end, ec] = std::from_chars(raw.data(), raw.data() + raw.size(), seconds);
    if (ec == std::errc::result_out_of_range && end == raw.data() + raw.size())
        return 300s;
    if (ec == std::errc{} && end == raw.data() + raw.size())
        return std::chrono::seconds(std::clamp<unsigned long long>(seconds, 5, 300));
    const auto until = curl_getdate(raw.c_str(), nullptr);
    if (until != -1)
        return std::chrono::seconds(std::clamp<std::time_t>(until - std::time(nullptr), 5, 300));
    return 30s;
}

struct CachedResponse {
    std::int64_t cachedAt = 0;
    std::string body;
};

std::int64_t unixNowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::int64_t cacheTtlSeconds(Provider source, std::string_view path) {
    if (source == Provider::Unpaywall)
        return 7 * 86400;
    if ((source == Provider::Crossref || source == Provider::OpenAlex) &&
        path.starts_with("/works/"))
        return 7 * 86400;
    return 3600;
}

std::filesystem::path responseCachePath(std::string_view providerName, std::string_view path) {
    const auto base = platform::dataBase();
    if (base.empty())
        return {};
    const auto key = contentHash(std::string(providerName) + "\n" + std::string(path));
    if (key.size() < 2)
        return {};
    return base / "paperbridge/cache" / key.substr(0, 2) / (key + ".json");
}

bool safeCacheDirs(const std::filesystem::path& file) {
    const auto shard = file.parent_path();
    const auto cacheRoot = shard.parent_path();
    const auto appRoot = cacheRoot.parent_path();
    return !platform::isLink(appRoot) && !platform::isLink(cacheRoot) && !platform::isLink(shard);
}

std::optional<CachedResponse> readResponseCache(const std::filesystem::path& file) {
    namespace fs = std::filesystem;
    if (!safeCacheDirs(file))
        return std::nullopt;
    std::error_code ec;
    const auto status = fs::symlink_status(file, ec);
    if (ec || !fs::is_regular_file(status))
        return std::nullopt;
    const auto size = fs::file_size(file, ec);
    if (ec || size == 0 || size > 8uz * 1024 * 1024)
        return std::nullopt;
    std::ifstream stream(file, std::ios::binary);
    if (!stream)
        return std::nullopt;
    const auto parsed = nlohmann::json::parse(stream, nullptr, false);
    if (!parsed.is_object() || !parsed.contains("cached_at") || !parsed.contains("body") ||
        !parsed.at("cached_at").is_number_integer() || !parsed.at("body").is_string())
        return std::nullopt;
    if (parsed.at("cached_at").is_number_unsigned() &&
        parsed.at("cached_at").get<std::uint64_t>() >
            static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        return std::nullopt;
    const auto ts = parsed.at("cached_at").get<std::int64_t>();
    if (ts <= 0)
        return std::nullopt;
    return CachedResponse{ts, parsed.at("body").get<std::string>()};
}

void writeResponseCache(const std::filesystem::path& file, std::string_view body) {
    namespace fs = std::filesystem;
    if (file.empty() || body.empty() || body.size() > 4uz * 1024 * 1024)
        return;
    try {
        std::error_code ec;
        const auto dir = file.parent_path();
        if (!safeCacheDirs(file))
            return;
        fs::create_directories(dir, ec);
        if (ec || !safeCacheDirs(file))
            return;
        const auto payload = nlohmann::json{{"cached_at", unixNowSeconds()}, {"body", body}}.dump();
        static_cast<void>(platform::StagedFile(dir, ".cache-", payload).replace(file));
        // Opportunistic per-shard cap (max 16 entries per shard -> <= 4096 files total)
        std::vector<std::pair<fs::file_time_type, fs::path>> entries;
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (ec)
                break;
            std::error_code itemEc;
            if (!fs::is_regular_file(fs::symlink_status(entry.path(), itemEc)) || itemEc)
                continue;
            const auto mtime = fs::last_write_time(entry.path(), itemEc);
            if (!itemEc)
                entries.emplace_back(mtime, entry.path());
        }
        if (entries.size() > 16) {
            std::ranges::sort(entries);
            for (std::size_t i = 0; i + 16 < entries.size(); ++i)
                fs::remove(entries[i].second, ec);
        }
    } catch (...) {
    }
}

bool isStaleFallbackError(std::string_view code) {
    return code == "provider_disabled" || code == "provider_unavailable" || code == "timeout" ||
           code == "provider_circuit_open" || code == "rate_limited" || code == "bot_challenge" ||
           code == "html_interstitial";
}

Outcome<std::string> fetchNetwork(Provider source, const std::string& path, ProviderBudget budget,
                                  const std::string& post, std::string& credential, bool pdf) {
    auto base = origin(source);
    if (!base)
        return std::unexpected(base.error());
    const bool fixture = isFixtureMode();
    const auto& entry = adapter(source);
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(nullptr,
                                                                        curl_slist_free_all);
    if (entry.auth != ProviderAuth::None) {
        auto key = providerKey(source, fixture);
        if (!key)
            return std::unexpected(key.error());
        credential = std::move(*key);
        auto prefix = entry.auth == ProviderAuth::Bearer ? "Authorization: Bearer " : "X-API-Key: ";
        headers.reset(curl_slist_append(nullptr, (prefix + credential).c_str()));
        if (!headers)
            return std::unexpected(unavailable);
    }
    if (!post.empty() && (source != Provider::Core || path != "/search/works" || !headers ||
                          !curl_slist_append(headers.get(), "Content-Type: application/json")))
        return std::unexpected(invalid);
    const auto full = identified(source, path, fixture, credential);
    if (!full)
        return std::unexpected(full.error());
    auto ms = std::chrono::ceil<std::chrono::milliseconds>(budget.deadline - Clock::now()).count();
    if (ms <= 0)
        return std::unexpected(kTimeout);
    const bool mirrored = !fixture && hasProviderMirror(source);
    const auto url = pdf && !fixture && !mirrored ? "https://arxiv.org" + path : *base + *full;
    if (RoutedRequest::originOpen(url))
        return std::unexpected(
            Failure{"provider_circuit_open",
                    "Provider temporarily backed off after repeated failures or rate limits."});
    const long connectMs = static_cast<long>(std::min<long long>(ms, 2000LL));
    const auto proxy = configuredProxy();
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> client(curl_easy_init(), curl_easy_cleanup);
    auto* handle = client.get();
    Response response{{}, (pdf ? 64uz : 4uz) * 1024 * 1024, handle};
    if (!handle || curl_easy_setopt(handle, CURLOPT_URL, url.c_str()) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_HTTPHEADER, headers.get()) != CURLE_OK ||
        (!post.empty() && curl_easy_setopt(handle, CURLOPT_POSTFIELDS, post.c_str()) != CURLE_OK) ||
        curl_easy_setopt(handle, CURLOPT_PROXY, proxy.c_str()) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 0L) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_USERAGENT, "paperbridge-cpp/0.1") != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT_MS, connectMs) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_TIMEOUT_MS, static_cast<long>(ms)) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, receive) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_WRITEDATA, &response) != CURLE_OK)
        return std::unexpected(unavailable);
    auto status = RoutedRequest(entry.name).send(handle, budget.stop, budget.deadline, {}, url);
    if (budget.stop.stop_requested())
        return std::unexpected(kCancelled);
    if (status == CURLE_OPERATION_TIMEDOUT || Clock::now() >= budget.deadline) {
        if (status == CURLE_OPERATION_TIMEDOUT)
            RoutedRequest::recordFailure(url, std::chrono::seconds(60), false);
        return std::unexpected(kTimeout);
    }
    if (pdf && response.overflow)
        return std::unexpected(Failure{"pdf_too_large", "arXiv PDF exceeds 64 MiB."});
    long code = 0;
    if (status != CURLE_OK || curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &code) != CURLE_OK) {
        RoutedRequest::recordFailure(url, std::chrono::seconds(60), false);
        return std::unexpected(unavailable);
    }
    char* mime = nullptr;
    const std::string_view contentType =
        (curl_easy_getinfo(handle, CURLINFO_CONTENT_TYPE, &mime) == CURLE_OK && mime)
            ? std::string_view(mime)
            : std::string_view{};
    const bool cfMitigated = !responseHeader(handle, "cf-mitigated").empty();
    if (code == 429) {
        RoutedRequest::recordFailure(url, parseRetryAfter(handle), true);
        return std::unexpected(
            Failure{"rate_limited", "Provider rate limit reached. Retry later."});
    }
    if (code == 503) {
        RoutedRequest::recordFailure(url, parseRetryAfter(handle), true);
        if (auto challenge = detectInterstitial(code, contentType, response.body, cfMitigated))
            return std::unexpected(*challenge);
        return std::unexpected(unavailable);
    }
    if (code == 403) {
        if (auto challenge = detectInterstitial(code, contentType, response.body, cfMitigated)) {
            RoutedRequest::recordFailure(url, parseRetryAfter(handle), true);
            return std::unexpected(*challenge);
        }
        return std::unexpected(
            Failure{"authorization_failed", "Check the selected provider's access permissions."});
    }
    if (code == 401)
        return std::unexpected(
            Failure{"authorization_failed", "Check the selected provider's access permissions."});
    if (code == 404)
        return std::unexpected(Failure{"not_found", "No matching provider record."});
    if (code == 400)
        return std::unexpected(
            Failure{"request_rejected", "The provider did not accept the request."});
    if (code >= 500 && code < 600) {
        RoutedRequest::recordFailure(url, std::chrono::seconds(60), false);
        return std::unexpected(unavailable);
    }
    if (code != 200)
        return std::unexpected(unavailable);
    if (auto interstitial = detectInterstitial(code, contentType, response.body, cfMitigated)) {
        RoutedRequest::recordFailure(url, std::chrono::seconds(60), true);
        return std::unexpected(*interstitial);
    }
    RoutedRequest::recordSuccess(url);
    if (pdf) {
        if (contentType.empty() ||
            contentType.substr(0, contentType.find(';')) != "application/pdf" ||
            !response.body.starts_with("%PDF-"))
            return std::unexpected(Failure{"invalid_response", "Expected an arXiv PDF."});
    }
    return std::move(response.body);
}

Outcome<std::string> fetch(Provider source, const std::string& path, ProviderBudget budget,
                           const std::string& post, std::string& credential, bool pdf = false) {
    if (!path.starts_with('/') || path.contains('\0'))
        return std::unexpected(invalid);
    if (budget.stop.stop_requested())
        return std::unexpected(kCancelled);
    const bool useCache = post.empty() && !pdf &&
                          std::getenv("PAPERBRIDGE_PROVIDER_FIXTURE_PORT") == nullptr &&
                          (permitted(Permission::Providers) || offlineMode());
    std::filesystem::path cachePath;
    std::optional<std::string> staleBody;
    if (useCache) {
        cachePath = responseCachePath(adapter(source).name, path);
        if (!cachePath.empty()) {
            if (auto cached = readResponseCache(cachePath)) {
                const auto now = unixNowSeconds();
                if (now >= cached->cachedAt &&
                    now - cached->cachedAt <= cacheTtlSeconds(source, path))
                    return std::move(cached->body);
                staleBody = std::move(cached->body);
            }
        }
    }
    auto result = fetchNetwork(source, path, budget, post, credential, pdf);
    if (result) {
        const bool leaksCredential = !credential.empty() && result->contains(credential);
        if (useCache && !cachePath.empty() && !result->empty() && !leaksCredential)
            writeResponseCache(cachePath, *result);
        return result;
    }
    if (staleBody && isStaleFallbackError(result.error().code))
        return std::move(*staleBody);
    return result;
}

} // namespace
Outcome<std::string> arxivPdf(const std::string& id, ProviderBudget budget) {
    if (id.empty() || arxivId(id) != id)
        return std::unexpected(invalid);
    std::string unused;
    return fetch(Provider::Arxiv, "/pdf/" + id, budget, {}, unused, true);
}

Outcome<void> checkProviderKey(Provider source) {
    const auto base = origin(source);
    if (!base)
        return std::unexpected(base.error());
    if (adapter(source).auth == ProviderAuth::None)
        return {};
    if (const auto key = providerKey(source, isFixtureMode()); !key)
        return std::unexpected(key.error());
    return {};
}

Outcome<std::string> providerBody(Provider source, const std::string& path, ProviderBudget budget) {
    if (adapter(source).auth != ProviderAuth::None)
        return std::unexpected(invalid);
    std::string unused;
    return fetch(source, path, budget, {}, unused);
}
Outcome<nlohmann::json> providerJson(Provider source, const std::string& path,
                                     ProviderBudget budget, const std::string& post) try {
    std::string credential;
    auto body = fetch(source, path, budget, post, credential);
    if (!body)
        return std::unexpected(body.error());
    auto response = nlohmann::json::parse(
        *body,
        [&](int depth, nlohmann::json::parse_event_t, nlohmann::json& value) {
            if (!credential.empty() && value.is_string() &&
                value.get_ref<const std::string&>().contains(credential))
                throw invalid;
            if (depth > 48)
                throw invalid;
            return true;
        },
        false);
    if (response.is_discarded())
        return std::unexpected(invalid);
    if (Clock::now() >= budget.deadline)
        return std::unexpected(kTimeout);
    return response;
} catch (Failure error) {
    return std::unexpected(error);
}
} // namespace paperbridge
