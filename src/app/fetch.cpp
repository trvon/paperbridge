#include <nlohmann/json.hpp>
#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <optional>
#include <ranges>
#include <set>
#include <thread>
#include "devtools.hpp"
#include "pages.hpp"
#include <paperbridge/app/access.hpp>
#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/fetch.hpp>
#include <paperbridge/app/import.hpp>
#include <paperbridge/app/records.hpp>
#include <paperbridge/app/research.hpp>
#include <paperbridge/app/yams.hpp>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using pages::Page;

constexpr std::size_t maxPdf = 64 * 1024 * 1024;
constexpr auto pageLimit = 30s;

// Page scripts read the page and fetch a link. They change nothing in it.
constexpr const char* stateScript =
    "/*paperbridge:state*/JSON.stringify({url:location.href,ready:document.readyState,"
    "type:document.contentType,title:document.title})";
constexpr const char* htmlScript =
    "/*paperbridge:html*/document.documentElement.outerHTML.slice(0,4194304)";

std::string fetchScript(const std::string& url) {
    return "/*paperbridge:fetch*/(async()=>{const r=await fetch(" + Json(url).dump(-1, ' ', true) +
           ",{credentials:'include'});const i={status:r.status,url:r.url,"
           "size:Number(r.headers.get('content-length')||0),pdf:false};"
           "if(i.size>67108864)return{info:JSON.stringify(i)};const b=await r.blob();"
           "i.size=b.size;i.pdf=(await b.slice(0,5).text())==='%PDF-';"
           "return{info:JSON.stringify(i),blob:b}})()";
}

bool decode(std::string_view text, std::string& out) {
    unsigned bits = 0, held = 0;
    while (text.ends_with('='))
        text.remove_suffix(1);
    for (const char c : text) {
        const int value = c >= 'A' && c <= 'Z'   ? c - 'A'
                          : c >= 'a' && c <= 'z' ? c - 'a' + 26
                          : c >= '0' && c <= '9' ? c - '0' + 52
                          : c == '+'             ? 62
                          : c == '/'             ? 63
                                                 : -1;
        if (value < 0)
            return false;
        bits = (bits << 6 | static_cast<unsigned>(value)) & 0xffffff;
        held += 6;
        if (held >= 8) {
            held -= 8;
            out += static_cast<char>(bits >> held);
        }
    }
    return true;
}

// A failure that ends the call. Anything a single page did wrong is a note instead.
template <typename T> T need(Outcome<T> value) {
    if (!value)
        throw value.error();
    return std::move(*value);
}

struct Loaded {
    Page page;
    std::string problem;
    bool file = false; // The address answers with a file to save, not with a page.
};
struct Download {
    std::string bytes, problem, finalUrl;
    bool blocked = false; // The page could not read the link, for example on another origin.
};

class Tab {
public:
    Tab(DevTools& tools, ProviderBudget budget) : tools_(tools), budget_(budget) {
        check();
        // Not cancellable, so its limit is short. Chrome may already have opened the tab, and
        // only the reply names it.
        target_ =
            need(tools_.call("", "Target.createTarget",
                             {{"url", "about:blank"}, {"background", true}}, {}, Clock::now() + 5s))
                .at("targetId");
        try {
            session_ =
                command("", "Target.attachToTarget", {{"targetId", target_}, {"flatten", true}})
                    .at("sessionId");
        } catch (...) {
            finish(); // The destructor does not run for a constructor that throws.
            throw;
        }
    }
    Tab(const Tab&) = delete;
    Tab& operator=(const Tab&) = delete;
    ~Tab() { finish(); }
    void leaveOpen(bool open = true) { keep_ = open; }

    // Opens a PDF link. A site can answer the first request with a page and send the file only to
    // a tab, so this tab must not save it in the user's downloads.
    Loaded openLink(const std::string& url) {
        const auto limit = std::min(budget_.deadline, Clock::now() + pageLimit);
        (void)attempt("Page.setDownloadBehavior", {{"behavior", "deny"}}, limit);
        auto loaded = open(url);
        (void)attempt("Page.setDownloadBehavior", {{"behavior", "default"}}, limit);
        return loaded;
    }

