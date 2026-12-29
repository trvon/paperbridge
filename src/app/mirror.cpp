#include <nlohmann/json.hpp>
#include <paperbridge/app/mirror.hpp>

#include "pages.hpp"
#include "transfer.hpp"
#include <paperbridge/app/address.hpp>
#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/import.hpp>
#include <paperbridge/app/records.hpp>
#include <paperbridge/app/research.hpp>
#include <paperbridge/app/settings.hpp>
#include <paperbridge/app/yams.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>

#ifndef _WIN32
#include <netinet/in.h>
#include <sys/socket.h>
#endif

namespace paperbridge {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr Failure none{"not_found", "No open-access PDF is known for this paper."};
constexpr Failure unusable{"not_found", "The open-access link did not give a PDF."};

struct DownloadBody {
    std::string data;
    CURL* handle = nullptr;
    bool reserved = false;
};

size_t receive(char* bytes, size_t size, size_t count, void* target) noexcept {
    constexpr std::size_t kMaxBytes = 64 * 1024 * 1024;
    auto& state = *static_cast<DownloadBody*>(target);
    auto& body = state.data;
    if (size != 1 || count > kMaxBytes - body.size())
        return 0;
    try {
        if (!state.reserved && state.handle) {
            state.reserved = true;
            curl_off_t cl = -1;
            if (curl_easy_getinfo(state.handle, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &cl) ==
                    CURLE_OK &&
                cl > 0)
                body.reserve(std::min<std::size_t>(static_cast<std::size_t>(cl), kMaxBytes));
        }
        body.append(bytes, count);
        return count;
    } catch (...) {
        return 0;
    }
}

// A link from a search result must not reach the user's own network.
curl_socket_t openPublic(void*, curlsocktype, curl_sockaddr* address) {
    bool allowed = false;
    if (address->family == AF_INET) {
        sockaddr_in v4{};
        std::memcpy(&v4, &address->addr, sizeof(v4));
        std::array<unsigned char, 4> bytes{};
        std::memcpy(bytes.data(), &v4.sin_addr, bytes.size());
        allowed = publicAddress(bytes);
    } else if (address->family == AF_INET6) {
        // curl keeps the whole address behind the first member.
        sockaddr_in6 v6{};
        std::memcpy(&v6, static_cast<const void*>(&address->addr),
                    std::min<std::size_t>(address->addrlen, sizeof(v6)));
        std::array<unsigned char, 16> bytes{};
        std::memcpy(bytes.data(), &v6.sin6_addr, bytes.size());
        allowed = publicAddress(bytes);
    }
    return allowed ? socket(address->family, address->socktype, address->protocol)
                   : CURL_SOCKET_BAD;
}

Outcome<std::string> download(std::string url, const ProviderBudget& budget) {
    if (url.starts_with("http://"))
        url.insert(4, "s");
    if (!isHttpsEndpoint(url))
        return std::unexpected(none);
    // Tests send every service to one port of this computer.
    const char* fixture = std::getenv("PAPERBRIDGE_PROVIDER_FIXTURE_PORT");
    if (fixture)
        url = "http://127.0.0.1:" + std::string(fixture) + "/open_access/" + url.substr(8);
    const auto ms =
        std::chrono::ceil<std::chrono::milliseconds>(budget.deadline - Clock::now()).count();
    if (ms <= 0)
        return std::unexpected(kTimeout);
    const long connectMs = static_cast<long>(std::min<long long>(ms, 2000LL));
    const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> client(curl_easy_init(),
                                                                     curl_easy_cleanup);
    auto* handle = client.get();
    DownloadBody body{{}, handle, false};
    const char* schemes = fixture ? "http" : "https";
    if (!handle || curl_easy_setopt(handle, CURLOPT_URL, url.c_str()) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_PROTOCOLS_STR, schemes) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_REDIR_PROTOCOLS_STR, schemes) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 1L) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_MAXREDIRS, 5L) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_PROXY, "") != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_USERAGENT, "paperbridge-cpp/0.1") != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT_MS, connectMs) != CURLE_OK ||
        (!fixture &&
         curl_easy_setopt(handle, CURLOPT_OPENSOCKETFUNCTION, openPublic) != CURLE_OK) ||
        curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, receive) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_WRITEDATA, &body) != CURLE_OK)
        return std::unexpected(unusable);
    const auto result =
        RoutedRequest("open_access").send(handle, budget.stop, budget.deadline, {}, url);
    if (budget.stop.stop_requested())
        return std::unexpected(kCancelled);
    long status = 0;
    if (result != CURLE_OK ||
        curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status) != CURLE_OK || status != 200 ||
        !pages::pdfProblem(body.data).empty())
        return std::unexpected(result == CURLE_OPERATION_TIMEDOUT ? kTimeout : unusable);
    return std::move(body.data);
}

