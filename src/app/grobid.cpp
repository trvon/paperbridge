#include "transfer.hpp"
#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/document.hpp>
#include <paperbridge/app/grobid.hpp>
#include <paperbridge/app/platform.hpp>
#include <paperbridge/app/settings.hpp>

#include <nlohmann/json.hpp>
#include <pugixml.hpp>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr Failure silent{"grobid_unavailable", "GROBID does not answer. Check grobid_url."};
constexpr Failure refused{"grobid_unavailable", "GROBID could not read this PDF."};
constexpr Failure malformed{"grobid_unavailable", "GROBID returned an answer of an unknown form."};
constexpr Failure noDocker{"grobid_unavailable",
                           "Docker is not on PATH. Install it, or set grobid_url."};
constexpr Failure noContainer{
    "grobid_unavailable",
    "Docker could not start GROBID. Check that Docker runs and that port 8070 is free."};
constexpr Failure notReady{"grobid_unavailable",
                           "GROBID started but is not ready. Try again in a minute."};

// Only this computer can reach the container.
constexpr auto kLocal = "http://127.0.0.1:8070";

std::string setting(std::string_view name) {
    const auto* known = findSetting(name);
    const auto found = readSetting(*known);
    if (!found || !found->value || valueProblem(*known, *found->value))
        return {};
    return *found->value;
}

size_t receive(char* bytes, size_t size, size_t count, void* target) noexcept {
    auto& body = *static_cast<std::string*>(target);
    if (size != 1 || count > 16 * 1024 * 1024 - body.size())
        return 0;
    try {
        body.append(bytes, count);
        return count;
    } catch (...) {
        return 0;
    }
}

struct Reply {
    long status = 0;
    std::string body;
};

// Sends the PDF, or asks for the path if there is none.
Outcome<Reply> request(const std::string& url, std::string_view pdf, const std::stop_token& stop,
                       Clock::time_point deadline) {
    const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> client(curl_easy_init(),
                                                                     curl_easy_cleanup);
    auto* handle = client.get();
    const std::unique_ptr<curl_mime, decltype(&curl_mime_free)> form(
        handle && !pdf.empty() ? curl_mime_init(handle) : nullptr, curl_mime_free);
    const std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(
        curl_slist_append(nullptr, "Expect:"), curl_slist_free_all);
    if (!handle || !headers || (!pdf.empty() && !form))
        return std::unexpected(silent);
    Reply reply;
    bool ok = curl_easy_setopt(handle, CURLOPT_URL, url.c_str()) == CURLE_OK &&
              curl_easy_setopt(handle, CURLOPT_PROTOCOLS_STR, "http,https") == CURLE_OK &&
              curl_easy_setopt(handle, CURLOPT_PROXY, "") == CURLE_OK &&
              curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 0L) == CURLE_OK &&
              curl_easy_setopt(handle, CURLOPT_HTTPHEADER, headers.get()) == CURLE_OK &&
              curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, receive) == CURLE_OK &&
              curl_easy_setopt(handle, CURLOPT_WRITEDATA, &reply.body) == CURLE_OK;
    if (form) {
        auto* file = curl_mime_addpart(form.get());
        ok = ok && file && curl_mime_name(file, "input") == CURLE_OK &&
             curl_mime_filename(file, "paper.pdf") == CURLE_OK &&
             curl_mime_type(file, "application/pdf") == CURLE_OK &&
             curl_mime_data(file, pdf.data(), pdf.size()) == CURLE_OK;
        for (const auto* name : {"consolidateHeader", "includeRawCitations"}) {
            auto* field = curl_mime_addpart(form.get());
            ok = ok && field && curl_mime_name(field, name) == CURLE_OK &&
                 curl_mime_data(field, "1", 1) == CURLE_OK;
        }
        ok = ok && curl_easy_setopt(handle, CURLOPT_MIMEPOST, form.get()) == CURLE_OK;
    }
    if (!ok)
        return std::unexpected(silent);
    RoutedRequest route("grobid");
    const auto result = route.send(handle, stop, deadline, {}, url);
    if (stop.stop_requested())
        return std::unexpected(kCancelled);
    if (result == CURLE_OPERATION_TIMEDOUT)
        return std::unexpected(pdf.empty() ? silent : kTimeout);
    if (result != CURLE_OK ||
        curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &reply.status) != CURLE_OK)
        return std::unexpected(silent);
    return reply;
}

bool alive(const std::string& url, const std::stop_token& stop, Clock::time_point deadline) {
    const auto reply =
        request(url + "/api/isalive", {}, stop, std::min(deadline, Clock::now() + 3s));
    return reply && reply->status == 200;
}