    Loaded open(const std::string& url) {
        const auto limit = std::min(budget_.deadline, Clock::now() + pageLimit);
        auto reply = attempt("Page.navigate", {{"url", url}}, limit);
        if (!reply)
            return {{}, "the page did not load in time"};
        frame_ = reply->value("frameId", "");
        if (const auto error = reply->value("errorText", ""); !error.empty())
            return {{},
                    "navigation failed: " + error.substr(0, 80) +
                        (error == "net::ERR_ABORTED"
                             ? " (if the browser downloads PDFs, set it to open them)"
                             : ""),
                    error == "net::ERR_ABORTED"};
        Json state, last;
        for (int steady = 0; steady < 5; std::this_thread::sleep_for(100ms)) {
            auto now = evaluate(stateScript, limit);
            if (Clock::now() >= limit)
                break; // Use a page that is still loading extras.
            state = now.is_string() ? Json::parse(now.get<std::string>(), nullptr, false) : Json();
            steady = state.is_object() && state == last && state.value("ready", "") == "complete"
                         ? steady + 1
                         : 0;
            last = state;
        }
        check();
        if (!last.is_object())
            return {{}, "the page did not load in time"};
        Page page{last.value("url", ""), last.value("type", ""), last.value("title", ""), {}};
        // Ask the browser for the address. A page script could change what the page reports.
        const auto target = command("", "Target.getTargetInfo", {{"targetId", target_}});
        page.url = target.at("targetInfo").value("url", "");
        if (!page.url.starts_with("http"))
            return {{}, "navigation failed: the browser shows no page"};
        // Read nothing from an identity provider's page.
        if (pages::identityPage(page.url))
            return {std::move(page), {}};
        if (page.type.contains("html") || page.type.contains("xml")) {
            const auto html = evaluate(htmlScript, limit);
            if (html.is_string())
                page.html = html;
        }
        return {std::move(page), {}};
    }

    // Fetches from the open page, with its session. An isolated world keeps page scripts out.
    Download fetch(const std::string& url) {
        const Download blocked{{}, "the browser could not read the PDF link", {}, true};
        const auto limit = std::min(budget_.deadline, Clock::now() + 2 * pageLimit);
        auto world = attempt("Page.createIsolatedWorld",
                             {{"frameId", frame_}, {"worldName", "paperbridge"}}, limit);
        if (!world)
            return blocked;
        auto reply = attempt("Runtime.evaluate",
                             {{"expression", fetchScript(url)},
                              {"contextId", world->at("executionContextId")},
                              {"objectGroup", "paperbridge"},
                              {"awaitPromise", true}},
                             limit);
        if (!reply || reply->contains("exceptionDetails") || !reply->contains("result") ||
            !reply->at("result").contains("objectId"))
            return blocked;
        const auto object = reply->at("result").at("objectId");
        auto field = [&](const char* function, bool value) {
            auto found = attempt("Runtime.callFunctionOn",
                                 {{"objectId", object},
                                  {"functionDeclaration", function},
                                  {"objectGroup", "paperbridge"},
                                  {"returnByValue", value}},
                                 limit);
            return found && found->contains("result") ? found->at("result") : Json::object();
        };
        const auto text = field("function(){return this.info}", true).value("value", "");
        const auto info = Json::parse(text, nullptr, false);
        if (!info.is_object())
            return blocked;
        Download result;
        result.finalUrl = info.value("url", "");
        const auto size = info.value("size", std::uint64_t{0});
        if (size > maxPdf)
            result.problem = "the PDF is larger than 64 MiB";
        else if (!info.value("pdf", false))
            result.problem = "the response (HTTP " + std::to_string(info.value("status", 0)) +
                             ") does not start with %PDF-";
        else {
            read(field("function(){return this.blob}", false).value("objectId", ""), size, limit,
                 result);
            if (result.problem.empty())
                result.problem = pages::pdfProblem(result.bytes);
        }
        (void)attempt("Runtime.releaseObjectGroup", {{"objectGroup", "paperbridge"}}, limit);
        return result;
    }