// arXiv asks programs to leave 3 seconds between requests.
Outcome<std::string> politeArxivPdf(const std::string& id, const ProviderBudget& budget) {
    static std::mutex mutex;
    static Clock::time_point next;
    std::unique_lock lock(mutex);
    std::condition_variable_any never;
    never.wait_until(lock, budget.stop, std::min(next, budget.deadline), [] { return false; });
    auto bytes = arxivPdf(id, budget);
    next = Clock::now() + 3s;
    return bytes;
}

std::string idString(const Json& hit, const char* key) {
    const auto ids = hit.find("ids");
    if (ids == hit.end() || !ids->is_object())
        return {};
    const auto it = ids->find(key);
    return (it != ids->end() && it->is_string()) ? it->get<std::string>() : std::string{};
}

std::string arxivOf(const Json& hit) {
    return arxivId(idString(hit, "arxiv"));
}

std::string pmcidOf(const Json& hit) {
    const auto raw = idString(hit, "pmcid");
    if (raw.size() < 4 || !raw.starts_with("PMC") ||
        raw.find_first_not_of("0123456789", 3) != raw.npos)
        return {};
    return raw;
}

std::string canonicalUrl(std::string url) {
    if (url.starts_with("http://"))
        url.insert(4, "s");
    return url;
}
} // namespace

bool mirrors() {
    const auto wanted = readSetting(*findSetting("paperseed_auto_download"));
    return wanted && wanted->value == "true" && permitted(Permission::Providers);
}

std::vector<Json> mirrorable(const Json& page) {
    std::vector<Json> found;
    for (const auto& hit : page.value("hits", Json::array())) {
        const auto& source = hit.at("source").get_ref<const std::string&>();
        if (source == "paperseed" || source == "research" || source == "grimmory" ||
            hit.at("access").value("cached", false))
            continue;
        if (hit.contains("oa_pdf_url") || !idString(hit, "doi").empty() ||
            !arxivOf(hit).empty() || !pmcidOf(hit).empty())
            found.push_back(hit);
    }
    return found;
}

