#include <nlohmann/json.hpp>
#include <paperbridge/app/mirror.hpp>

#include "pages.hpp"
#include "transfer.hpp"
#include <paperbridge/app/address.hpp>
#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/import.hpp>
#include <paperbridge/app/platform.hpp>
#include <paperbridge/app/records.hpp>
#include <paperbridge/app/research.hpp>
#include <paperbridge/app/settings.hpp>
#include <paperbridge/app/yams.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <list>
#include <thread>
#include <unordered_map>
#include <unordered_set>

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

namespace fs = std::filesystem;
constexpr std::size_t kMaxQueueEntries = 1000;
constexpr int kMaxQueueAttempts = 5;

struct QueueEntry {
    std::string hitId;
    Json hit;
    std::string reason;
    int attempts = 1;
    std::int64_t updatedAtMs = 0;
};

std::mutex& mirrorQueueMutex() {
    static std::mutex mutex;
    return mutex;
}

std::int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

bool isTransientMirrorError(std::string_view code) {
    return code == "timeout" || code == "rate_limited" || code == "provider_unavailable" ||
           code == "provider_circuit_open" || code == "bot_challenge" ||
           code == "html_interstitial";
}

std::string hitIdOf(const Json& hit) {
    if (!hit.is_object())
        return {};
    const auto it = hit.find("hit_id");
    return (it != hit.end() && it->is_string()) ? it->get<std::string>() : std::string{};
}

fs::path mirrorQueuePath(const fs::path& corpus) {
    return corpus / "mirror-queue.jsonl";
}

constexpr std::uintmax_t kMaxQueueFileBytes = 8uz * 1024 * 1024;
constexpr std::size_t kMaxQueueLineBytes = 64uz * 1024;

bool readBoundedLine(std::ifstream& stream, std::string& line, std::size_t maxBytes) {
    line.clear();
    bool sawAny = false;
    bool overflow = false;
    char ch = '\0';
    while (stream.get(ch)) {
        sawAny = true;
        if (ch == '\n')
            break;
        if (!overflow) {
            if (line.size() < maxBytes)
                line.push_back(ch);
            else
                overflow = true;
        }
    }
    if (!sawAny)
        return false;
    if (overflow)
        line.clear();
    return true;
}

bool acquireQueueLock(const fs::path& corpus, std::optional<platform::DirectoryLock>& lock,
                      const std::stop_token& stop = {}) {
    if (platform::isLink(corpus))
        return false;
    std::error_code ec;
    fs::create_directories(corpus, ec);
    if (ec || platform::isLink(corpus))
        return false;
    lock.emplace(corpus);
    const auto deadline = Clock::now() + 2s;
    for (auto state = lock->acquire(); state != platform::DirectoryLock::State::Held;
         state = lock->acquire()) {
        if (state == platform::DirectoryLock::State::Failed || stop.stop_requested() ||
            Clock::now() >= deadline) {
            lock.reset();
            return false;
        }
        std::this_thread::sleep_for(10ms);
    }
    return true;
}