    // Loads a link that the open page may not read. Navigating to a file would save it in the
    // user's downloads, so blocked stays set only if the link answers with a page.
    Download load(const std::string& url) {
        Download result;
        const auto limit = std::min(budget_.deadline, Clock::now() + 2 * pageLimit);
        const auto reply =
            attempt("Network.loadNetworkResource",
                    {{"frameId", frame_},
                     {"url", url},
                     {"options", {{"disableCache", false}, {"includeCredentials", true}}}},
                    limit);
        const auto resource = reply ? reply->value("resource", Json::object()) : Json::object();
        const int status = static_cast<int>(resource.value("httpStatusCode", 0.0));
        for (const auto& [name, value] : resource.value("headers", Json::object()).items())
            if (name.size() == 12 && (name[0] == 'c' || name[0] == 'C') && name.ends_with("ype") &&
                value.is_string())
                result.blocked = value.get_ref<const std::string&>().contains("html");
        const auto stream = resource.value("stream", "");
        if (stream.empty()) {
            result.problem = "the browser could not load the PDF link (" +
                             (status ? "HTTP " + std::to_string(status)
                                     : resource.value("netErrorName", "no answer")) +
                             ")";
            return result;
        }
        const bool whole = drain(stream, maxPdf, limit, result.bytes);
        (void)attempt("IO.close", {{"handle", stream}}, limit);
        result.problem =
            !whole ? "the browser stopped sending the PDF" : pages::pdfProblem(result.bytes);
        if (!result.problem.empty())
            result.bytes.clear();
        return result;
    }

private:
    // Runs after cancellation and timeouts too, so it has its own short limit.
    void finish() noexcept {
        try {
            const auto limit = Clock::now() + 2s;
            if (keep_) {
                (void)tools_.call("", "Target.activateTarget", {{"targetId", target_}}, {}, limit);
                (void)tools_.call("", "Target.detachFromTarget", {{"sessionId", session_}}, {},
                                  limit);
            } else if (!target_.empty()) {
                (void)tools_.call("", "Target.closeTarget", {{"targetId", target_}}, {}, limit);
                // Chrome replies before the tab is gone. If it ends first, it opens the page
                // again at the next start.
                while (Clock::now() < limit &&
                       tools_.call("", "Target.getTargetInfo", {{"targetId", target_}}, {}, limit))
                    std::this_thread::sleep_for(20ms);
            }
        } catch (...) {
        }
    }
    void check() const {
        if (budget_.stop.stop_requested())
            throw kCancelled;
        if (Clock::now() >= budget_.deadline)
            throw kTimeout;
    }
    Json command(const std::string& session, const char* method, Json params) {
        return need(
            tools_.call(session, method, std::move(params), budget_.stop, budget_.deadline));
    }
    // Empty when this page refused the command or ran out of its own time.
    std::optional<Json> attempt(const char* method, Json params, Clock::time_point limit) {
        auto reply = tools_.call(session_, method, std::move(params), budget_.stop, limit);
        if (reply)
            return std::move(*reply);
        check();
        const std::string_view code = reply.error().code;
        if (code != "browser_command" && code != "timeout")
            throw reply.error();
        return std::nullopt;
    }
    Json evaluate(const char* script, Clock::time_point limit) {
        auto reply =
            attempt("Runtime.evaluate", {{"expression", script}, {"returnByValue", true}}, limit);
        return reply && reply->contains("result") ? reply->at("result").value("value", Json())
                                                  : Json();
    }
    bool drain(const std::string& stream, std::uint64_t most, Clock::time_point limit,
               std::string& bytes) {
        for (bool end = false; !end;) {
            auto chunk = attempt("IO.read", {{"handle", stream}, {"size", 512 * 1024}}, limit);
            if (!chunk)
                return false;
            const auto data = chunk->value("data", "");
            end = chunk->value("eof", false);
            if (chunk->value("base64Encoded", false) ? !decode(data, bytes)
                                                     : (bytes += data, false))
                return false;
            if (bytes.size() > most || (data.empty() && !end))
                return false;
        }
        return true;
    }
    void read(const std::string& blob, std::uint64_t size, Clock::time_point limit,
              Download& result) {
        result.problem = "the browser stopped sending the PDF";
        auto handle = attempt("IO.resolveBlob", {{"objectId", blob}}, limit);
        if (!handle)
            return;
        const auto stream = "blob:" + handle->value("uuid", "");
        result.bytes.reserve(size);
        if (!drain(stream, size, limit, result.bytes))
            return;
        (void)attempt("IO.close", {{"handle", stream}}, limit);
        if (result.bytes.size() == size)
            result.problem.clear();
    }

    DevTools& tools_;
    ProviderBudget budget_;
    std::string target_, session_, frame_;
    bool keep_ = false;
};