Outcome<std::string> mirror(const LocalPolicy& policy, const Json& hit, ProviderBudget budget) try {
    const auto doi = normalizedDoi(idString(hit, "doi")), arxiv = arxivOf(hit);
    const auto pmcid = pmcidOf(hit);
    for (const auto& id : {doi, arxiv.empty() ? arxiv : "arxiv:" + arxiv})
        if (!id.empty())
            if (const auto known = findPaper(policy.corpus, id))
                return known->at("paper").at("metadata").at("id").get<std::string>();
    OpenCopy copy{.url = hit.value("oa_pdf_url", ""), .license = {}};
    // Some results have nothing but a link.
    if (!copy.url.empty())
        if (const auto stored = cachedPapers(policy.corpus, budget.stop))
            for (const auto& paper : *stored)
                if (paper.url == copy.url)
                    return paper.id;
    auto bytes =
        arxiv.empty() ? Outcome<std::string>(std::unexpected(none)) : politeArxivPdf(arxiv, budget);
    const std::string triedUrl = canonicalUrl(copy.url);
    if (bytes)
        copy = {}; // The link of the result was not used.
    else if (!copy.url.empty())
        bytes = download(copy.url, budget);
    if (!bytes && !doi.empty() && !budget.stop.stop_requested() && Clock::now() < budget.deadline) {
        std::size_t attempts = 0;
        for (auto& candidate : openAccessCopies(doi, budget)) {
            if (attempts >= 5)
                break;
            if (candidate.url.empty() || canonicalUrl(candidate.url) == triedUrl)
                continue;
            if (budget.stop.stop_requested() || Clock::now() >= budget.deadline)
                break;
            ++attempts;
            const ProviderBudget attemptBudget{budget.stop,
                                               std::min(Clock::now() + 15s, budget.deadline)};
            auto downloaded = download(candidate.url, attemptBudget);
            if (downloaded) {
                bytes = std::move(downloaded);
                copy = std::move(candidate);
                break;
            }
            bytes = std::move(downloaded);
            if (std::string_view(bytes.error().code) == "cancelled")
                break;
        }
    }
    if (!bytes && !pmcid.empty() && !budget.stop.stop_requested() &&
        Clock::now() < budget.deadline) {
        auto epmcUrl =
            "https://europepmc.org/backend/ptpmcrender.fcgi?accid=" + encodeComponent(pmcid) +
            "&blobtype=pdf";
        if (epmcUrl != triedUrl) {
            const ProviderBudget attemptBudget{budget.stop,
                                               std::min(Clock::now() + 15s, budget.deadline)};
            if (auto downloaded = download(epmcUrl, attemptBudget); downloaded) {
                bytes = std::move(downloaded);
                copy = {std::move(epmcUrl), {}};
            } else {
                bytes = std::move(downloaded);
            }
        }
    }
    if (!bytes)
        return std::unexpected(bytes.error());
    if (!pages::pdfProblem(*bytes).empty())
        return std::unexpected(unusable);

    ImportRequest request;
    request.bytes = std::move(*bytes);
    request.name = "paper.pdf";
    request.stop = budget.stop;
    auto& metadata = request.metadata;
    metadata["title"] = hit.at("title");
    // Without evidence, the license must not look like permission to share.
    metadata["license"] = copy.license.empty() ? "unknown" : licenseName(copy.license);
    if (!doi.empty())
        metadata["doi"] = doi;
    if (!arxiv.empty())
        metadata["arxiv_id"] = arxiv;
    if (!pmcid.empty())
        metadata["pmcid"] = pmcid;
    for (const auto* field : {"authors", "venue"})
        if (hit.contains(field))
            metadata[field] = hit.at(field);
    if (const auto year = hit.value("year", "");
        year.size() == 4 && year.find_first_not_of("0123456789") == year.npos)
        metadata["year"] = std::stoi(year);
    if (!copy.url.empty())
        metadata["source_url"] = copy.url;
    request.deadline = budget.deadline + 30s;
    auto saved = importPaper(policy.corpus, request);
    if (!saved && !budget.stop.stop_requested()) {
        // A PDF without readable text is still worth keeping.
        request.fulltext = false;
        request.deadline = budget.deadline + 30s;
        saved = importPaper(policy.corpus, request);
    }
    if (!saved)
        return std::unexpected(saved.error());
    indexStoredPaper(policy.corpus, saved->paper);
    auto id = saved->paper.at("metadata").at("id").get<std::string>();
    Json unused;
    copyToYams(policy.corpus, id, budget.stop, unused);
    return id;
} catch (const Json::exception&) {
    return std::unexpected(unusable);
}

Mirror::Mirror(const LocalPolicy& policy)
    : policy_(policy), worker_([this](const std::stop_token& stop) { run(stop); }) {}

void Mirror::add(std::vector<Json> hits) {
    const std::lock_guard lock(mutex_);
    for (auto& hit : hits)
        // Each result gets one try in the life of the server.
        if (waiting_.size() < 50 && seen_.size() < 10000 &&
            seen_.insert(hit.at("hit_id").get<std::string>()).second)
            waiting_.push_back(std::move(hit));
    changed_.notify_one();
}

void Mirror::run(const std::stop_token& stop) {
    std::unique_lock lock(mutex_);
    while (changed_.wait(lock, stop, [this] { return !waiting_.empty(); })) {
        const auto hit = std::move(waiting_.front());
        waiting_.pop_front();
        lock.unlock();
        try {
            static_cast<void>(mirror(policy_, hit, {stop, Clock::now() + 60s}));
        } catch (const std::exception&) {
            // The next result may still work.
        }
        lock.lock();
    }
}
} // namespace paperbridge