// The container stays after this program ends, so that the next paper does not wait for it.
Outcome<void> startService(const std::string& image, const std::stop_token& stop,
                           Clock::time_point deadline) {
    if (alive(kLocal, stop, deadline))
        return {};
    if (image.empty())
        return std::unexpected(noContainer);
    const auto docker = platform::findProgram("docker");
    if (docker.empty())
        return std::unexpected(noDocker);
    const auto run = platform::runWorker(docker.string(),
                                         {"run", "-d", "--rm", "-p", "127.0.0.1:8070:8070", image},
                                         {}, 65536, stop, deadline, platform::Environment::User);
    if (run.end == platform::Worker::End::Cancelled)
        return std::unexpected(kCancelled);
    if (run.end == platform::Worker::End::TimedOut)
        return std::unexpected(notReady);
    if (run.end != platform::Worker::End::Exited || run.status != 0)
        return std::unexpected(noContainer);
    std::mutex mutex;
    std::unique_lock lock(mutex);
    std::condition_variable_any pause;
    while (Clock::now() < deadline) {
        if (alive(kLocal, stop, deadline))
            return {};
        pause.wait_for(lock, stop, 500ms, [] { return false; });
        if (stop.stop_requested())
            return std::unexpected(kCancelled);
    }
    return std::unexpected(notReady);
}

// All text below a node, with one space between words. Without the elements to skip.
std::string words(pugi::xml_node node) {
    struct Walker : pugi::xml_tree_walker {
        std::string text;
        bool for_each(pugi::xml_node& at) override {
            const std::string_view name = at.name();
            if (name == "s" || name == "p" || name == "item" || name == "formula" ||
                name == "label" || name == "cell" || name == "lb")
                text += ' ';
            text += at.value();
            return true;
        }
    } walker;
    node.traverse(walker);
    std::string clean;
    for (const char c : walker.text) {
        const bool space = c == ' ' || c == '\n' || c == '\t' || c == '\r';
        if (!space)
            clean += c;
        else if (!clean.empty() && clean.back() != ' ')
            clean += ' ';
    }
    if (clean.ends_with(' '))
        clean.pop_back();
    return clean;
}

Json people(pugi::xml_node work) {
    Json names = Json::array();
    for (const auto author : work.children("author")) {
        std::string name;
        for (const auto part : author.child("persName").children()) {
            const std::string_view kind = part.name();
            if (kind != "forename" && kind != "surname")
                continue;
            if (const auto word = words(part); !word.empty())
                name += (name.empty() ? "" : " ") + word;
        }
        if (!name.empty())
            names.push_back(std::move(name));
    }
    return names;
}

std::string yearOf(pugi::xml_node work) {
    for (const auto found : work.select_nodes(".//date")) {
        std::string date = found.node().attribute("when").value();
        if (date.empty())
            date = words(found.node());
        const auto digits = date.substr(0, 4);
        if (digits.size() == 4 && digits.find_first_not_of("0123456789") == digits.npos)
            return digits;
    }
    return {};
}

std::string doiOf(pugi::xml_node work) {
    return words(work.select_node(".//idno[@type='DOI']").node());
}

// "2.1" is a heading of level 2.
int levelOf(std::string_view number) {
    while (number.ends_with('.'))
        number.remove_suffix(1);
    return static_cast<int>(std::min<std::ptrdiff_t>(std::ranges::count(number, '.'), 8)) + 1;
}

Json reference(pugi::xml_node entry, std::size_t index) {
    const auto article = entry.child("analytic"), book = entry.child("monogr");
    auto title = words(article.child("title"));
    if (title.empty())
        title = words(book.child("title"));
    auto authors = people(article);
    if (authors.empty())
        authors = people(book);
    auto raw = words(entry.select_node("note[@type='raw_reference']").node());
    const auto year = yearOf(entry), doi = doiOf(entry);
    if (raw.empty()) {
        for (const auto& name : authors)
            raw += (raw.empty() ? "" : ", ") + name.get<std::string>();
        for (const auto& more : {title, year, doi})
            if (!more.empty())
                raw += (raw.empty() ? "" : ". ") + more;
    }
    Json row = {{"id", "b" + std::to_string(index)}, {"raw", std::move(raw)}};
    if (!title.empty())
        row["title"] = std::move(title);
    if (!authors.empty())
        row["authors"] = std::move(authors);
    if (!year.empty())
        row["year"] = year;
    if (!doi.empty())
        row["doi"] = doi;
    return row;
}
} // namespace