enum class End { Pdf, NoPdf, SignIn, Menu, NotEntitled, Resolver };
struct Visit {
    End end = End::NoPdf;
    std::string note, landing, pdfUrl, bytes;
    const char* provider = nullptr;
    const char* rule = nullptr;
    bool refused = false; // The library proxy does not cover the publisher.
    bool content = false; // An article page was reached, with or without a PDF.
    std::vector<std::string> links;
};

struct Paper {
    std::string doi, resolver;
    std::string site; // The publisher's host, or empty.
    std::vector<std::string> gateways;
};

Visit visit(Tab& tab, const Paper& paper, const std::string& url) {
    Visit result;
    auto [page, problem, file] = tab.open(url);
    if (!problem.empty()) {
        result.note = problem;
        return result;
    }
    result.landing = page.url;
    const auto where = pages::parse(page.url);
    // Judge a page that is not the article. True when there is nothing more to try on it.
    auto elsewhere = [&](const Page& at) {
        if (pages::refusedByGateway(at, paper.gateways)) {
            result.end = End::Menu;
            result.refused = true;
            result.note = "the library proxy does not cover this site";
        } else if (pages::asksForSignIn(at, paper.gateways)) {
            result.end = End::SignIn;
            result.note = pages::parse(at.url).host + " asks for sign-in";
        } else if (pages::databaseMenu(at, paper.gateways)) {
            result.end = End::Menu;
            result.note = "EZproxy did not recognise the target URL and showed its database menu";
        } else
            return false;
        result.landing = at.url;
        return true;
    };
    if (elsewhere(page))
        return result;
    if (!paper.resolver.empty() && where.origin() == pages::parse(paper.resolver).origin() &&
        !page.type.contains("pdf")) {
        result.end = End::Resolver;
        result.links = pages::menuLinks(page);
        result.note = "no full-text link found";
        return result;
    }
    if (pages::journalLevel(page)) {
        result.note = where.host + where.path + " is a journal-level page, not the article";
        return result;
    }
    result.content = true;
    auto plan = pages::pdfLinks(page, paper.doi, paper.gateways);
    result.provider = plan.provider;
    if (page.type.contains("pdf"))
        plan.links = {{page.url, "direct_pdf"}};
    if (plan.links.empty())
        result.note = "no PDF rule matched " + where.host;
    for (const auto& link : plan.links) {
        result.rule = link.rule;
        result.pdfUrl = link.url;
        Download got;
        if (!link.open)
            got = tab.fetch(link.url);
        // A link on the page's own host that must be opened runs scripts first.
        if (got.blocked || (link.open && pages::parse(link.url).origin() != where.origin()))
            got = tab.load(link.url);
        const bool leave = got.blocked || (link.open && got.bytes.empty() && got.problem.empty());
        if (leave) {
            // Follow the link in the tab, then read the PDF from where it leads.
            auto [target, failed, saves] = tab.openLink(link.url);
            if (failed.empty() && elsewhere(target))
                return result;
            if (failed.empty() && target.type.contains("pdf"))
                got = tab.fetch(target.url);
            else if (saves)
                got = tab.load(link.url); // The site has let the tab through.
            else
                got.problem = failed.empty()
                                  ? "the PDF link opened a page that does not start with %PDF-"
                                  : failed;
        } else if (!got.problem.empty() && elsewhere(Page{got.finalUrl, {}, {}, {}}))
            return result;
        if (got.problem.empty()) {
            result.end = End::Pdf;
            result.bytes = std::move(got.bytes);
            result.note.clear();
            return result;
        }
        result.note += (result.note.empty() ? "" : "; ") + (link.rule + (": " + got.problem));
        if (leave)
            break; // The tab has left the article page.
    }
    if (pages::previewOnly(page)) {
        result.end = End::NotEntitled;
        result.note = "the publisher page is a preview only; the institution is not entitled to "
                      "the full text (" +
                      result.note + ")";
    }
    return result;
}

struct Route {
    const char* name;
    const char* label;
    std::string url;
    bool open = false; // Without the gateway. Can add a PDF, but never changes the outcome.
};

