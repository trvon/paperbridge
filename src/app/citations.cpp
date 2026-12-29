#include <nlohmann/json.hpp>
#include "citegraph.hpp"
#include <paperbridge/app/access.hpp>
#include <paperbridge/app/platform.hpp>
#include <paperbridge/app/records.hpp>

#include <algorithm>
#include <charconv>
#include <set>
#include <thread>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
constexpr std::size_t scholarCap = 10000; // It refuses to page further.

struct Subject {
    std::string hitId;
    std::string openAlex; // Path component, empty when the service cannot look it up.
    std::string scholar;
    WorkId id;
    std::string plain; // openAlex without the punctuation at its end, if it has any.
};

struct Service {
    Provider provider;
    std::size_t limit; // Requests for one call.
    RequestRate rate;
};
constexpr Service openAlex{Provider::OpenAlex, 12, {10, 10, 20000}};
constexpr Service scholar{Provider::SemanticScholar, 6, {1, 1, 5000}};

Failure unsupported(std::string_view id) {
#define PB_CITATION_HELP(detail)                                                                   \
    "citation lookup needs a DOI, arXiv, PMID, OpenAlex or Semantic Scholar identity" detail       \
    " Use a doi:/arxiv: hit_id from papers search or open_paper metadata."
    if (id.empty())
        return {"invalid_input", PB_CITATION_HELP("; the id is empty.")};
    // Name known schemes. Never repeat other caller input.
    if (id.starts_with("paperseed:"))
        return {"invalid_input", PB_CITATION_HELP("; 'paperseed:' hit_ids carry none.")};
    if (id.starts_with("isbn:"))
        return {"invalid_input", PB_CITATION_HELP("; 'isbn:' hit_ids carry none.")};
    return {"invalid_input", PB_CITATION_HELP(".")};
#undef PB_CITATION_HELP
}

bool digits(std::string_view value) {
    return !value.empty() && value.size() <= 12 &&
           value.find_first_not_of("0123456789") == value.npos;
}

bool hex12(std::string_view value) {
    return value.size() == 12 && value.find_first_not_of("0123456789abcdef") == value.npos;
}

// A stop at the end usually comes from the sentence around it, but a few DOIs do have one. The
// store keeps both without it.
std::string storedDoi(std::string doi) {
    doi.resize(doi.find_last_not_of(".,;:") + 1);
    return doi;
}

Outcome<Subject> subject(std::string_view id) {
    if (id.empty())
        return std::unexpected(unsupported(id));
    if (id.starts_with("pmid:") && digits(id.substr(5))) {
        const auto number = std::string(id.substr(5));
        return Subject{"pmid:" + number, "pmid:" + number, "PMID:" + number, {"pmid", number}, {}};
    }
    if (id.starts_with("url:"))
        id.remove_prefix(4);
    for (std::string_view prefix : {"https://openalex.org/W", "https://openalex.org/works/W"})
        if (id.starts_with(prefix) && digits(id.substr(prefix.size()))) {
            const auto work = "W" + std::string(id.substr(prefix.size()));
            return Subject{"url:https://openalex.org/" + work, work, {}, {"openalex", work}, {}};
        }
    constexpr std::string_view paper = "https://www.semanticscholar.org/paper/";
    if (id.starts_with(paper)) {
        const auto key = id.substr(id.rfind('/') + 1);
        if (key.size() == 40 && key.find_first_not_of("0123456789abcdef") == key.npos)
            return Subject{"url:" + std::string(id),
                           {},
                           std::string(key),
                           {"semantic_scholar", std::string(key)},
                           {}};
    }
    const auto doi = normalizedDoi(std::string(id));
    constexpr std::string_view preprint = "10.48550/arxiv.";
    auto arxiv = doi.starts_with(preprint) ? arxivId(doi.substr(preprint.size()))
                 : doi.empty()             ? arxivId(id.starts_with("arxiv:") ? id.substr(6) : id)
                                           : std::string{};
    if (!arxiv.empty())
        return Subject{"arxiv:" + arxiv,
                       "doi:" + encodeComponent(std::string(preprint) + arxiv),
                       "ARXIV:" + encodeComponent(arxiv),
                       {"arxiv", arxiv},
                       {}};
    if (!doi.empty()) {
        const auto known = storedDoi(doi);
        return Subject{"doi:" + known,
                       "doi:" + encodeComponent(doi),
                       "DOI:" + encodeComponent(doi),
                       {"doi", known},
                       known == doi ? "" : "doi:" + encodeComponent(known)};
    }
    return std::unexpected(unsupported(id));
}

