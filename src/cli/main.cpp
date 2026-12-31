#include "browser.hpp"
#include "changes.hpp"
#include "completions.hpp"
#include "config.hpp"
#include "console.hpp"
#include "fetch.hpp"
#include "mcp.hpp"
#include "skill.hpp"
#include "update.hpp"
#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/discovery.hpp>
#include <paperbridge/app/grimmory.hpp>
#include <paperbridge/app/import.hpp>
#include <paperbridge/app/library.hpp>
#include <paperbridge/app/mirror.hpp>
#include <paperbridge/app/open.hpp>
#include <paperbridge/app/pdf.hpp>
#include <paperbridge/app/platform.hpp>
#include <paperbridge/app/policy.hpp>
#include <paperbridge/app/providers.hpp>
#include <paperbridge/app/records.hpp>
#include <paperbridge/app/research.hpp>
#include <paperbridge/app/yams.hpp>

#include <nlohmann/json.hpp>
#include <CLI/CLI.hpp>
#include <curl/curl.h>

#include <charconv>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <thread>
#include <utility>

namespace {
using namespace paperbridge;
using Json = nlohmann::json;
namespace fs = std::filesystem;

using console::report;

// Metadata comes from outside. Keep it on one line and away from the terminal's controls.
std::string oneLine(std::string text) {
    for (char& c : text)
        if (static_cast<unsigned char>(c) < ' ' || c == '\x7f')
            c = ' ';
    return text;
}

// Under a title: who, when and where, then the abstract if it was asked for.
void describeHit(const Json& hit) {
    std::vector<std::string> parts;
    const auto authors = hit.value("authors", Json::array());
    std::string names;
    for (std::size_t n = 0; n < std::min(authors.size(), 3uz); ++n)
        names += (n ? "; " : "") + authors[n].get<std::string>();
    if (authors.size() > 3 || hit.value("truncation", Json::object()).value("authors", false))
        names += " et al.";
    for (auto& part : {names, hit.value("year", ""), hit.value("venue", "")})
        if (!part.empty())
            parts.push_back(oneLine(part));
    for (std::size_t n = 0; n < parts.size(); ++n)
        std::cout << (n ? " | " : "    ") << parts[n];
    if (!parts.empty())
        std::cout << '\n';
    if (const auto text = hit.value("abstract", ""); !text.empty())
        std::cout << "    " << oneLine(text) << '\n';
}

int printSearch(Outcome<Json> page, bool json, bool mixed, bool remote = false) {
    if (!page)
        return report(page.error(), json);
    if (json) {
        std::cout << *page << '\n';
        return 0;
    }
    if (mixed) {
        for (const auto& failure : page->at("diagnostics").value("sources_failed", Json::array()))
            std::cerr << failure.at("source").get<std::string>()
                      << " failed: " << failure.at("reason").get<std::string>() << '\n';
    }
    const auto& hits = page->at("hits");
    if (remote && hits.empty())
        std::cout << "No Grimmory results on this page.\n";
    else if (hits.empty())
        std::cout << (mixed ? "No matches on this page.\n" : "No cached matches on this page.\n");
    for (const auto& hit : hits) {
        if (hit.contains("grimmory_book_id"))
            std::cout << "book:" << hit.at("grimmory_book_id").get<std::string>() << "  ";
        if (!hit.at("next").empty())
            std::cout << hit.at("hit_id").get<std::string>() << "  ";
        else
            std::cout << "grimmory  ";
        std::cout << oneLine(hit.at("title").get<std::string>()) << '\n';
        describeHit(hit);
    }
    if (remote && page->contains("next_offset"))
        std::cerr << "Continue with --offset " << page->at("next_offset") << '\n';
    if (!remote && !mixed && !hits.empty())
        std::cerr << "Open with papers open ID.\n";
    return 0;
}

// Say that corpus.json has rows that commands skip.
void noteDamaged(Json& output, std::size_t count, bool json) {
    if (!count)
        return;
    output["damaged_records"] = count;
    if (!json)
        std::cerr << "Skipped " << count << " damaged record" << (count == 1 ? "" : "s")
                  << " in corpus.json. Add the paper's file again to repair it.\n";
}

int showStatus(const LocalPolicy& policy, bool corpusOnly, bool online, bool json) {
    const bool present = fs::exists(policy.corpus / "corpus.json");
    std::size_t count = 0, damaged = 0;
    if (present) {
        if (const auto stats = readCachedCatalogStats(policy.corpus); stats) {
            count = stats->count;
            damaged = stats->damaged;
        } else {
            auto catalog = loadCatalog(policy.corpus, &damaged);
            if (!catalog) {
                return report(catalog.error(), json);
            }
            count = (*catalog)->size();
            if (auto papers = cachedPapers(policy.corpus); papers)
                static_cast<void>(papers);
        }
    }
    Json corpus{{"ready", present}, {"papers", count}};
    noteDamaged(corpus, damaged, json);
    if (corpusOnly) {
        if (json)
            std::cout << corpus << '\n';
        else
            std::cout << "Stored papers: " << count << '\n';
        return 0;
    }
    const auto library = resolveLibraryPolicy();
    const auto writes = checkWriteAccess();
    const auto providers = checkProviderAccess(Provider::Crossref);
    struct Row {
        const char *name, *label, *problem;
    };
    const Row permissions[] = {
        {"providers", "External sources", providers ? nullptr : providers.error().reason},
        {"library", "Zotero library", library ? nullptr : library.error()},
        {"changes", "Zotero changes", writes ? nullptr : writes.error().reason},
        {"browser", "Fetch with Chrome",
         permitted(Permission::Browser)
             ? nullptr
             : "Set allow_browser = true in config.toml to use your signed-in browser."}};
    Json allowed = Json::object();
    for (const auto& [name, label, problem] : permissions) {
        allowed[name] = {{"allowed", !problem}};
        if (problem)
            allowed[name]["reason"] = problem;
    }
    if (library)
        allowed["library"]["mode"] = library->mode;
    std::string answer;
    if (library && online) {
        LibrarySession session;
        const auto reply =
            readLibrary(LibraryRead::Collections, {{"limit", 1}, {"offset", 0}},
                        {session, {}, SearchRequest::Clock::now() + std::chrono::seconds(10)});
        allowed["library"]["answers"] = reply.has_value();
        if (!reply)
            allowed["library"]["problem"] = reply.error().reason;
        answer = reply ? ", and it answers" : std::string(", but: ") + reply.error().reason;
    }
    const bool connect = !library && permitted(Permission::Library);
    if (connect)
        allowed["library"]["try"] = {"paperbridge config init"};
    if (json) {
        // Nothing here was contacted. This says what commands may contact.
        const bool offline = !providers && !library && allowed.at("browser").at("allowed") == false;
        std::cout << Json{{"network", offline ? "local_only" : "allowed"},
                          {"paperseed", corpus},
                          {"permissions", allowed}}
                  << '\n';
        return 0;
    }
    std::cout << "Stored papers: " << count << '\n';
    for (const auto& [name, label, problem] : permissions)
        std::cout << label << ": " << (problem ? std::string("off. ") + problem : "on")
                  << (std::string_view(name) == "library" ? answer : "") << '\n';
    if (connect)
        std::cout << "Connect Zotero with paperbridge config init.\n";
    return 0;
}

bool appendAudit(const fs::path& path, const Json& record) {
    if (path.extension() != ".jsonl") {
        return false;
    }
    std::error_code error;
    const auto type = fs::symlink_status(path, error).type();
    if (type != fs::file_type::not_found &&
        (type != fs::file_type::regular || fs::hard_link_count(path, error) != 1)) {
        return false;
    }
    std::ofstream stream(path, std::ios::app);
    stream << record << '\n';
    stream.close();
    return stream.good();
}
constexpr Failure auditFailed{"audit_failed",
                              "Use --audit-jsonl with a dedicated writable .jsonl file."};

// Adds the record to the user's YAMS store. yams is an external program and optional.
bool addToYams(const std::string& query, const Json& record) {
    std::error_code error;
    const platform::StagedFile file(fs::temp_directory_path(error), "paperbridge-search-",
                                    record.dump() + '\n');
    if (error || !file.ready())
        return false;
    // yams splits metadata at commas and rejects control characters.
    std::string text, slug;
    bool prevSpace = true;
    for (const char c : query) {
        const auto uc = static_cast<unsigned char>(c);
        const bool badMeta = c == ',' || c == '=' || uc < ' ' || uc == 0x7f;
        const bool isSpace = badMeta || c == ' ';
        if (isSpace) {
            if (!prevSpace && text.size() < 200) {
                text += ' ';
                prevSpace = true;
            }
        } else if (text.size() < 200) {
            text += c;
            prevSpace = false;
        }
        const bool word =
            (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (slug.size() < 60 && (word || (!slug.empty() && slug.back() != '-')))
            slug += word ? static_cast<char>(std::tolower(uc)) : '-';
    }
    while (text.ends_with(' '))
        text.pop_back();
    while (slug.ends_with('-'))
        slug.pop_back();
    if (slug.empty())
        slug = "query";
    const auto count = [&](const char* key) {
        return std::string(key) + "=" + record.at(key).dump();
    };
    auto yams = platform::Program::start(
        {"yams", "add", file.path().string(), "--name",
         "paperbridge/search-audit/" + record.at("timestamp_unix_ms").dump() + "-" + slug +
             ".jsonl",
         "-t", "paperbridge,search-audit", "-m", "query=" + text, "-m", count("total_count"), "-m",
         count("returned_count"), "--mime-type", "application/x-ndjson"});
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (yams && std::chrono::steady_clock::now() < end) {
        if (const auto status = yams->ended())
            return *status == 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (yams)
        yams->terminate();
    return false;
}
Outcome<std::string> readInput(const std::string& name) {
    // Follow a link that the user named, but keep its own name.
    std::error_code error;
    auto bytes = loadFile(fs::canonical(name, error));
    if (error || !bytes)
        return std::unexpected(Failure{
            "invalid_input", "Could not read the file. Pass a readable file up to 64 MiB."});
    return bytes;
}

struct Addition {
    std::string file, metadata, title, license;
    bool noFulltext = false;
};

int addPaper(const LocalPolicy& policy, const Addition& input, bool setTitle, bool setLicense,
             bool json) {
    auto bytes = readInput(input.file);
    if (!bytes)
        return report(bytes.error(), json);
    ImportRequest incoming;
    if (!input.metadata.empty()) {
        auto raw = readInput(input.metadata);
        if (!raw)
            return report(raw.error(), json);
        const auto parsed = Json::parse(*raw, nullptr, false);
        auto fields = importFields(parsed);
        if (!fields)
            return report(fields.error(), json);
        incoming.metadata = std::move(*fields);
        if (incoming.metadata.contains("license"))
            incoming.metadata["license"] =
                licenseName(incoming.metadata.at("license").get<std::string>());
    }
    if (setTitle)
        incoming.metadata["title"] = input.title;
    if (setLicense)
        incoming.metadata["license"] = licenseName(input.license);
    incoming.bytes = std::move(*bytes);
    incoming.name = fs::path(input.file).filename();
    incoming.fulltext = !input.noFulltext;
    incoming.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    auto imported = importPaper(policy.corpus, incoming);
    if (!imported)
        return report(imported.error(), json);
    // The paper is saved. A failed index only delays searching its text.
    const bool indexed = indexStoredPaper(policy.corpus, imported->paper);
    Json copied = Json::object();
    copyToYams(policy.corpus, imported->paper.at("metadata").at("id").get<std::string>(), {},
               copied);
    if (json) {
        if (!indexed)
            imported->paper["indexed"] = false;
        if (copied.contains("yams_indexed"))
            imported->paper["yams_indexed"] = copied.at("yams_indexed");
        std::cout << imported->paper << '\n';
        return 0;
    }
    const auto& saved = imported->paper.at("metadata");
    std::cout << "paperseed:" << saved.at("id").get<std::string>() << "  "
              << saved.at("title").get<std::string>() << '\n';
    if (!indexed)
        std::cerr << "Saved, but its text is not searchable yet. Run papers reindex.\n";
    if (!copied.value("yams_indexed", true))
        std::cerr << "Saved, but not added to YAMS. Check yams doctor.\n";
    return 0;
}

int listPapers(const LocalPolicy& policy, std::size_t limit, std::size_t offset, bool json) {
    Json hits = Json::array();
    std::size_t totalCount = 0;
    std::size_t damaged = 0;
    if (fs::exists(policy.corpus / "corpus.json")) {
        if (auto cached = readCachedCatalogSummaries(policy.corpus, offset, limit, &totalCount,
                                                     &damaged);
            cached) {
            bool parsedAll = true;
            for (const auto& raw : *cached) {
                auto parsed = Json::parse(raw, nullptr, false);
                if (parsed.is_discarded() || !parsed.is_object()) {
                    parsedAll = false;
                    break;
                }
                hits.push_back(std::move(parsed));
            }
            if (!parsedAll) {
                hits = Json::array();
                auto catalog = loadCatalog(policy.corpus, &damaged);
                if (!catalog)
                    return report(catalog.error(), json);
                const auto& rows = **catalog;
                totalCount = rows.size();
                for (auto n = offset; n < rows.size() && hits.size() < limit; ++n)
                    hits.push_back(paperSummary(policy.corpus, rows.at(n)));
            }
        } else {
            auto catalog = loadCatalog(policy.corpus, &damaged);
            if (!catalog)
                return report(catalog.error(), json);
            const auto& rows = **catalog;
            totalCount = rows.size();
            for (auto n = offset; n < rows.size() && hits.size() < limit; ++n)
                hits.push_back(paperSummary(policy.corpus, rows.at(n)));
            if (auto papers = cachedPapers(policy.corpus); papers)
                static_cast<void>(papers);
        }
    }
    const auto end = std::min(totalCount, offset) + hits.size();
    Json page = Json::object();
    noteDamaged(page, damaged, json);
    if (!json) {
        for (const auto& hit : hits)
            std::cout << hit.at("hit_id").get<std::string>() << "  "
                      << hit.at("title").get<std::string>() << '\n';
        if (totalCount == 0)
            std::cout << "No stored papers. Add one with papers add FILE.\n";
        if (end < totalCount)
            std::cerr << "Continue with --offset " << end << '\n';
        return 0;
    }
    page.update({{"hits", std::move(hits)},
                 {"total_count", totalCount},
                 {"count_kind", "exact"},
                 {"limit", limit},
                 {"offset", offset},
                 {"has_more", end < totalCount}});
    if (end < totalCount)
        page["next_offset"] = end;
    std::cout << page << '\n';
    return 0;
}

int exportPapers(const LocalPolicy& policy, const std::string& id, bool jsonOut, bool jsonFormat,
                 const std::string& outPath = {}) {
    Json rows = Json::array();
    std::size_t damaged = 0;
    if (!id.empty()) {
        auto stored = findPaper(policy.corpus, id);
        if (stored)
            rows.push_back(std::move(*stored));
        else
            return report(stored.error(), jsonOut);
    } else if (fs::exists(policy.corpus / "corpus.json")) {
        auto catalog = loadCatalog(policy.corpus, &damaged);
        if (!catalog)
            return report(catalog.error(), jsonOut);
        rows = **catalog;
    }
    std::string payload;
    if (jsonFormat) {
        Json exported = Json::object();
        if (outPath.empty())
            noteDamaged(exported, damaged, jsonOut);
        exported["papers"] = rows;
        payload = exported.dump() + '\n';
    } else {
        for (const auto& row : rows) {
            payload += bibtex(row.at("paper").at("metadata"));
            if (rows.size() > 1)
                payload.push_back('\n');
        }
    }
    if (!outPath.empty()) {
        if (outPath.ends_with('/') || outPath.ends_with('\\'))
            return report(Failure{"invalid_input", "Export --out must be a file path."}, jsonOut);
        const fs::path dst(outPath);
        auto checkPathSafe = [](const fs::path& p) -> bool {
            std::error_code ec;
            fs::path cur;
            for (const auto& comp : p) {
                cur /= comp;
                const auto st = fs::symlink_status(cur, ec);
                if (ec) {
                    if (ec == std::errc::no_such_file_or_directory) {
                        ec.clear();
                        continue;
                    }
                    return false;
                }
                if (fs::is_symlink(st))
                    return false;
            }
            return true;
        };
        std::error_code dstEc;
        const auto dstStatus = fs::symlink_status(dst, dstEc);
        if (!dstEc && (fs::is_symlink(dstStatus) || fs::is_directory(dstStatus)))
            return report(
                Failure{"invalid_input", "Export --out must not be a symlink or directory."},
                jsonOut);
        if (!checkPathSafe(dst))
            return report(Failure{"invalid_input", "Refusing to write export through a symlink."},
                          jsonOut);
        if (dst.has_parent_path()) {
            std::error_code ec;
            fs::create_directories(dst.parent_path(), ec);
            if (ec)
                return report(Failure{"io_error", "Could not create export output directory."},
                              jsonOut);
        }
        const fs::path parent = dst.has_parent_path() ? dst.parent_path() : fs::current_path();
        if (!checkPathSafe(parent) || !checkPathSafe(dst))
            return report(Failure{"invalid_input", "Refusing to write export through a symlink."},
                          jsonOut);
        platform::StagedFile staged(parent, ".paperbridge-export-", payload);
        if (!staged.ready() || !staged.replace(dst))
            return report(Failure{"io_error", "Could not write export file."}, jsonOut);
        Json summary = {{"exported", rows.size()},
                        {"format", jsonFormat ? "json" : "bibtex"},
                        {"out", dst.string()}};
        noteDamaged(summary, damaged, jsonOut);
        if (jsonOut)
            std::cout << summary << '\n';
        else
            std::cout << "Exported " << rows.size() << " papers to " << dst.string() << '\n';
        return 0;
    }
    if (!jsonFormat) {
        Json ignored = Json::object();
        noteDamaged(ignored, damaged, jsonOut);
    }
    std::cout << payload;
    return 0;
}

// The complete text of any paper that open_paper can read.
Outcome<std::string> wholeText(Tools& tools, Json args) {
    std::string text;
    args.update({{"want", Json::array({"fulltext"})}, {"max_chars", 32000}, {"timeout_ms", 60000}});
    for (;;) {
        auto page = tools.run("open_paper", args);
        if (!page)
            return std::unexpected(page.error());
        const auto& body = page->at("fulltext");
        text += body.at("content").get_ref<const std::string&>();
        if (!body.contains("next_offset"))
            return text;
        args["offset"] = body.at("next_offset");
    }
}

// A command word that its group does not have, or an empty string.
std::string unknownCommand(const CLI::App& app, const std::vector<std::string>& words) {
    const auto* group = &app;
    for (const auto& word : words) {
        if (word.starts_with('-'))
            continue;
        if (group->get_subcommands([](const CLI::App*) { return true; }).empty())
            return {};
        const auto* next = group->get_subcommand_no_throw(word);
        if (!next)
            return word;
        group = next;
    }
    return {};
}
} // namespace

int main(int argc, char** argv) {
    struct CurlGlobal {
        CurlGlobal() { curl_global_init(CURL_GLOBAL_DEFAULT); }
        ~CurlGlobal() { curl_global_cleanup(); }
    } curlGlobal;
    platform::prepareStreams();
    if (argc == 2 && std::string_view(argv[1]) == kPdfText)
        return writePdfText();
    CLI::App app{"Search, read and keep research papers."};
    app.name("paperbridge");
    // Windows would read a value such as /x as an option.
    app.allow_windows_style_options(false);
    bool json = false;
    app.add_flag("--json", json, "Emit JSON");
    app.set_version_flag("--version", "paperbridge " PAPERBRIDGE_VERSION);
    app.require_subcommand(1, 1);
    auto group = [&](const char* name, const char* help) {
        return app.add_subcommand(name, help)->require_subcommand(1, 1)->fallthrough();
    };

    bool allowGrimmory = false;
    std::string profile = "core";
    auto* serve = app.add_subcommand("serve", "Run the MCP server over stdio");
    serve
        ->add_option("--profile", profile,
                     "core: search and open (default); full: also library, "
                     "citation, Vox and change tools")
        ->check(CLI::IsMember({"core", "full"}));
    serve->add_flag("--allow-grimmory", allowGrimmory,
                    "Permit explicit Grimmory searches without writing snapshots");
    auto* status =
        app.add_subcommand("status",
                           "Show stored papers and what is allowed. Offline without --online")
            ->fallthrough();
    bool online = false;
    status->add_flag("--online", online, "Also ask Zotero whether it answers");
    auto* guide = app.add_subcommand("skill", "Print the guide for agents")->fallthrough();

    auto* papers = group("papers", "Find, read and keep papers");
    auto command = [](CLI::App* parent, const char* name, const char* help) {
        return parent->add_subcommand(name, help)->fallthrough();
    };
    std::string id, attachment;
    auto target = [&](CLI::App* sub, const char* help) {
        sub->add_option("ID", id, help)->required();
    };
    constexpr auto anyId =
        "Any ID from search or list, or a DOI, arXiv ID, ISBN, URL or Zotero key";
    constexpr auto storedId =
        "Any ID of a stored paper: hit ID, hash prefix, DOI, arXiv ID or ISBN";

    auto* search =
        command(papers, "search", "Search stored papers and, when allowed, external sources");
    SearchRequest query;
    int timeoutMs = 6000;
    search
        ->add_option("--timeout-ms", timeoutMs,
                     "Shared search deadline in milliseconds (default 6000)")
        ->check(CLI::Range(1, 60000));
    std::string cache, detail = "compact";
    std::vector<std::string> sources;
    std::size_t abstractChars = 280;
    search->add_option("QUERY,-q,--query", query.query, "Title, topic, text phrase or DOI")
        ->required();
    search
        ->add_option("--sources", sources,
                     "Comma-separated: paperseed (stored papers), research, grimmory, arxiv, "
                     "crossref, openalex, ... Default: all that are allowed")
        ->delimiter(',')
        ->allow_extra_args(false)
        ->transform([](const std::string& name) {
            const auto known = console::sourceName(name);
            if (known.empty())
                throw CLI::ValidationError("--sources", "Unknown source: " + name);
            return known;
        });
    search->add_option("--cache", cache, "Stored papers: only, include, auto (default) or off")
        ->check(CLI::IsMember({"only", "include", "auto", "off"}));
    search->add_option("--limit", query.limit, "Page size (default 10)")->check(CLI::Range(1, 50));
    auto* window = search
                       ->add_option("--per-source", query.perSource,
                                    "Candidate window per source (default 10; "
                                    "max 50 with grimmory)")
                       ->check(CLI::Range(1, 200));
    search->add_option("--offset", query.offset, "Zero-based result offset");
    search->add_option("--detail", detail, "compact (default) or full, which adds abstracts")
        ->check(CLI::IsMember({"compact", "full"}));
    search->add_option("--abstract-max-chars", abstractChars,
                       "Abstract length with --detail full (default 280; 0: no limit)");
    search->add_flag("--snippets", query.snippets,
                     "Include FTS5 full-text match snippets on local hits");
    std::string yearFilter;
    search->add_option("--year", yearFilter,
                       "Filter local hits by year or inclusive range (e.g. 2024 or 2020-2026)");
    search->add_option("--author", query.authorFilter,
                       "Filter local hits by author substring (case-insensitive)");
    search
        ->add_option("--sort", query.sortBy,
                     "Order local hits by relevance (default), year-desc, or year-asc")
        ->check(CLI::IsMember({"relevance", "year-desc", "year-asc"}));
    std::string searchLog;
    bool logYams = false;
    search->add_option("--audit-jsonl", searchLog,
                       "Append the query and this page of results to a dedicated .jsonl file");
    search->add_flag("--log-yams", logYams, "Add the same record to your YAMS store (needs yams)");

    auto* open = command(papers, "open", "Read a paper: metadata, text, structure or a chapter");
    target(open, anyId);
    std::vector<std::string> want;
    std::string selector, audit;
    std::size_t maxChars = 8000, offset = 0;
    unsigned chapter = 0;
    open->add_option(
            "--want", want,
            "Comma-separated: metadata (default), fulltext, structure, chunks, toc, chapter")
        ->delimiter(',')
        ->allow_extra_args(false)
        ->check(CLI::IsMember({"metadata", "fulltext", "structure", "chunks", "toc", "chapter"}));
    open->add_option("--max-chars", maxChars, "Characters per page (default 8000)")
        ->check(CLI::Range(1, 32000));
    open->add_option("--offset", offset, "UTF-8 byte offset from next_offset");
    auto* chapterOption = open->add_option("--chapter", chapter, "Chapter number of a book");
    open->add_option("--selector", selector, "Field of the structure, such as sections[0].text");
    open->add_option("--attachment,--attachment-key", attachment,
                     "Zotero attachment key to read instead");
    open->add_option("--audit-jsonl", audit,
                     "Append operation, source and view to a dedicated .jsonl file");

    auto* quote = command(papers, "quote", "Quote exact passages with their page");
    target(quote, anyId);
    QuoteRequest passage;
    std::size_t pageNumber = 0;
    quote->add_option("TEXT,--text", passage.text, "Text to find. Omit it to read one --page");
    auto* pageOption = quote->add_option("--page", pageNumber, "Page to search or read, from 1");
    quote->add_option("--context-chars", passage.context, "Characters around a match (default 160)")
        ->check(CLI::Range(0, 4000));
    quote->add_option("--max-snippets", passage.limit, "Most passages to return (default 10)")
        ->check(CLI::Range(1, 100));
    quote->add_flag("--case-sensitive", passage.matchCase, "Match upper and lower case");
    quote->add_option("--attachment,--attachment-key", attachment,
                      "Zotero attachment key to read instead");

    auto* draft = command(papers, "skill", "Draft a SKILL.md from a stored paper or Zotero item");
    target(draft, "Any ID of a stored paper, or a Zotero item key");
    draft->add_option("--attachment,--attachment-key", attachment,
                      "Zotero attachment key to read instead");

    auto* check = command(papers, "check",
                          "Look up a DOI record now, with retraction and correction notices");
    target(check, "DOI, or any ID of a stored paper that has one");
    bool citation = false;
    check->add_flag("--bibtex", citation, "Print a BibTeX entry only");
    auto* list = command(papers, "list", "List stored papers");
    std::size_t listLimit = 50, listOffset = 0;
    list->add_option("--limit", listLimit, "Page size (default 50)")->check(CLI::Range(1, 1000));
    list->add_option("--offset", listOffset, "Zero-based offset");
    auto* add = command(papers, "add", "Store a PDF, text or Markdown file you may keep");
    Addition addition;
    add->add_option("FILE,--file", addition.file, "File to copy into the corpus (up to 64 MiB)")
        ->required();
    add->add_option("--metadata", addition.metadata,
                    "JSON file with title, doi, authors, year, ... Zotero field names also work");
    auto* titleOption = add->add_option(
        "--title", addition.title, "Title (default: the filename, or the title already stored)");
    auto* licenseOption =
        add->add_option("--license", addition.license,
                        "cc0, cc-by, cc-by-sa, public-domain or user-owned-private (default). "
                        "Other values are stored as unknown");
    add->add_flag("--no-fulltext", addition.noFulltext,
                  "Store the file without extracting its text");
    auto* remove = command(papers, "remove", "Delete a stored paper and its files");
    target(remove, storedId);
    auto* exported =
        command(papers, "export", "Print stored papers as BibTeX, JSON or a Grimmory tree");
    exported->add_option("ID", id, "One stored paper. Default: all");
    std::string format, exportOut;
    bool exportLink = false;
    bool exportIncremental = false;
    exported->add_option("--format", format, "bibtex (default), json or grimmory")
        ->check(CLI::IsMember({"bibtex", "json", "grimmory"}));
    exported->add_option("--out", exportOut, "Output file (bibtex/json) or directory (grimmory)");
    exported->add_flag("--link", exportLink, "Hard-link files instead of copying (--format grimmory)");
    exported->add_flag("--incremental", exportIncremental,
                       "Skip papers whose [<id>].pdf already exists in --out (--format grimmory)");
    auto* share = command(papers, "share", "Write a share manifest if the license allows it");
    target(share, storedId);
    bool checkOnly = false;
    share->add_flag("--check", checkOnly, "Only check the license");
    auto* reindex = command(papers, "reindex", "Rebuild the full-text index of stored papers");
    auto* corpusStatus = command(papers, "status", "Count stored papers");
    auto* corpusStatsCmd =
        command(papers, "stats", "Show corpus coverage, year distribution, top venues, and size");
    auto* verify = command(papers, "verify", "Verify stored files against their BLAKE3 hashes");
    bool verifyRepair = false;
    verify->add_flag("--repair", verifyRepair,
                     "Recover valid orphan PDFs into corpus.json and prune invalid orphan files");
    auto* merge = command(papers, "merge", "Merge papers from another corpus into this one");
    std::string mergeSrc;
    merge->add_option("SRC", mergeSrc, "Source corpus directory")->required();
    auto* mirrorGroup =
        papers->add_subcommand("mirror", "Inspect or drain the background mirror retry queue")
            ->require_subcommand(1, 1)
            ->fallthrough();
    auto* mirrorStatus =
        command(mirrorGroup, "status", "Show pending papers in the mirror retry queue");
    auto* mirrorDrain =
        command(mirrorGroup, "drain", "Retry queued papers from the mirror retry queue");
    std::size_t mirrorLimit = 50;
    mirrorDrain
        ->add_option("--limit", mirrorLimit, "Maximum queued papers to retry (default 50)")
        ->check(CLI::Range(1, 1000));
    auto* seedRefs =
        command(papers, "seed-refs", "Queue missing cited papers for a work into mirror-queue.jsonl");
    std::string seedRefId;
    std::size_t seedRefLimit = 25;
    seedRefs->add_option("ID", seedRefId, "Stored paper ID, DOI, or arXiv ID")->required();
    seedRefs->add_option("--limit", seedRefLimit, "Maximum missing refs to queue (default 25)")
        ->check(CLI::Range(1, 200));
    auto* enrich =
        command(papers, "enrich", "Backfill missing authors/venue/year on stored papers via Crossref");
    std::size_t enrichLimit = 20;
    std::size_t enrichConcurrency = 4;
    bool enrichDryRun = false;
    enrich->add_option("--limit", enrichLimit, "Maximum incomplete papers to inspect (default 20)")
        ->check(CLI::Range(1, 200));
    enrich
        ->add_option("--concurrency", enrichConcurrency,
                     "Parallel Crossref lookups (default 4, range 1..8)")
        ->check(CLI::Range(1, 8));
    enrich->add_flag("--dry-run", enrichDryRun, "Preview enrichable papers without modifying corpus.json");

    std::size_t citeLimit = 10, citeOffset = 0;
    bool citeRefresh = false;
    std::string include;
    CLI::App* links[3];
    constexpr const char* directions[] = {"refs", "cited_by", "related"};
    constexpr const char* linkNames[] = {"refs", "cited-by", "related"};
    constexpr const char* linkHelp[] = {"List works that a paper cites",
                                        "List works that cite a paper",
                                        "List related works from OpenAlex"};
    for (int n = 0; n < 3; ++n) {
        links[n] = command(papers, linkNames[n], linkHelp[n]);
        target(links[n], "Any ID of a stored paper, or a DOI, arXiv ID or hit ID");
        links[n]
            ->add_option("--limit", citeLimit, "Page size (default 10)")
            ->check(CLI::Range(1, 25));
        links[n]->add_option("--offset", citeOffset, "Zero-based offset");
        links[n]->add_flag("--refresh", citeRefresh,
                           "Read the list again instead of the stored one");
        if (n < 2)
            links[n]
                ->add_option("--include", include,
                             "contexts: add the citing sentences (Semantic Scholar key)")
                ->check(CLI::IsMember({"contexts"}));
    }
    auto* access = command(papers, "access", "Show the best route to a paper through your library");
    target(access, "DOI or URL");
    bool openLink = false;
    std::string openWith;
    access->add_flag("--open", openLink, "Open the link in your browser");
    access->add_option("--browser", openWith, "Open the link with this program");
    Fetch fetch(*papers);
    std::string bookId, output;
    std::size_t maxBytes = kDownloadLimit;
    auto* download = command(papers, "download",
                             "Download one Grimmory book (30 s timeout). Get the numeric ID from "
                             "papers search --sources grimmory.");
    download->add_option("--grimmory-book-id", bookId, "Numeric book ID in the configured catalog")
        ->required();
    download->add_option("--output", output, "New file in an existing directory; never overwrite")
        ->required();
    download->add_option("--max-bytes", maxBytes, "Byte limit (default and maximum 67108864)");

    auto* library = group("library", "Read your Zotero library");
    Json filters = Json::object();
    std::string qmode, itemType, tag, libraryQuery;
    std::size_t libraryLimit = 10, libraryOffset = 0, index = 0, chunkChars = 1200;
    bool topOnly = false;
    auto* items = command(library, "search", "Search library items");
    auto* collections = command(library, "collections", "List collections");
    auto* read = command(library, "read", "Prepare an item or a search result for reading aloud");
    items->add_option("QUERY,-q,--query", libraryQuery, "Title, creator or year");
    read->add_option("ID", id, "Zotero item key, or any ID of a stored paper");
    read->add_option("-q,--query", libraryQuery,
                     "Read a search result instead: stored papers first, then Zotero");
    read->add_option("--result-index", index, "Which search result to read, from 0");
    read->add_option("--search-limit", libraryLimit, "Search results to consider (default 10)")
        ->check(CLI::Range(1, 50));
    read->add_option("--attachment,--attachment-key", attachment,
                     "Zotero attachment key to read instead");
    read->add_option("--max-chars-per-chunk", chunkChars, "Characters per chunk (default 1200)");
    for (auto* sub : {items, read}) {
        sub->add_option("--qmode", qmode, "titleCreatorYear or everything");
        sub->add_option("--item-type", itemType, "Item type, such as journalArticle");
        sub->add_option("--tag", tag, "Tag");
    }
    for (auto* sub : {items, collections}) {
        sub->add_option("--limit", libraryLimit, "Page size (default 10)")
            ->check(CLI::Range(1, 100));
        sub->add_option("--offset", libraryOffset, "Zero-based offset");
    }
    collections->add_flag("--top-only", topOnly, "Only top-level collections");

    Changes changes(app);
    Config config(app);
    const Browser browser(app);
    const Update update(app);
    std::string shell;
    auto* completions = app.add_subcommand("completions", "Print a shell completion script");
    completions->add_option("SHELL", shell, "Shell to print it for")
        ->required()
        ->check(CLI::IsMember({"bash", "fish", "zsh"}));
    int limitMs = 0;
    for (auto* sub :
         {open, quote, draft, check, links[0], links[1], links[2], items, collections, read})
        sub->add_option("--timeout-ms", limitMs, "Time limit per request (default 6000 to 8000)")
            ->check(CLI::Range(1, 60000));
    std::string root;
    for (auto* sub :
         {serve, status, search, check, open, quote, draft, list, add, remove, exported, share,
          reindex, corpusStatus, corpusStatsCmd, verify, merge, mirrorStatus, mirrorDrain, seedRefs,
          enrich, links[0], links[1], links[2], fetch.app(), read})
        sub->add_option("--corpus", root, "Corpus directory (default: the configured one)");

    auto words = console::currentRoute({argv + 1, argv + argc});
    const auto route = words;
    const bool wantsJson = std::ranges::contains(words, "--json");
    auto help = [&] {
        std::string text = "paperbridge";
        const CLI::App* at = &app;
        for (const auto& word : route) {
            if (word.starts_with('-'))
                continue;
            at = at->get_subcommand_no_throw(word);
            if (!at)
                break;
            text += ' ' + word;
        }
        return text + " --help";
    };
    console::suggest(help());
    if (const auto word = unknownCommand(app, words); !word.empty())
        return console::usage("Unknown command: " + word, wantsJson, help());
    if (argc > 2 && route.size() > 1 && !wantsJson &&
        std::pair<std::string, std::string>(argv[1], argv[2]) != std::pair(route[0], route[1]))
        std::cerr << "This command is now " << route[0] << ' ' << route[1] << ".\n";
    try {
        std::ranges::reverse(words);
        app.parse(words);
    } catch (const CLI::ParseError& error) {
        if (error.get_exit_code() == 0)
            return app.exit(error);
        return console::usage(error.what(), wantsJson, help());
    }
    auto refuse = [&](const char* reason) { return console::usage(reason, json, help()); };

    if (*guide) {
        std::cout << kSkill;
        return 0;
    }
    // These work without a readable config.toml.
    if (*completions) {
        std::cout << completionScript(app, shell);
        return 0;
    }
    if (const auto done = config.run(json))
        return *done;
    if (const auto done = update.run(json))
        return *done;
    if (const auto done = browser.run(json))
        return *done;
    if (*download) {
        auto policy = resolveGrimmoryPolicy();
        if (!policy)
            return report({"invalid_config", policy.error()}, json);
        auto bytes = downloadGrimmory(*policy, bookId, output, maxBytes);
        if (!bytes)
            return report(bytes.error(), json);
        if (json)
            std::cout << Json{{"source", "grimmory"},
                              {"grimmory_book_id", bookId},
                              {"bytes", *bytes}}
                      << '\n';
        else
            std::cout << "Saved " << *bytes << " bytes to " << output << '\n';
        return 0;
    }
    query.deadline = SearchRequest::Clock::now() + std::chrono::milliseconds(timeoutMs);
    if (want.empty())
        want = {!selector.empty() ? "structure" : chapterOption->count() ? "chapter" : "metadata"};
    auto finishSearch = [&](Outcome<Json> page, bool mixed, bool remote = false) {
        if (page && (!searchLog.empty() || logYams)) {
            const auto now = std::chrono::system_clock::now().time_since_epoch();
            Json record = {{"schema_version", 1},
                           {"timestamp_unix_ms",
                            std::chrono::duration_cast<std::chrono::milliseconds>(now).count()},
                           {"query", query.query},
                           {"sources_requested", sources},
                           {"cache_mode", cache.empty() ? "auto" : cache},
                           {"limit_per_source", query.perSource},
                           {"offset", query.offset},
                           {"limit", query.limit},
                           {"total_count", page->value("total_count", Json())},
                           {"returned_count", page->at("hits").size()},
                           {"has_more", page->value("has_more", false)},
                           {"diagnostics", page->value("diagnostics", Json::object())},
                           {"hits", page->at("hits")}};
            if (!searchLog.empty() && !appendAudit(searchLog, record))
                return report(auditFailed, json);
            if (logYams && !addToYams(query.query, record))
                return report({"yams_unavailable", "Could not add the search to YAMS. Check yams "
                                                   "doctor, or use --audit-jsonl."},
                              json);
        }
        const int status = printSearch(std::move(page), json, mixed, remote);
        if (status == 0 && !json)
            mentionUpdate();
        return status;
    };
    const bool grimmoryOnly = sources == std::vector<std::string>{"grimmory"};
    if ((*search && grimmoryOnly) || (*open && id.starts_with("grimmory:"))) {
        if (!cache.empty() || !root.empty() || window->count() || !audit.empty() || offset)
            return report({"invalid_input",
                           "Remove local-only options for Grimmory. See papers search --help."},
                          json);
        try {
            if (*search)
                return finishSearch(catalogSearch(query, Snapshots::Configured), false, true);
            OpenRequest request{};
            request.hitId = id;
            request.view =
                want == std::vector<std::string>{"metadata"} ? View::Metadata : View::Fulltext;
            auto snapshot = openSnapshot(request);
            if (!snapshot)
                return report(snapshot.error(), json);
            if (json)
                std::cout << *snapshot << '\n';
            else
                std::cout << snapshot->at("metadata").at("title").get<std::string>() << '\n';
            return 0;
        } catch (const Json::exception&) {
            return report({"invalid_feed", "Invalid Grimmory metadata encoding."}, json);
        }
    }
    auto policy = resolveLocalPolicy(root);
    if (!policy)
        return report({"invalid_config", policy.error()}, json);
    try {
        if (*serve)
            return serveMcp(*policy, allowGrimmory,
                            profile == "full" ? McpProfile::Full : McpProfile::Core);
        if (*status || *corpusStatus)
            return showStatus(*policy, corpusStatus->parsed(), online, json);
        if (*corpusStatsCmd) {
            auto st = corpusStats(policy->corpus);
            if (!st)
                return report(st.error(), json);
            if (json) {
                std::cout << *st << '\n';
            } else {
                const auto total = st->at("papers").get<std::size_t>();
                const auto bytes = st->at("storage_bytes").at("total").get<std::uint64_t>();
                const double mib = static_cast<double>(bytes) / (1024.0 * 1024.0);
                std::cout << "Papers: " << total << " (PDF: " << st->at("with_pdf").get<std::size_t>()
                          << ", full text: " << st->at("with_full_text").get<std::size_t>()
                          << ", YAMS: " << st->at("with_yams").get<std::size_t>() << ")\n"
                          << "Metadata: DOI " << st->at("with_doi").get<std::size_t>() << ", arXiv "
                          << st->at("with_arxiv").get<std::size_t>() << ", authors "
                          << st->at("with_authors").get<std::size_t>() << ", venue "
                          << st->at("with_venue").get<std::size_t>() << ", incomplete "
                          << st->at("incomplete_metadata").get<std::size_t>() << '\n'
                          << "Storage: " << std::fixed << std::setprecision(1) << mib << " MiB\n";
            }
            return 0;
        }
        Tools tools(*policy, limitMs);
        auto show = [&](const Outcome<Json>& result) {
            if (!result)
                return report(result.error(), json);
            console::print(*result, json);
            return 0;
        };
        // The 12-character ID of a stored paper, or nothing.
        auto stored = [&] {
            auto row = findPaper(policy->corpus, id);
            return row ? Outcome<std::string>(
                             row->at("paper").at("metadata").at("id").get<std::string>())
                       : std::unexpected(row.error());
        };
        if (const auto done = changes.run(tools, json))
            return *done;
        if (const auto done = fetch.run(*policy, json))
            return *done;
        if (*add)
            return addPaper(*policy, addition, titleOption->count(), licenseOption->count(), json);
        if (*list)
            return listPapers(*policy, listLimit, listOffset, json);
        if (*check) {
            auto doi = id;
            if (auto row = findPaper(policy->corpus, id)) {
                const auto& metadata = row->at("paper").at("metadata");
                const auto known = metadata.find("doi");
                if (known == metadata.end() || !known->is_string())
                    return report({"no_doi", "This stored paper has no DOI to look up."}, json);
                doi = known->get<std::string>();
            }
            auto record = tools.run("resolve_doi", {{"doi", doi}});
            if (!record || !citation)
                return show(record);
            std::cout << bibtex(*record);
            // A citation of a retracted work must not pass silently.
            for (const auto& notice : record->value("notices", Json::array()))
                std::cerr << "Notice: " << notice.at("type").get<std::string>() << '\n';
            return 0;
        }
        if (*exported) {
            if (format == "grimmory") {
                if (!id.empty())
                    return refuse("papers export --format grimmory exports the full corpus; omit ID.");
                if (exportOut.empty())
                    return refuse("Use --out DIR with --format grimmory.");
                auto summary =
                    exportGrimmoryTree(policy->corpus, exportOut, exportLink, exportIncremental);
                if (!summary)
                    return report(summary.error(), json);
                if (json)
                    std::cout << *summary << '\n';
                else
                    std::cout << "Exported " << summary->at("exported").get<std::size_t>()
                              << " papers (skipped " << summary->at("skipped").get<std::size_t>()
                              << ") to " << summary->at("out").get<std::string>() << '\n';
                return 0;
            }
            if (exportLink || exportIncremental)
                return refuse("--link and --incremental require --format grimmory.");
            if (!exportOut.empty() && format.empty())
                return refuse("Specify --format bibtex, json, or grimmory when using --out.");
            const bool jsonFormat = format == "json" || (format.empty() && json);
            return exportPapers(*policy, id, json, jsonFormat, exportOut);
        }
        if (*seedRefs) {
            auto seeded = seedPaperRefs(*policy, seedRefId, seedRefLimit);
            if (!seeded)
                return report(seeded.error(), json);
            if (json)
                std::cout << *seeded << '\n';
            else
                std::cout << "Queued " << seeded->at("queued").get<std::size_t>()
                          << " missing references (" << seeded->at("already_cached").get<std::size_t>()
                          << " already cached, " << seeded->at("candidates_found").get<std::size_t>()
                          << " found).\n";
            return 0;
        }
        if (*enrich) {
            auto res = enrichCorpus(*policy, enrichLimit, enrichDryRun, enrichConcurrency);
            if (!res)
                return report(res.error(), json);
            if (json)
                std::cout << *res << '\n';
            else
                std::cout << (enrichDryRun ? "Would enrich " : "Enriched ")
                          << res->at("enriched").get<std::size_t>() << " of "
                          << res->at("inspected").get<std::size_t>() << " inspected papers ("
                          << res->at("failed").get<std::size_t>() << " failed).\n";
            return 0;
        }
        if (*verify) {
            auto checked =
                verifyRepair ? repairCorpus(policy->corpus) : verifyCorpus(policy->corpus);
            if (!checked)
                return report(checked.error(), json);
            if (json) {
                std::cout << *checked << '\n';
            } else {
                const auto papersCount = checked->at("papers").get<std::size_t>();
                const auto verifiedCount = checked->at("verified").get<std::size_t>();
                const auto missingCount = checked->at("missing_files").size();
                const auto corruptCount = checked->at("corrupt_files").size();
                const auto missingTextCount = checked->at("missing_text").size();
                const auto orphanCount = checked->at("orphan_files").size();
                std::cout << "Verified " << verifiedCount << " of " << papersCount << " papers.\n";
                if (checked->contains("repair") && checked->at("repair").is_object()) {
                    const auto& rep = checked->at("repair");
                    std::cout << "Repaired: recovered "
                              << rep.value("recovered", std::size_t{0}) << ", pruned invalid "
                              << rep.value("pruned_invalid", std::size_t{0}) << ", pruned text "
                              << rep.value("pruned_text", std::size_t{0}) << ", failed "
                              << rep.value("failed", std::size_t{0}) << ".\n";
                }
                if (missingCount)
                    std::cout << "Missing files: " << missingCount << '\n';
                if (corruptCount)
                    std::cout << "Corrupt files: " << corruptCount << '\n';
                if (missingTextCount)
                    std::cout << "Missing text: " << missingTextCount << '\n';
                if (orphanCount)
                    std::cout << "Orphan files: " << orphanCount << '\n';
                if (const auto damagedCount = checked->value("damaged_records", 0uz); damagedCount)
                    std::cout << "Damaged records: " << damagedCount << '\n';
            }
            return checked->value("ok", false) ? 0 : 1;
        }
        if (*merge) {
            auto merged = mergeCorpus(policy->corpus, mergeSrc);
            if (!merged)
                return report(merged.error(), json);
            if (json)
                std::cout << *merged << '\n';
            else
                std::cout << "Merged " << merged->at("merged").get<std::size_t>()
                          << " papers (skipped " << merged->at("skipped").get<std::size_t>()
                          << ", errors " << merged->at("errors").get<std::size_t>() << ").\n";
            return merged->at("errors").get<std::size_t>() == 0 ? 0 : 1;
        }
        if (*mirrorStatus) {
            auto queued = mirrorQueueStatus(policy->corpus);
            if (!queued)
                return report(queued.error(), json);
            if (json)
                std::cout << *queued << '\n';
            else
                std::cout << "Pending mirror retries: " << queued->at("pending").get<std::size_t>()
                          << " (" << queued->at("path").get<std::string>() << ")\n";
            return 0;
        }
        if (*mirrorDrain) {
            auto drained = drainMirrorQueue(*policy, mirrorLimit, {});
            if (!drained)
                return report(drained.error(), json);
            if (json)
                std::cout << *drained << '\n';
            else
                std::cout << "Mirrored " << drained->at("mirrored").get<std::size_t>()
                          << " papers (remaining " << drained->at("remaining").get<std::size_t>()
                          << ", failed " << drained->at("failed").get<std::size_t>() << ").\n";
            return 0;
        }
        if (*remove || *share) {
            const auto key = stored();
            if (!key)
                return report(key.error(), json);
            auto done = *remove ? removePaper(policy->corpus, *key)
                                : sharePaper(policy->corpus, *key, !checkOnly);
            if (!done)
                return report(done.error(), json);
            if (*remove)
                done = nlohmann::ordered_json{{"removed", *key},
                                              {"title", done->at("metadata").at("title")}};
            if (checkOnly)
                (*done)["allowed"] = true;
            console::print(*done, json);
            return 0;
        }
        if (*reindex) {
            if (!fs::exists(policy->corpus / "corpus.json"))
                return report({"not_found", "The corpus has no papers to index."}, json);
            auto records = cachedPapers(policy->corpus);
            if (!records)
                return report(records.error(), json);
            auto count = rebuildIndex(policy->corpus, *records);
            if (!count)
                return report(count.error(), json);
            if (json)
                std::cout << Json{{"index_docs", *count}} << '\n';
            else
                std::cout << "Indexed " << *count << " stored texts.\n";
            return 0;
        }
        if (*search) {
            if (!yearFilter.empty()) {
                auto parseYr = [](std::string_view sv) -> int {
                    int y = 0;
                    if (sv.size() != 4 ||
                        std::from_chars(sv.data(), sv.data() + 4, y).ec != std::errc{} ||
                        y < 1000 || y > 2999)
                        return 0;
                    return y;
                };
                if (const auto dash = yearFilter.find('-'); dash != std::string::npos) {
                    const int lo = parseYr(std::string_view(yearFilter).substr(0, dash));
                    const int hi = parseYr(std::string_view(yearFilter).substr(dash + 1));
                    if (lo == 0 || hi == 0 || lo > hi)
                        return refuse("Use --year YYYY or --year YYYY-YYYY (with start <= end).");
                    query.yearMin = lo;
                    query.yearMax = hi;
                } else {
                    const int y = parseYr(yearFilter);
                    if (y == 0)
                        return refuse("Use --year YYYY or --year YYYY-YYYY.");
                    query.yearMin = y;
                    query.yearMax = y;
                }
            }
            const bool grimmory = std::ranges::contains(sources, "grimmory");
            const bool fromStore = std::ranges::contains(sources, "paperseed");
            const bool local =
                sources.size() < 2 &&
                (cache == "only" ? fromStore || (sources.empty() && !workspaceReady())
                                 : fromStore && cache != "off");
            if (cache == "only" && std::ranges::any_of(sources, [](const std::string& name) {
                    return name != "paperseed" && name != "research";
                }))
                return report({"invalid_input", "--cache only searches stored papers. Remove it, "
                                                "or use --sources paperseed."},
                              json);
            const bool cacheOnly = cache == "only" && sources.empty();
            const bool mixed =
                grimmory && sources.size() == 2 && std::ranges::contains(sources, "paperseed");
            const bool hasLocalFilters =
                query.yearMin > 0 || query.yearMax > 0 || !query.authorFilter.empty() ||
                (!query.sortBy.empty() && query.sortBy != "relevance");
            if (hasLocalFilters && !(local || mixed || cacheOnly))
                return refuse("--year, --author, and --sort require --sources paperseed or --cache only.");
            Outcome<Json> page;
            if (local || mixed || cacheOnly) {
                const SearchDetail shown{detail == "full", abstractChars};
                if (mixed)
                    page = federatedSearch(*policy, query, Snapshots::Configured,
                                           {.detail = shown});
                else if (cacheOnly && workspaceReady())
                    page = federatedSearch(*policy, query, Snapshots::Disabled,
                                           {.paperseed = true,
                                            .research = true,
                                            .grimmory = false,
                                            .detail = shown});
                else
                    page = localSearch(*policy, query, shown);
                if (page) {
                    if (cache == "only" && sources.empty() && !workspaceReady())
                        noteSource(*page, "sources_skipped", "research", "yams_not_ready");
                    finishPage(*page, shown);
                }
            } else {
                Json args = {{"query", query.query},
                             {"limit", query.limit},
                             {"offset", query.offset},
                             {"limit_per_source", query.perSource},
                             {"timeout_ms", timeoutMs},
                             {"detail", detail},
                             {"abstract_max_chars", abstractChars}};
                if (!sources.empty())
                    args["sources"] = sources;
                if (!cache.empty())
                    args["cache"] = cache;
                page = tools.run("search_papers", args);
            }
            const int shown = finishSearch(std::move(page), !local);
            if (shown == 0)
                tools.storeFound([](const Json& hit, const Outcome<std::string>& saved) {
                    if (saved)
                        std::cerr << "Stored paperseed:" << *saved << "  "
                                  << oneLine(hit.at("title").get<std::string>()) << '\n';
                });
            return shown;
        }
        if (*open || *quote) {
            Json args = Json::object();
            // A shortened hash or another ID of a stored paper opens that paper.
            // A complete ID needs no lookup: open_paper finds it, or reports that it is missing.
            const std::string_view full = std::string_view(id).substr(
                id.starts_with("paperseed:") ? std::string_view("paperseed:").size() : 0);
            const bool complete = full.size() == 12 && full.find_first_not_of("0123456789abcdef") ==
                                                           std::string_view::npos;
            const bool elsewhere = id.starts_with("research:") || id.starts_with("zotero:");
            const auto key = complete    ? Outcome<std::string>(full)
                             : elsewhere ? std::unexpected(Failure{"not_found", ""})
                                         : stored();
            if (key) {
                // Answer with the same kind of ID as the question.
                if (id.starts_with("paperseed:"))
                    args["hit_id"] = "paperseed:" + *key;
                else
                    args["paper_id"] = *key;
            } else if (std::string_view(key.error().code) != "not_found")
                return report(key.error(), json);
            else if (!console::identify(id, args))
                return refuse("Use an ID from papers search or papers list, or a DOI, arXiv ID, "
                              "ISBN, URL or Zotero key.");
            if (!attachment.empty())
                args["attachment_key"] = attachment;
            if (*quote) {
                if (passage.text.empty() && !pageOption->count())
                    return refuse("Give TEXT to find, or --page to read.");
                if (pageOption->count())
                    passage.page = pageNumber;
                auto text = wholeText(tools, args);
                if (!text)
                    return report(text.error(), json);
                auto found = quotes(*text, passage);
                if (found)
                    (*found)["id"] = key ? "paperseed:" + *key : id;
                return show(found);
            }
            args.update({{"want", want}, {"max_chars", maxChars}, {"offset", offset}});
            if (!selector.empty())
                args["selector"] = selector;
            if (chapterOption->count())
                args["chapter"] = chapter;
            auto result = tools.run("open_paper", args);
            if (!result)
                return report(result.error(), json);
            const bool text = want == std::vector<std::string>{"fulltext"};
            std::string auditSource = "paperseed";
            if (result->contains("content_provenance") &&
                result->at("content_provenance").is_object())
                auditSource = result->at("content_provenance").value("retrieval", auditSource);
            else if (result->contains("resolved") && result->at("resolved").is_object())
                auditSource = result->at("resolved").value("source", auditSource);
            std::string auditView;
            for (const auto& v : want)
                auditView += (auditView.empty() ? "" : ",") + v;
            if (!audit.empty() && !appendAudit(audit, {{"operation", "open"},
                                                       {"source", auditSource},
                                                       {"view", auditView.empty() ? "metadata" : auditView}}))
                return report(auditFailed, json);
            if (json || !text) {
                const bool plain = !json && want == std::vector<std::string>{"metadata"};
                console::print(plain ? result->at("metadata") : *result, json);
                return 0;
            }
            const auto& body = result->at("fulltext");
            std::cout << body.at("content").get<std::string>();
            if (body.contains("next_offset"))
                std::cerr << "\nContinue with --offset " << body.at("next_offset") << '\n';
            return 0;
        }
        if (*draft || (*read && !id.empty())) {
            if (*read && !libraryQuery.empty())
                return refuse("Give an ID or --query, not both.");
            Json args = {{"item_key", id}};
            if (!libraryKey(id)) {
                const auto key = stored();
                if (!key)
                    return report(key.error(), json);
                args["item_key"] = *key;
            }
            if (!attachment.empty())
                args["attachment_key"] = attachment;
            if (*read)
                args["max_chars_per_chunk"] = chunkChars;
            auto result =
                tools.run(*read ? "prepare_item_for_vox" : "prepare_paper_for_skill", args);
            if (result && *draft && !json) {
                std::cout << result->at("markdown").get<std::string>();
                return 0;
            }
            return show(result);
        }
        for (int n = 0; n < 3; ++n) {
            if (!*links[n])
                continue;
            Json args = {{"direction", directions[n]},
                         {"hit_id", id},
                         {"limit", citeLimit},
                         {"offset", citeOffset},
                         {"refresh", citeRefresh}};
            if (auto row = findPaper(policy->corpus, id)) {
                const auto& metadata = row->at("paper").at("metadata");
                const auto text = [&](const char* field) {
                    const auto it = metadata.find(field);
                    return it != metadata.end() && it->is_string() ? it->get<std::string>() : "";
                };
                if (const auto doi = text("doi"); !doi.empty())
                    args["hit_id"] = "doi:" + doi;
                else if (const auto arxiv = text("arxiv_id"); !arxiv.empty())
                    args["hit_id"] = "arxiv:" + arxiv;
            }
            if (!include.empty())
                args["include"] = Json::array({include});
            return show(tools.run("get_citations", args));
        }
        if (*access) {
            auto link = tools.run("resolve_source_access",
                                  {{normalizedDoi(id).empty() ? "url" : "doi", id}});
            if (link && link->value("browser_open_allowed", false) &&
                (openLink || !openWith.empty())) {
                const auto opened = openPage(link->at("selected_url"), openWith);
                if (!opened)
                    return report(opened.error(), json);
                (*link)["opened"] = true;
            }
            return show(link);
        }
        filters["query"] = libraryQuery;
        for (const auto& [name, value] :
             {std::pair{"qmode", &qmode}, {"item_type", &itemType}, {"tag", &tag}})
            if (!value->empty())
                filters[name] = *value;
        if (*items) {
            filters.update({{"limit", libraryLimit}, {"offset", libraryOffset}});
            return show(tools.run("search_items", filters));
        }
        if (*collections)
            return show(tools.run(
                "list_collections",
                {{"limit", libraryLimit}, {"offset", libraryOffset}, {"top_only", topOnly}}));
        if (libraryQuery.empty())
            return refuse("Give an ID or --query.");
        filters.erase("query");
        filters.update({{"q", libraryQuery},
                        {"result_index", index},
                        {"search_limit", libraryLimit},
                        {"max_chars_per_chunk", chunkChars}});
        return show(tools.run("prepare_search_result_for_vox", filters));
    } catch (const Json::exception&) {
        return report(kInvalidCorpus, json);
    } catch (const fs::filesystem_error&) {
        return report(kInvalidCorpus, json);
    }
}