std::deque<Route> fallbacks(const InstitutionPolicy& policy, const std::string& doi,
                            const std::string& publisher) {
    std::deque<Route> routes;
    const auto resolver = "https://doi.org/" + doi;
    if (!policy.gateway.empty()) {
        if (!publisher.empty()) {
            // Chrome refuses the proxy's http:// form.
            const auto secure =
                publisher.starts_with("http://") ? "https" + publisher.substr(4) : publisher;
            routes.push_back(
                {"gateway_publisher", "gateway publisher route", throughGateway(policy, secure)});
        }
        routes.push_back({"gateway_doi", "gateway DOI route", throughGateway(policy, resolver)});
    }
    if (!publisher.empty())
        routes.push_back({"publisher", "publisher page", publisher, true});
    routes.push_back({"doi", "DOI page", resolver, true});
    return routes;
}

void put(Json& result, const char* key, const std::string& value) {
    if (!value.empty())
        result[key] = value;
}

void describe(Json& result, const Route& route, const Visit& visit) {
    result["route"] = route.name;
    put(result, "landing_url", visit.landing);
    if (visit.provider)
        result["provider"] = visit.provider;
    if (visit.rule)
        result["rule"] = visit.rule;
    put(result, "pdf_url", visit.pdfUrl);
}

// Follows the routes in order until one gives a PDF or a final answer. Returns the PDF.
std::string follow(Tab& tab, const Paper& paper, std::deque<Route> routes, FetchRun& run,
                   Json& result) {
    std::string notes;
    std::set<std::string> seen;
    std::optional<std::pair<Route, Visit>> best, menu;
    bool reached = false, refused = false;
    while (!routes.empty()) {
        auto route = std::move(routes.front());
        routes.pop_front();
        if (!seen.insert(route.url).second)
            continue;
        // Each question about a site that the proxy does not cover can send its staff a notice.
        if (refused && pages::underGateway(pages::parse(route.url).host, paper.gateways))
            continue;
        auto found = visit(tab, paper, route.url);
        if (found.refused) {
            refused = true;
            run.refusedHosts.insert(paper.site);
        }
        if (found.end == End::Pdf) {
            describe(result, route, found);
            result["status"] = "ok";
            return std::move(found.bytes);
        }
        if (found.end == End::Resolver && route.name == std::string_view("direct")) {
            route.name = "resolver_menu";
            route.label = "resolver menu";
            for (const auto& link : std::views::reverse(found.links))
                routes.push_front({"resolver_menu", "resolver menu link", link});
        }
        if (found.links.empty()) {
            notes += (notes.empty() ? "" : "; ") + (route.label + (": " + found.note));
            if (found.note.contains("ERR_BLOCKED_BY_CLIENT"))
                notes += " (Chrome refuses the insecure proxy form of an http:// publisher URL)";
        }
        if (route.open)
            continue;
        if (found.end == End::SignIn || found.end == End::NotEntitled) {
            const bool signIn = found.end == End::SignIn;
            const auto at = pages::parse(found.landing);
            // An identity provider's query holds one-time tokens. A gateway's holds the target.
            if (signIn && std::ranges::none_of(paper.gateways, [&](const auto& host) {
                    return at.host == host || at.host.ends_with("." + host);
                }))
                found.landing = at.origin() + at.path;
            if (signIn)
                tab.leaveOpen();
            describe(result, route, found);
            result["status"] = signIn ? "auth_required" : "not_entitled";
            result["reason"] = notes;
            result["next"] = signIn ? "Sign in in the browser tab that was left open, then fetch "
                                      "this DOI again. Never enter credentials for the user."
                                    : "Request it through interlibrary loan or from the authors; "
                                      "signing in again changes nothing.";
            return {};
        }
        if (found.end == End::Menu)
            menu.emplace(route, found);
        if (!best || (found.content && !reached))
            best.emplace(route, found);
        reached = reached || found.content;
    }
    const bool unknown = menu && !reached;
    const auto& [route, found] = unknown ? *menu : *best;
    describe(result, route, found);
    result["status"] = unknown ? "gateway_menu" : "no_pdf";
    result["reason"] = unknown ? found.note + "; " + notes : notes;
    result["next"] = unknown ? "Check the route with resolve_source_access. The publisher may not "
                               "be in the proxy's configuration."
                             : "Check access with resolve_source_access. Do not retry in a loop.";
    return {};
}