Outcome<Subject> resolveSubject(const LocalPolicy& policy, std::string_view raw) {
    if (raw.starts_with("paperseed:") || hex12(raw)) {
        if (const auto row = findPaper(policy.corpus, raw);
            row && row->is_object() && row->contains("paper") && row->at("paper").is_object() &&
            row->at("paper").contains("metadata") && row->at("paper").at("metadata").is_object()) {
            const auto& metadata = row->at("paper").at("metadata");
            auto tryField = [&](const char* field,
                                std::string_view prefix = {}) -> std::optional<Subject> {
                const auto it = metadata.find(field);
                if (it == metadata.end() || it->is_null())
                    return std::nullopt;
                std::string value;
                if (it->is_string())
                    value = it->get<std::string>();
                else if (it->is_number_integer())
                    value = it->dump();
                else
                    return std::nullopt;
                if (value.empty())
                    return std::nullopt;
                if (!prefix.empty() && !value.starts_with(prefix))
                    value.insert(0, prefix);
                if (auto resolved = subject(value))
                    return std::move(*resolved);
                return std::nullopt;
            };
            if (auto found = tryField("doi"))
                return std::move(*found);
            if (auto found = tryField("arxiv_id"))
                return std::move(*found);
            if (auto found = tryField("pmid", "pmid:"))
                return std::move(*found);
        }
    }
    return subject(raw);
}

// The IDs that the store knows a paper by. An arXiv DOI is an arXiv ID.
void identify(GraphWork& work, const ProviderHit& hit) {
    constexpr std::string_view preprint = "10.48550/arxiv.";
    const bool posted = hit.doi.starts_with(preprint);
    const auto arxiv =
        posted ? arxivId(std::string_view(hit.doi).substr(preprint.size())) : hit.arxiv;
    if (!hit.doi.empty() && !posted)
        work.ids.push_back({"doi", storedDoi(hit.doi)});
    if (!arxiv.empty())
        work.ids.push_back({"arxiv", arxiv});
    if (!hit.pmid.empty())
        work.ids.push_back({"pmid", hit.pmid});
    work.title = hit.title;
    work.year = hit.year;
    work.venue = hit.venue;
    work.authors = hit.authors;
}

std::string shortId(const Json& url) {
    const auto& text = url.get_ref<const std::string&>();
    auto key = text.substr(text.rfind('/') + 1);
    if (!key.starts_with('W') || !digits(std::string_view(key).substr(1)))
        throw Failure{"invalid_response", "Expected an OpenAlex work ID."};
    return key;
}

GraphWork openAlexWork(const Json& row) {
    GraphWork work{{{"openalex", shortId(row.at("id"))}}, {}, {}, {}, {}};
    auto hit = openAlexHit(row, {});
    if (const auto ids = row.find("ids"); hit.pmid.empty() && ids != row.end() && ids->is_object())
        if (const auto pmid = ids->value("pmid", std::string{});
            digits(std::string_view(pmid).substr(pmid.rfind('/') + 1)))
            hit.pmid = pmid.substr(pmid.rfind('/') + 1);
    identify(work, hit);
    return work;
}

GraphWork scholarWork(const Json& row) {
    GraphWork work;
    const auto id = row.find("paperId");
    if (id != row.end() && id->is_string())
        work.ids.push_back({"semantic_scholar", id->get<std::string>()});
    identify(work, semanticScholarHit(row, {}));
    return work;
}