Outcome<ParsedPaper> parseTei(std::string_view xml) try {
    pugi::xml_document document;
    if (!document.load_buffer(xml.data(), xml.size(), pugi::parse_default | pugi::parse_ws_pcdata))
        return std::unexpected(malformed);
    const auto root = document.child("TEI");
    const auto header = root.child("teiHeader"), body = root.child("text").child("body");
    if (!header || !body)
        return std::unexpected(malformed);
    const auto source = header.select_node("fileDesc/sourceDesc/biblStruct").node();
    Json metadata = {
        {"title", words(header.select_node("fileDesc/titleStmt/title").node())},
        {"authors", people(source.child("analytic"))},
        {"year", yearOf(source)},
        {"doi", doiOf(source)},
        {"abstract", words(header.select_node("profileDesc/abstract").node())},
    };

    Json sections = Json::array(), figures = Json::array(), references = Json::array();
    auto section = [&](pugi::xml_node division) {
        const auto head = division.child("head");
        std::string text;
        for (const auto part : division.children()) {
            const std::string_view name = part.name();
            if (name == "head" || name == "figure" || name == "note" || name == "div")
                continue;
            if (const auto more = words(part); !more.empty())
                text += (text.empty() ? "" : "\n\n") + more;
        }
        const auto heading = words(head);
        if (heading.empty() && text.empty())
            return;
        const auto kind = sectionKind(heading);
        sections.push_back({{"id", "s" + std::to_string(sections.size())},
                            {"heading", heading.empty() ? "Untitled" : heading},
                            {"kind", kind.empty() ? "other" : kind},
                            {"level", levelOf(head.attribute("n").value())},
                            {"text", std::move(text)}});
    };
    for (const auto found : body.select_nodes(".//div"))
        section(found.node());
    const auto back = root.child("text").child("back");
    for (const auto found : back.select_nodes("div[@type='annex']//div"))
        section(found.node());
    for (const auto found : root.child("text").select_nodes(".//figure")) {
        auto label = words(found.node().child("label"));
        if (label.empty())
            label = words(found.node().child("head"));
        Json row = {{"id", "f" + std::to_string(figures.size())},
                    {"caption", words(found.node().child("figDesc"))}};
        if (!label.empty())
            row["label"] = std::move(label);
        figures.push_back(std::move(row));
    }
    for (const auto found : back.select_nodes(".//listBibl/biblStruct"))
        references.push_back(reference(found.node(), references.size()));
    return ParsedPaper{{{"metadata", std::move(metadata)},
                        {"sections", std::move(sections)},
                        {"references", std::move(references)},
                        {"figures", std::move(figures)}}};
} catch (const pugi::xpath_exception&) {
    return std::unexpected(malformed);
}

GrobidPolicy resolveGrobidPolicy() {
    GrobidPolicy policy{.url = setting("grobid_url"), .image = {}, .timeout = {}};
    while (policy.url.ends_with('/'))
        policy.url.pop_back();
    if (policy.url.empty() && setting("grobid_auto_spawn") == "true")
        policy.image = setting("grobid_image");
    const auto seconds = setting("grobid_timeout_secs");
    policy.timeout =
        std::chrono::seconds(seconds.empty() ? 120 : std::clamp(std::stoll(seconds), 1LL, 3600LL));
    return policy;
}

Outcome<ParsedPaper> parsePaper(const GrobidPolicy& policy, std::string_view pdf,
                                const std::stop_token& stop, Clock::time_point deadline) {
    // Parsing takes seconds, and readers ask for one field after another.
    static std::mutex mutex;
    static std::deque<std::pair<std::string, ParsedPaper>> kept;
    const auto key = contentHash(pdf);
    {
        const std::lock_guard lock(mutex);
        if (const auto found =
                std::ranges::find(kept, key, &std::pair<std::string, ParsedPaper>::first);
            found != kept.end())
            return found->second;
    }
    const auto url = policy.url.empty() ? std::string(kLocal) : policy.url;
    if (policy.url.empty()) {
        if (const auto started = startService(policy.image, stop, deadline); !started)
            return std::unexpected(started.error());
    } else if (!alive(url, stop, deadline))
        return std::unexpected(stop.stop_requested() ? kCancelled : silent);
    const auto reply = request(url + "/api/processFulltextDocument", pdf, stop,
                               std::min(deadline, Clock::now() + policy.timeout));
    if (!reply)
        return std::unexpected(reply.error());
    if (reply->status != 200)
        return std::unexpected(refused);
    auto parsed = parseTei(reply->body);
    if (parsed) {
        const std::lock_guard lock(mutex);
        if (kept.size() >= 8)
            kept.pop_front();
        kept.emplace_back(key, *parsed);
    }
    return parsed;
}
} // namespace paperbridge