Json importMetadata(const Json& work) {
    Json metadata = {{"doi", work.at("doi")}};
    for (auto [from, to] :
         {std::pair{"title", "title"}, std::pair{"container_title", "venue"},
          std::pair{"abstract_note", "abstract_note"}, std::pair{"arxiv_id", "arxiv_id"}})
        if (work.contains(from))
            metadata[to] = work.at(from);
    if (!work.at("authors").empty())
        metadata["authors"] = work.at("authors");
    unsigned year = 0;
    const auto text = work.value("year", "");
    if (std::from_chars(text.data(), text.data() + text.size(), year).ec == std::errc{})
        metadata["year"] = year;
    return metadata;
}

// The PDF was already fetched, so a text problem must not lose it.
void save(const LocalPolicy& policy, const Json& work, std::string bytes, std::stop_token stop,
          Json& result) {
    ImportRequest request;
    request.bytes = std::move(bytes);
    request.name = "paper.pdf";
    request.metadata = importMetadata(work);
    request.replaceCopies = true;
    request.stop = stop;
    request.deadline = Clock::now() + 60s;
    auto saved = importPaper(policy.corpus, request);
    if (!saved) {
        const std::string_view code = saved.error().code;
        if (code != "pdf_extractor_unavailable" && code != "pdf_extraction_failed" &&
            code != "pdf_too_large" && code != "timeout")
            throw saved.error();
        request.fulltext = false;
        request.deadline = Clock::now() + 60s;
        result["reason"] = std::string("Stored without full text: ") + saved.error().reason;
        result["extractor"] = "none";
        saved = need(importPaper(policy.corpus, request));
    } else if (saved->extracted)
        result["extractor"] = pdfExtractor().empty() ? "builtin" : "pdftotext";
    result["ingested"] = true;
    indexStoredPaper(policy.corpus, saved->paper);
    const auto id = saved->paper.at("metadata").at("id").get<std::string>();
    result["paper_id"] = id;
    copyToYams(policy.corpus, id, stop, result);
    if (!saved->replaced.empty())
        result["replaced"] = saved->replaced;
}

// Never replaces a different file.
Outcome<std::string> saveCopy(const std::filesystem::path& directory, const std::string& doi,
                              const std::string& bytes) {
    namespace fs = std::filesystem;
    constexpr Failure unwritable{"output_unwritable",
                                 "Could not save the PDF. Check the --out directory."};
    std::string name;
    for (const char c : doi.substr(0, 200))
        name += (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        std::string_view(".-_()").contains(c)
                    ? c
                    : '_';
    std::error_code error;
    fs::create_directories(directory, error);
    if (!fs::is_directory(directory, error))
        return std::unexpected(unwritable);
    const auto file = fs::absolute(directory, error).lexically_normal() / (name + ".pdf");
    if (fs::exists(fs::symlink_status(file, error))) {
        std::error_code sizeError;
        const auto existingSize = fs::file_size(file, sizeError);
        const auto old = (!sizeError && existingSize == bytes.size()) ? loadFile(file)
                                                                      : Outcome<std::string>(std::unexpected(unwritable));
        if (!old || *old != bytes)
            return std::unexpected(Failure{"output_exists",
                                           "The --out directory has another file with this paper's "
                                           "name. Move it, then fetch again."});
        return file.string();
    }
    std::ofstream stream(file, std::ios::binary | std::ios::noreplace);
    if (!stream)
        return std::unexpected(unwritable);
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    stream.close();
    if (!stream) {
        fs::remove(file, error);
        return std::unexpected(unwritable);
    }
    return file.string();
}

Json failed(Json result, const std::string& reason) {
    result["status"] = "failed";
    result["reason"] = reason;
    return result;
}

// Copies and stores the PDF, as the run asks.
Json keep(const LocalPolicy& policy, const FetchRun& run, const Json& work, std::string bytes,
          std::stop_token stop, Json result) {
    result["bytes"] = bytes.size();
    const auto copy = run.directory.empty() ? Outcome<std::string>{}
                                            : saveCopy(run.directory, work.at("doi"), bytes);
    if (run.store)
        save(policy, work, std::move(bytes), std::move(stop), result);
    if (!copy)
        return failed(std::move(result), copy.error().reason);
    put(result, "saved_path", *copy);
    return result;
}

// arXiv is open, so its papers need no browser. Crossref does not know their DOIs.
constexpr std::string_view preprint = "10.48550/arxiv.";
Json fromArxiv(const LocalPolicy& policy, FetchRun& run, const std::string& id,
               ProviderBudget budget, Json result) {
    run.opened = true; // A list then waits before the next request.
    const auto hits =
        need(adapter(Provider::Arxiv)
                 .search(Provider::Arxiv, {id, 1, 0, 1, budget.stop, budget.deadline}, {true, 0}));
    if (hits.empty())
        return failed(std::move(result), "arXiv does not have this paper");
    const auto& hit = hits.front();
    Json work = {{"doi", result.at("doi")},
                 {"arxiv_id", id},
                 {"container_title", "arXiv"},
                 {"authors", hit.authors}};
    put(work, "title", hit.title);
    put(work, "abstract_note", hit.abstractText);
    put(work, "year", hit.year);
    put(result, "title", hit.title);
    result.update({{"provider", "arxiv"},
                   {"rule", "arxiv_pdf"},
                   {"route", "direct"},
                   {"landing_url", "https://arxiv.org/abs/" + id},
                   {"pdf_url", "https://arxiv.org/pdf/" + id}});
    auto bytes = need(arxivPdf(id, budget));
    if (const auto problem = pages::pdfProblem(bytes); !problem.empty()) {
        result["status"] = "no_pdf";
        result["reason"] = problem;
        return result;
    }
    result["status"] = "ok";
    return keep(policy, run, work, std::move(bytes), budget.stop, std::move(result));
}
} // namespace