// The service was asked for this ID, so its answer has it.
void addSubject(GraphWork& work, const Subject& subject) {
    if (!std::ranges::contains(work.ids, subject.id.scheme, &WorkId::scheme))
        work.ids.push_back(subject.id);
}

std::string hitIdOf(const std::vector<WorkId>& ids, ProviderHit& hit) {
    auto first = [&](std::string_view scheme) {
        const auto it = std::ranges::find(ids, scheme, &WorkId::scheme);
        return it == ids.end() ? std::string{} : it->value;
    };
    hit.doi = first("doi");
    hit.arxiv = first("arxiv");
    hit.pmid = first("pmid");
    if (const auto work = first("openalex"); !work.empty())
        hit.url = "https://openalex.org/" + work;
    else if (const auto paper = first("semantic_scholar"); !paper.empty())
        hit.url = "https://www.semanticscholar.org/paper/" + paper;
    return hitId(hit);
}

Json project(Neighbor row, Provider source, const std::string& direction, bool contexts) {
    ProviderHit hit;
    const auto id = hitIdOf(row.work.ids, hit);
    hit.title = row.work.title.empty() ? "Untitled work " + hit.url.substr(hit.url.rfind('/') + 1)
                                       : std::move(row.work.title);
    hit.year = std::move(row.work.year);
    hit.authors = std::move(row.work.authors);
    auto result = compactHit(hit, source, id);
    result["next"].push_back("get_citations");
    result["why"] = Json::array({direction == "refs"       ? "cited by subject"
                                 : direction == "cited_by" ? "cites subject"
                                                           : "related to subject"});
    if (row.evidence.size() > 1)
        result["why"].push_back(std::to_string(row.evidence.size()) + " sources");
    for (auto& evidence : row.evidence) {
        Json entry = {{"source", evidence.source}};
        if (!evidence.intents.empty())
            entry["intents"] = std::move(evidence.intents);
        if (evidence.influential) {
            entry["is_influential"] = *evidence.influential;
            if (*evidence.influential)
                result["why"].push_back("influential (" + evidence.source + ")");
        }
        result["edge_sources"].push_back(std::move(entry));
    }
    for (const auto& version : row.versions) {
        ProviderHit other;
        result["versions"].push_back(hitIdOf(version, other));
    }
    if (contexts)
        for (auto& context : row.contexts)
            result["contexts"].push_back(
                {{"source", context.source}, {"text", std::move(context.text)}});
    return result;
}

constexpr Failure budgetSpent{"request_budget", "This call used its requests."};
constexpr Failure daySpent{"daily_budget", "Today's requests are used up."};
bool spent(const Failure& failure) {
    return failure.code == budgetSpent.code || failure.code == daySpent.code;
}

// Answers one question from one service: from the store, then with as few requests as it needs.
class Reader {
public:
    Reader(CitationGraph& graph, const Subject& subject, const Service& service,
           std::string direction, std::size_t need, bool refresh, ProviderBudget budget,
           std::vector<std::string>& notes)
        : graph_(graph), subject_(subject), service_(service),
          list_{subject.id, std::move(direction), adapter(service.provider).name}, need_(need),
          refresh_(refresh), budget_(std::move(budget)), notes_(notes) {}

    // Gets as much of the list as the page needs. What was stored stays usable after a failure.
    void load() {
        generation = graph_.latest(list_);
        if (generation && !refresh_ && enough())
            return;
        try {
            if (service_.provider == Provider::SemanticScholar)
                scholarList();
            else if (list_.direction == "cited_by")
                openAlexCiting();
            else
                openAlexLists();
        } catch (const Json::exception&) {
            fail({"invalid_response", "Expected a citation provider result."});
        } catch (const Failure& problem) {
            fail(problem);
        }
    }