Outcome<std::vector<QueueEntry>> loadMirrorQueue(const fs::path& corpus) {
    const auto path = mirrorQueuePath(corpus);
    if (platform::isLink(corpus) || platform::isLink(path))
        return std::unexpected(
            Failure{"invalid_corpus", "mirror-queue.jsonl must not be a symbolic link."});
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory ||
        (!ec && status.type() == fs::file_type::not_found))
        return std::vector<QueueEntry>{};
    if (ec)
        return std::unexpected(
            Failure{"invalid_corpus", "Could not inspect mirror-queue.jsonl."});
    if (!fs::is_regular_file(status))
        return std::unexpected(
            Failure{"invalid_corpus", "mirror-queue.jsonl must be a regular file."});
    const auto fileSize = fs::file_size(path, ec);
    if (ec || fileSize > kMaxQueueFileBytes)
        return std::unexpected(
            Failure{"invalid_corpus", "mirror-queue.jsonl exceeds maximum supported size."});

    std::ifstream stream(path, std::ios::binary);
    if (!stream.is_open())
        return std::unexpected(
            Failure{"invalid_corpus", "Could not read mirror-queue.jsonl."});

    std::list<QueueEntry> ordered;
    std::unordered_map<std::string, std::list<QueueEntry>::iterator> byId;
    std::string line;
    while (readBoundedLine(stream, line, kMaxQueueLineBytes)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            continue;
        try {
            auto parsed = Json::parse(line, nullptr, false);
            if (parsed.is_discarded() || !parsed.is_object())
                continue;
            const auto idIt = parsed.find("hit_id");
            const auto hitIt = parsed.find("hit");
            if (idIt == parsed.end() || !idIt->is_string() || hitIt == parsed.end() ||
                !hitIt->is_object())
                continue;
            auto hitId = idIt->get<std::string>();
            if (hitId.empty())
                continue;
            int attempts = 1;
            if (const auto attIt = parsed.find("attempts"); attIt != parsed.end()) {
                if (!attIt->is_number_integer())
                    continue;
                attempts = attIt->get<int>();
            }
            if (attempts < 1 || attempts >= kMaxQueueAttempts)
                continue;
            std::string reason;
            if (const auto reasonIt = parsed.find("reason"); reasonIt != parsed.end()) {
                if (!reasonIt->is_string())
                    continue;
                reason = reasonIt->get<std::string>();
            }
            std::int64_t updatedAtMs = 0;
            if (const auto tsIt = parsed.find("updated_at_ms"); tsIt != parsed.end()) {
                if (!tsIt->is_number_integer())
                    continue;
                updatedAtMs = tsIt->get<std::int64_t>();
            }
            QueueEntry entry{
                .hitId = std::move(hitId),
                .hit = std::move(*hitIt),
                .reason = std::move(reason),
                .attempts = attempts,
                .updatedAtMs = updatedAtMs,
            };
            if (const auto existing = byId.find(entry.hitId); existing != byId.end()) {
                *existing->second = std::move(entry);
            } else {
                while (ordered.size() >= kMaxQueueEntries) {
                    byId.erase(ordered.front().hitId);
                    ordered.pop_front();
                }
                const auto inserted = ordered.insert(ordered.end(), std::move(entry));
                byId.emplace(inserted->hitId, inserted);
            }
        } catch (const Json::exception&) {
            continue;
        }
    }
    std::vector<QueueEntry> entries;
    entries.reserve(ordered.size());
    for (auto& entry : ordered)
        entries.push_back(std::move(entry));
    return entries;
}