Outcome<Json> fetchPaper(const LocalPolicy& policy, const Json& args, ProviderBudget budget,
                         FetchRun* run) {
    FetchRun plain;
    if (!run)
        run = &plain;
    auto text = [&](const char* key, const char* fallback) {
        return args.contains(key) && args.at(key).is_string() ? args.at(key).get<std::string>()
                                                              : std::string(fallback);
    };
    const auto endpoint = text("cdp_url", "http://127.0.0.1:9222");
    const auto address = browserAddress(endpoint);
    if (!address)
        return std::unexpected(address.error());
    auto input = text("doi", "");
    auto doi = input.size() <= 2048 ? normalizedDoi(input) : std::string{};
    if (const auto id = input.size() <= 2048 && doi.empty() ? arxivId(input) : std::string{};
        !id.empty())
        doi = std::string(preprint) + id;
    // Show a long wrong value only up to a whole character.
    if (auto size = std::min(input.size(), 256uz); size < input.size()) {
        while (size && (static_cast<unsigned char>(input[size]) & 0xc0) == 0x80)
            --size;
        input.resize(size);
    }
    Json result = {{"doi", doi.empty() ? input : doi}, {"ingested", false}, {"cached", false}};
    if (doi.empty() || doi.contains('\0'))
        return failed(std::move(result), "not a DOI; expected the form 10.<registrant>/<suffix>");
    if (!args.contains("force") || args.at("force") != true) {
        auto papers = cachedPapers(policy.corpus);
        if (!papers)
            return std::unexpected(papers.error());
        // A stored preprint can have only its arXiv ID.
        std::string known;
        if (doi.starts_with(preprint))
            if (const auto row = findPaper(policy.corpus, "arxiv:" + doi.substr(preprint.size())))
                known = row->at("paper").at("metadata").at("id");
        for (const auto& paper : *papers)
            if (paper.fullText && (normalizedDoi(paper.doi) == doi || paper.id == known)) {
                if (!run->directory.empty()) {
                    const auto file =
                        policy.corpus / "files" / paper.hash.substr(0, 2) / (paper.hash + ".pdf");
                    const auto pdf = paper.pdf ? loadFile(file) : std::unexpected(kInvalidCorpus);
                    if (!pdf)
                        break; // Only its text is stored. Fetch the PDF.
                    const auto copy = saveCopy(run->directory, doi, *pdf);
                    if (!copy)
                        return failed(std::move(result), copy.error().reason);
                    result["saved_path"] = *copy;
                }
                result.update({{"status", "ok"}, {"cached", true}, {"paper_id", paper.id}});
                put(result, "title", paper.title);
                return result;
            }
    }
    if (doi.starts_with(preprint)) {
        const auto id = arxivId(std::string_view(doi).substr(preprint.size()));
        if (id.empty())
            return failed(std::move(result), "not an arXiv ID");
        if (auto access = checkProviderAccess(Provider::Arxiv); !access)
            return std::unexpected(access.error());
        try {
            return fromArxiv(policy, *run, id, budget, result);
        } catch (const Failure& failure) {
            const std::string_view code = failure.code;
            if (code == "cancelled" || code == "timeout")
                return std::unexpected(failure);
            return failed(std::move(result), failure.reason);
        }
    }
    if (!permitted(Permission::Browser))
        return std::unexpected(Failure{
            "browser_disabled", "Set allow_browser = true in config.toml to let fetch_paper use "
                                "your signed-in browser and save PDFs to the corpus."});
    if (auto access = checkProviderAccess(Provider::Crossref); !access)
        return std::unexpected(access.error());
    const auto institution = resolveInstitutionPolicy();
    if (!institution)
        return std::unexpected(Failure{"invalid_config", institution.error()});
    try {
        auto record = providerJson(Provider::Crossref, "/works/" + encodeComponent(doi), budget);
        if (!record && std::string_view(record.error().code) == "not_found")
            return failed(std::move(result), "DOI not found in Crossref");
        const auto work = need(crossrefCitation(need(std::move(record)).at("message")));
        if (work.at("doi") != doi)
            return failed(std::move(result), "Crossref returned a different DOI");
        put(result, "title", work.value("title", ""));
        const auto start = need(sourceAccess({{"doi", doi}})).at("selected_url").get<std::string>();
        result["route_url"] = start;
        auto publisher = work.value("resource_url", work.value("url", ""));
        const auto site = pages::parse(publisher).host;
        if (site.empty() || site == "doi.org" || site == "dx.doi.org")
            publisher.clear();
        // The DOI resolver leads to every publisher, so there the publisher's host counts.
        auto host = pages::parse(start).host;
        if (host == "doi.org")
            host = publisher.empty() ? "" : site;
        if (!run->refusedHosts.contains(site) && run->closedHosts.contains(host)) {
            result["status"] = "auth_required";
            result["reason"] = host + " already asked for a sign-in in this run";
            result["next"] = "Sign in in the browser, then fetch this DOI again.";
            return result;
        }
        const Paper paper{doi, institution->resolver, publisher.empty() ? "" : site,
                          pages::gatewayHosts(institution->gateway)};
        const bool uncovered = !paper.site.empty() && run->refusedHosts.contains(paper.site);
        std::string bytes;
        {
            std::optional<DevTools> tools(std::in_place);
            auto connected = tools->connect(*address, budget.stop, budget.deadline);
            auto absent = [&] {
                return !connected &&
                       std::string_view(connected.error().code) == "browser_unavailable";
            };
            if (absent() && run->launch) {
                const auto browser = startBrowser(*run->launch);
                if (!browser)
                    return std::unexpected(browser.error());
                run->launched = browser->at("status") == "started";
                tools.emplace();
                connected = tools->connect(*address, budget.stop, budget.deadline);
            }
            if (!connected) {
                if (!absent())
                    return std::unexpected(connected.error());
                run->unreachable = true;
                result.erase("route_url");
                return failed(std::move(result),
                              "No Chrome DevTools endpoint answered. Start one with paperbridge "
                              "browser start and sign in to your institution there.");
            }
            run->opened = true;
            Tab tab(*tools, budget);
            auto routes = fallbacks(*institution, doi, publisher);
            if (uncovered) // The library cannot help, so go to the publisher.
                routes = {{"publisher", "publisher page", publisher}};
            else
                routes.push_front({"direct", "direct route", start});
            bytes = follow(tab, paper, std::move(routes), *run, result);
            // Nobody sees this window, and Chrome would open the page again at each start.
            if (run->launched && run->launch->headless)
                tab.leaveOpen(false);
        }
        if (result.at("status") == "auth_required") {
            run->signIn = true;
            if (!host.empty())
                run->closedHosts.insert(host);
            if (run->launched && run->launch->headless)
                result["next"] = "Run once without --headless to sign in, then fetch this DOI "
                                 "again.";
        }
        if (bytes.empty())
            return result;
        return keep(policy, *run, work, std::move(bytes), budget.stop, std::move(result));
    } catch (const Failure& failure) {
        const std::string_view code = failure.code;
        if (code == "cancelled" || code == "timeout")
            return std::unexpected(failure);
        return failed(std::move(result), failure.reason);
    } catch (const Json::exception&) {
        return failed(std::move(result), "Crossref or the browser sent an unexpected reply");
    }
}
} // namespace paperbridge