    // Lists from OpenAlex have only IDs. Asks once for what a page shows.
    void describe(const Neighbors& page) {
        std::vector<WorkId> unknown;
        std::string filter;
        for (const auto& row : page.rows) {
            const auto id = std::ranges::find(row.work.ids, "openalex", &WorkId::scheme);
            if (!row.work.title.empty() || row.asked || id == row.work.ids.end())
                continue;
            filter += (filter.empty() ? "" : "|") + id->value;
            unknown.push_back(*id);
        }
        if (unknown.empty())
            return;
        try {
            const auto found =
                request("/works?filter=openalex:" + encodeComponent(filter) +
                        "&per_page=" + std::to_string(unknown.size()) + "&select=" + fields);
            for (const auto& row : found.at("results"))
                graph_.describe(openAlexWork(row), list_.source);
            graph_.markAsked(unknown);
        } catch (const Json::exception&) {
            fail({"invalid_response", "Expected a citation provider result."});
            note("metadata_incomplete");
        } catch (const Failure& problem) {
            fail(problem);
            note("metadata_incomplete");
        }
    }

    [[nodiscard]] const ListName& list() const { return list_; }
    std::optional<Generation> generation;
    std::optional<Failure> failure;
    std::size_t used = 0;
    bool exhausted = false;

private:
    static constexpr auto fields =
        "id,doi,ids,display_name,publication_year,authorships,primary_location";
    static constexpr auto paperFields = "paperId,externalIds,title,year,venue,authors";

    void note(std::string_view text) {
        if (!std::ranges::contains(notes_, text))
            notes_.emplace_back(text);
    }
    void fail(const Failure& problem) {
        if (!spent(problem))
            failure = problem;
        else {
            exhausted = true;
            note(list_.source +
                 (problem.code == daySpent.code ? "_daily_budget_exhausted" : "_budget_exhausted"));
        }
    }
    bool enough() {
        return generation->complete || generation->capped ||
               graph_.read(list_, *generation, 0, 0, refresh_).count >= need_;
    }

    void pause(Clock::duration time) const {
        const auto until = Clock::now() + time;
        if (until >= budget_.deadline)
            throw kTimeout;
        while (Clock::now() < until) {
            if (budget_.stop.stop_requested())
                throw kCancelled;
            std::this_thread::sleep_for(
                std::min<Clock::duration>(until - Clock::now(), std::chrono::milliseconds(50)));
        }
    }

    Json request(const std::string& path) {
        if (const auto access = checkProviderAccess(service_.provider); !access)
            throw access.error();
        if (const auto key = checkProviderKey(service_.provider); !key)
            throw key.error();
        for (bool again = false;; again = true) {
            if (used == service_.limit)
                throw budgetSpent;
            for (;;) {
                const auto wait = graph_.take(list_.source, service_.rate);
                if (!wait)
                    throw daySpent;
                if (*wait == 0)
                    break;
                pause(std::chrono::milliseconds(*wait));
            }
            ++used;
            auto reply = providerJson(service_.provider, path, budget_);
            if (reply)
                return std::move(*reply);
            if (reply.error().code != std::string_view("rate_limited") || again)
                throw reply.error();
            note(list_.source + "_throttled_retry");
            pause(std::chrono::seconds(1));
        }
    }

    Json lookUp(const std::string& path, const std::string& plain) {
        try {
            return request(path);
        } catch (const Failure& problem) {
            if (problem.code != std::string_view("not_found") || plain.empty())
                throw;
        }
        return request(plain);
    }

    // Another process can add the same page first. Its work is then used.
    void add(const ListPage& page) {
        if (!graph_.add(list_, *generation, page))
            if (auto latest = graph_.latest(list_))
                generation = std::move(latest);
    }

    void openAlexLists() {
        const auto known = graph_.sourceId(subject_.id, list_.source);
        const auto select = std::string("?select=") + fields + ",referenced_works,related_works";
        const auto row = lookUp(
            "/works/" + (known.empty() ? subject_.openAlex : known) + select,
            known.empty() && !subject_.plain.empty() ? "/works/" + subject_.plain + select : "");
        auto work = openAlexWork(row);
        addSubject(work, subject_);
        ListPage page;
        std::set<std::string> seen;
        const auto name = list_.direction == "refs" ? "referenced_works" : "related_works";
        for (const auto& url : row.value(name, Json::array()))
            if (auto key = shortId(url); seen.insert(key).second)
                page.rows.push_back(
                    {{{{"openalex", std::move(key)}}, {}, {}, {}, {}}, {}, {}, {}, {}});
        // An empty list usually means that OpenAlex could not read one.
        if (page.rows.empty()) {
            graph_.describe(work, list_.source);
            return note(list_.source + "_" + list_.direction + "_empty");
        }
        generation = graph_.start(list_, work);
        page.total = page.rows.size();
        page.complete = true;
        add(page);
    }