Outcome<void> saveMirrorQueue(const fs::path& corpus, const std::vector<QueueEntry>& entries) {
    const auto path = mirrorQueuePath(corpus);
    if (platform::isLink(corpus) || platform::isLink(path))
        return std::unexpected(
            Failure{"invalid_corpus", "mirror-queue.jsonl must not be a symbolic link."});
    std::error_code mkEc;
    fs::create_directories(corpus, mkEc);
    if (mkEc || platform::isLink(corpus))
        return std::unexpected(
            Failure{"invalid_corpus", "Could not prepare corpus directory for mirror queue."});

    std::string payload;
    payload.reserve(entries.size() * 256);
    for (const auto& entry : entries) {
        Json row = {
            {"hit_id", entry.hitId},
            {"hit", entry.hit},
            {"reason", entry.reason},
            {"attempts", entry.attempts},
            {"updated_at_ms", entry.updatedAtMs},
        };
        payload += row.dump(-1, ' ', false, Json::error_handler_t::replace);
        payload.push_back('\n');
    }

    platform::StagedFile staged(corpus, ".mirror-queue-", payload);
    if (!staged.ready() || platform::isLink(path) || !staged.replace(path))
        return std::unexpected(
            Failure{"invalid_corpus", "Could not atomically write mirror-queue.jsonl."});
    static_cast<void>(platform::syncDirectory(corpus));
    return {};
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

void enqueueMirrorRetry(const std::filesystem::path& corpus, const Json& hit,
                        std::string_view reason) try {
    const auto hitId = hitIdOf(hit);
    if (hitId.empty())
        return;
    const std::lock_guard lock(mirrorQueueMutex());
    std::optional<platform::DirectoryLock> dirLock;
    if (!acquireQueueLock(corpus, dirLock))
        return;
    auto loaded = loadMirrorQueue(corpus);
    if (!loaded)
        return;
    auto& entries = *loaded;
    const auto it = std::ranges::find_if(
        entries, [&](const QueueEntry& entry) { return entry.hitId == hitId; });
    if (it != entries.end()) {
        ++it->attempts;
        it->reason = std::string(reason);
        it->hit = hit;
        it->updatedAtMs = nowMs();
        if (it->attempts >= kMaxQueueAttempts)
            entries.erase(it);
    } else {
        while (entries.size() >= kMaxQueueEntries)
            entries.erase(entries.begin());
        entries.push_back(QueueEntry{
            .hitId = hitId,
            .hit = hit,
            .reason = std::string(reason),
            .attempts = 1,
            .updatedAtMs = nowMs(),
        });
    }
    static_cast<void>(saveMirrorQueue(corpus, entries));
} catch (const std::exception&) {
    // Best-effort durable enqueue; never crash background mirror worker.
}

Outcome<Json> mirrorQueueStatus(const std::filesystem::path& corpus) try {
    const std::lock_guard lock(mirrorQueueMutex());
    auto loaded = loadMirrorQueue(corpus);
    if (!loaded)
        return std::unexpected(loaded.error());
    return Json{
        {"pending", loaded->size()},
        {"path", mirrorQueuePath(corpus).string()},
    };
} catch (const std::exception&) {
    return std::unexpected(kInvalidCorpus);
}

Outcome<Json> drainMirrorQueue(const LocalPolicy& policy, std::size_t limit,
                               std::stop_token stop) try {
    if (offlineMode() || !permitted(Permission::Providers))
        return std::unexpected(Failure{
            "provider_disabled",
            "External providers are disabled. Enable providers and disable offline_mode to drain "
            "the mirror queue."});

    std::vector<QueueEntry> entries;
    {
        const std::lock_guard lock(mirrorQueueMutex());
        auto loaded = loadMirrorQueue(policy.corpus);
        if (!loaded)
            return std::unexpected(loaded.error());
        entries = std::move(*loaded);
    }
    if (entries.empty() || limit == 0)
        return Json{{"mirrored", 0}, {"remaining", entries.size()}, {"failed", 0}};

    std::size_t mirroredCount = 0;
    std::size_t failedCount = 0;
    std::size_t processed = 0;
    std::unordered_set<std::string> removeIds;
    std::unordered_map<std::string, QueueEntry> updatedEntries;

    for (auto& entry : entries) {
        if (processed >= limit || stop.stop_requested())
            break;
        ++processed;
        const auto result = mirror(policy, entry.hit, {stop, Clock::now() + 60s});
        if (result) {
            ++mirroredCount;
            removeIds.insert(entry.hitId);
        } else if (stop.stop_requested() ||
                   std::string_view(result.error().code) == "cancelled") {
            break;
        } else {
            ++failedCount;
            if (isTransientMirrorError(result.error().code)) {
                ++entry.attempts;
                entry.reason = result.error().code;
                entry.updatedAtMs = nowMs();
                if (entry.attempts < kMaxQueueAttempts)
                    updatedEntries.insert_or_assign(entry.hitId, std::move(entry));
                else
                    removeIds.insert(entry.hitId);
            } else {
                removeIds.insert(entry.hitId);
            }
        }
    }

    std::size_t remainingCount = 0;
    {
        const std::lock_guard lock(mirrorQueueMutex());
        std::optional<platform::DirectoryLock> dirLock;
        if (!acquireQueueLock(policy.corpus, dirLock, stop))
            return std::unexpected(
                Failure{"invalid_corpus", "Could not lock corpus directory to update mirror queue."});
        auto latest = loadMirrorQueue(policy.corpus);
        if (!latest)
            return std::unexpected(latest.error());
        std::vector<QueueEntry> merged;
        merged.reserve(latest->size());
        for (auto& current : *latest) {
            if (removeIds.contains(current.hitId))
                continue;
            if (const auto upd = updatedEntries.find(current.hitId); upd != updatedEntries.end()) {
                current.attempts = std::max(current.attempts, upd->second.attempts);
                current.reason = upd->second.reason;
                current.updatedAtMs = std::max(current.updatedAtMs, upd->second.updatedAtMs);
            }
            merged.push_back(std::move(current));
        }
        remainingCount = merged.size();
        if (auto saved = saveMirrorQueue(policy.corpus, merged); !saved)
            return std::unexpected(saved.error());
    }

    return Json{
        {"mirrored", mirroredCount},
        {"remaining", remainingCount},
        {"failed", failedCount},
    };
} catch (const std::exception&) {
    return std::unexpected(kInvalidCorpus);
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
            if (const auto result = mirror(policy_, hit, {stop, Clock::now() + 60s});
                !result && isTransientMirrorError(result.error().code))
                enqueueMirrorRetry(policy_.corpus, hit, result.error().code);
        } catch (const std::exception&) {
            // The next result may still work.
        }
        lock.lock();
    }
}
} // namespace paperbridge