    void openAlexCiting() {
        auto known = graph_.sourceId(subject_.id, list_.source);
        GraphWork work{{{"openalex", known}}, {}, {}, {}, {}};
        if (known.empty()) {
            const auto select = std::string("?select=") + fields;
            work = openAlexWork(
                lookUp("/works/" + subject_.openAlex + select,
                       subject_.plain.empty() ? "" : "/works/" + subject_.plain + select));
            known = work.ids.front().value;
            addSubject(work, subject_);
        }
        if (!generation || refresh_)
            generation = graph_.start(list_, work);
        for (bool restarted = false; !enough();) {
            const auto cursor = generation->cursor;
            const auto have = graph_.read(list_, *generation, 0, 0, refresh_).count;
            const auto size = std::clamp(need_ - have, 25uz, 200uz);
            Json reply;
            try {
                reply =
                    request("/works?filter=cites:" + known + "&per_page=" + std::to_string(size) +
                            "&cursor=" + (cursor.empty() ? "*" : encodeComponent(cursor)) +
                            "&select=" + fields);
            } catch (const Failure& problem) {
                if (problem.code != std::string_view("request_rejected") || cursor.empty() ||
                    restarted)
                    throw;
                restarted = true; // Cursors expire.
                note("openalex_cursor_restarted");
                generation = graph_.start(list_, work);
                continue;
            }
            ListPage page;
            for (const auto& row : reply.at("results"))
                page.rows.push_back({openAlexWork(row), {}, {}, {}, {}});
            page.total = reply.at("meta").at("count").get<std::size_t>();
            const auto next = reply.at("meta").find("next_cursor");
            page.complete = page.rows.empty() || next == reply.at("meta").end() || next->is_null();
            if (!page.complete)
                page.cursor = next->get<std::string>();
            add(page);
        }
    }

    void scholarList() {
        auto known = graph_.sourceId(subject_.id, list_.source);
        GraphWork work{{{"semantic_scholar", known}}, {}, {}, {}, {}};
        if (known.empty()) {
            work = scholarWork(request("/paper/" + subject_.scholar + "?fields=" + paperFields));
            if (work.ids.empty() || work.ids.front().scheme != "semantic_scholar")
                throw Failure{"invalid_response", "Expected a Semantic Scholar paper."};
            known = work.ids.front().value;
            addSubject(work, subject_);
        }
        const bool refs = list_.direction == "refs";
        bool fresh = refresh_;
        while (fresh || !generation || !enough()) {
            std::size_t offset = 0;
            if (generation && !fresh)
                std::from_chars(generation->cursor.data(),
                                generation->cursor.data() + generation->cursor.size(), offset);
            const auto have = offset ? graph_.read(list_, *generation, 0, 0, refresh_).count : 0uz;
            const auto size = std::min(std::clamp(need_ - std::min(need_, have), 25uz, 500uz),
                                       scholarCap - offset);
            if (!generation || fresh)
                generation = graph_.start(list_, work);
            fresh = false;
            const auto reply =
                request("/paper/" + encodeComponent(known) + (refs ? "/references" : "/citations") +
                        "?fields=contexts,intents,isInfluential," + paperFields +
                        "&offset=" + std::to_string(offset) + "&limit=" + std::to_string(size));
            // Publishers can withhold a list. It is then empty.
            if (refs && offset == 0 && (reply.at("data").is_null() || reply.at("data").empty())) {
                generation.reset();
                return note("semantic_scholar_refs_empty");
            }
            ListPage page;
            for (const auto& row : reply.at("data"))
                page.rows.push_back(citation(row, row.at(refs ? "citedPaper" : "citingPaper")));
            const auto next = reply.find("next");
            page.complete = next == reply.end() || next->is_null();
            if (!page.complete) {
                const auto after = next->get<std::size_t>();
                if (after <= offset)
                    throw Failure{"invalid_response", "The list did not go on."};
                page.capped = after >= scholarCap;
                page.cursor = std::to_string(after);
            }
            add(page);
        }
    }

    static Citation citation(const Json& row, const Json& paper) {
        Citation result;
        if (paper.is_object())
            result.work = scholarWork(paper);
        if (result.work.ids.empty()) {
            Json raw = {
                {"doi", nullptr}, {"paperId", nullptr}, {"title", nullptr}, {"year", nullptr}};
            if (paper.is_object())
                for (const auto* name : {"title", "year"})
                    raw[name] = paper.value(name, Json());
            result.raw = raw.dump(-1, ' ', false, Json::error_handler_t::replace);
        }
        auto texts = [&](const char* name) {
            const auto it = row.find(name);
            return it != row.end() && it->is_array() ? it->get<std::vector<std::string>>()
                                                     : std::vector<std::string>{};
        };
        result.intents = texts("intents");
        result.contexts = texts("contexts");
        if (const auto it = row.find("isInfluential"); it != row.end() && it->is_boolean())
            result.influential = it->get<bool>();
        return result;
    }

    CitationGraph& graph_;
    const Subject& subject_;
    const Service& service_;
    ListName list_;
    std::size_t need_;
    bool refresh_;
    ProviderBudget budget_;
    std::vector<std::string>& notes_;
};
} // namespace

Outcome<Json> citations(const LocalPolicy& policy, const Json& args, ProviderBudget budget) try {
    const auto direction = args.at("direction").get<std::string>();
    const auto limit = args.value("limit", 10uz), offset = args.value("offset", 0uz);
    if (limit < 1 || limit > 25)
        return std::unexpected(Failure{"invalid_input", "limit must be between 1 and 25."});
    if (offset > 100000)
        return std::unexpected(Failure{"invalid_input", "citation offset must be at most 100000."});
    const auto id = resolveSubject(policy, args.at("hit_id").get_ref<const std::string&>());
    if (!id)
        return std::unexpected(id.error());

    const bool contexts = !args.value("include", Json::array()).empty();
    const bool refresh = args.value("refresh", false);
    const auto providerAllowed = checkProviderAccess(Provider::OpenAlex);
    const auto storePath = platform::dataBase().empty()
                               ? std::filesystem::path{}
                               : platform::dataBase() / "paperbridge/citegraph.sqlite";
    if (!providerAllowed) {
        std::error_code existsEc;
        if (refresh || storePath.empty() || !std::filesystem::exists(storePath, existsEc) ||
            existsEc)
            return std::unexpected(providerAllowed.error());
    }
    Json result = {{"hit_id", id->hitId},
                   {"direction", direction},
                   {"limit", limit},
                   {"offset", offset},
                   {"hits", Json::array()},
                   {"count_kind", "unknown"},
                   {"total_count", nullptr},
                   {"has_more", false},
                   {"truncated", true},
                   {"coverage", Json::array()},
                   {"diagnostics", Json::object()}};
    std::vector<std::string> notes;
    CitationGraph graph(storePath);
    if (!graph.kept())
        notes.push_back("citation_store_unavailable");

    // A page comes from one service, so that offsets keep their meaning.
    std::vector<const Service*> order{&openAlex};
    if (direction != "related") {
        auto stored = [&](const Service& service) {
            return graph.latest({id->id, direction, adapter(service.provider).name}).has_value();
        };
        // Only Semantic Scholar has contexts. A list that is already read from it goes on there.
        const bool first = contexts || (!refresh && stored(scholar) && !stored(openAlex));
        order.insert(first ? order.begin() : order.end(), &scholar);
    }
    auto& diagnostics = result["diagnostics"];
    Neighbors page;
    std::optional<Generation> chosen;
    Provider source = Provider::OpenAlex;
    bool stuck = false;
    for (const auto* service : order) {
        const auto* name = adapter(service->provider).name;
        if ((service == &openAlex ? id->openAlex : id->scholar).empty() &&
            graph.sourceId(id->id, name).empty()) {
            noteSource(result, "sources_skipped", name, "unsupported_id");
            continue;
        }
        Reader reader(graph, *id, *service, direction, offset + limit, refresh, budget, notes);
        reader.load();
        Neighbors found;
        if (reader.generation) {
            found = graph.read(reader.list(), *reader.generation, offset, limit);
            if (service == &openAlex && direction != "cited_by")
                // Descriptions can show that two rows are one paper, which moves another one up.
                for (int pass = 0; pass < 2 && !reader.failure && !reader.exhausted; ++pass) {
                    reader.describe(found);
                    found = graph.read(reader.list(), *reader.generation, offset, limit);
                }
        }
        if (budget.stop.stop_requested())
            return std::unexpected(kCancelled);
        if (reader.failure) {
            const std::string_view code = reader.failure->code;
            const bool skipped = code == "missing_api_key" || code == "invalid_api_key" ||
                                 code == "provider_disabled";
            noteSource(result, skipped ? "sources_skipped" : "sources_failed", name, code);
        } else
            diagnostics["sources_ok"].push_back(name);
        if (reader.used)
            diagnostics["budget"].push_back({{"source", name},
                                             {"limit", service->limit},
                                             {"used", reader.used},
                                             {"exhausted", reader.exhausted}});
        if (!reader.generation || (chosen && !found.count))
            continue;
        chosen = std::move(reader.generation);
        page = std::move(found);
        source = service->provider;
        stuck = reader.failure.has_value();
        if (!graph.latest(reader.list()))
            notes.push_back("identity_conflict"); // The IDs belong to different stored papers.
        if (chosen->complete || page.count)
            break;
    }
    if (!notes.empty())
        diagnostics["notes"] = notes;
    if (!chosen) {
        if (!providerAllowed)
            return std::unexpected(providerAllowed.error());
        return result;
    }
    if (chosen->capped)
        diagnostics["notes"].push_back("semantic_scholar_offset_cap");
    Json coverage = {{"source", adapter(source).name}, {"generation", chosen->number},
                     {"fetched", chosen->fetched},     {"complete", chosen->complete},
                     {"capped", chosen->capped},       {"started_at", chosen->startedAt}};
    if (!chosen->finishedAt.empty())
        coverage["finished_at"] = chosen->finishedAt;
    if (chosen->total)
        coverage["total_reported"] = *chosen->total;
    result["coverage"].push_back(std::move(coverage));
    const auto next = offset + page.rows.size();
    // After a failure with nothing to show, the same call would only fail again.
    if (next < page.count ||
        (!chosen->complete && !chosen->capped && (!page.rows.empty() || !stuck))) {
        result["has_more"] = true;
        result["next_offset"] = next;
    }
    result["truncated"] = !chosen->complete;
    if (chosen->complete || chosen->total) {
        result["total_count"] =
            chosen->complete ? page.count : std::max(page.count, *chosen->total);
        result["count_kind"] = chosen->complete ? "exact" : "estimate";
    }
    bool untitled = false;
    for (auto& row : page.rows) {
        untitled = untitled || row.work.title.empty();
        auto hit = project(std::move(row), source, direction, contexts);
        hit["truncated"] = !chosen->complete;
        result["hits"].push_back(std::move(hit));
    }
    if (untitled && !std::ranges::contains(notes, "metadata_incomplete"))
        diagnostics["notes"].push_back("openalex_works_undescribed");
    SearchRequest request;
    request.stop = budget.stop;
    request.deadline = budget.deadline;
    if (auto marked = annotateCached(policy, result, request, {}); !marked)
        return std::unexpected(marked.error());
    finishPage(result, {});
    return result;
} catch (const Json::exception&) {
    return std::unexpected(Failure{"invalid_response", "Expected a citation provider result."});
} catch (Failure error) {
    return std::unexpected(error);
}
} // namespace paperbridge
