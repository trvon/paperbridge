#include <nlohmann/json.hpp>
#include "console.hpp"
#include <paperbridge/app/discovery.hpp>
#include <paperbridge/app/library.hpp>
#include <paperbridge/app/providers.hpp>

#include <algorithm>
#include <iostream>
#include <set>
#include <string_view>

namespace paperbridge::console {
namespace {
using Json = nlohmann::json;

std::string help = "paperbridge --help";

std::vector<std::string> nextSteps(std::string_view code) {
    const bool library = !help.starts_with("paperbridge papers");
    if (code == "version_conflict" || (code == "not_found" && library))
        return {"paperbridge papers open KEY", "paperbridge library collections"};
    if (code == "not_found" || code == "ambiguous_id" || code == "corpus_not_found")
        return {"paperbridge papers list", "paperbridge papers search QUERY"};
    if (code == "invalid_input" || code == "invalid_change")
        return {help};
    if (code == "invalid_config" || code == "config_unwritable")
        return {"paperbridge config check", "paperbridge config path"};
    if (code == "library_disabled")
        return {"paperbridge config init", "paperbridge config check"};
    if (code == "browser_profile_in_use" || code == "browser_not_ours")
        return {"paperbridge browser status"};
    if (code == "browser_not_found")
        return {"paperbridge browser start --help"};
    if (code == "key_refused")
        return {"paperbridge config init --key-file FILE"};
    if (code == "index_error")
        return {"paperbridge papers reindex"};
    if (code == "update_failed")
        return {"npm install -g paperbridge@latest"};
    if (code == "yams_unavailable")
        return {"yams doctor"};
    if (code == "no_doi")
        return {"paperbridge papers search TITLE", "paperbridge papers add FILE --metadata JSON"};
    if (code == "page_not_found")
        return {"paperbridge papers quote --help"};
    if (code == "not_shareable")
        return {"paperbridge papers add FILE --license cc-by"};
    return {"paperbridge status"};
}

void indented(const Json& value, std::size_t depth) {
    const std::string margin(depth * 2, ' ');
    auto scalar = [](const Json& item) {
        return item.is_string() ? item.get<std::string>() : item.dump();
    };
    auto child = [&](const Json& item) {
        if (item.is_structured() && !item.empty()) {
            std::cout << '\n';
            indented(item, depth + 1);
        } else
            std::cout << ' ' << (item.is_null() || item.is_structured() ? "(none)" : scalar(item))
                      << '\n';
    };
    if (value.is_object())
        for (const auto& [key, item] : value.items()) {
            if (item.is_null())
                continue;
            std::cout << margin << key << ':';
            child(item);
        }
    else if (value.is_array())
        for (const auto& item : value) {
            std::cout << margin << '-';
            child(item);
        }
    else
        std::cout << margin << scalar(value) << '\n';
}
} // namespace

void suggest(std::string command) {
    help = std::move(command);
}

std::string sourceName(std::string_view name) {
    if (name == "yams")
        return "research";
    if (name == "cache" || name == "local_cache")
        return "paperseed";
    if (const auto provider = providerByName(name))
        return std::string(adapter(*provider).name);
    return name == "research" || name == "paperseed" || name == "grimmory" ? std::string(name) : "";
}

int report(const Failure& failure, bool json) {
    const auto next = nextSteps(failure.code);
    if (json) {
        std::cerr << Json{{"error", failure.code},
                          {"reason", failure.reason},
                          {"retryable", std::string_view(failure.code) == "timeout"},
                          {"try", next}}
                  << '\n';
        return 1;
    }
    std::cerr << failure.reason << "\nTry:\n";
    for (const auto& command : next)
        std::cerr << "  " << command << '\n';
    return 1;
}

int usage(const std::string& reason, bool json, const std::string& command) {
    if (json)
        std::cerr << Json{{"error", "usage"},
                          {"reason", reason},
                          {"retryable", false},
                          {"try", {command}}}
                  << '\n';
    else
        std::cerr << reason << "\nTry:\n  " << command << '\n';
    return 2;
}

void print(const Json& value, bool json) {
    if (json)
        std::cout << value << '\n';
    else
        indented(value, 0);
}

std::vector<std::string> currentRoute(std::vector<std::string> words) {
    struct Route {
        std::vector<std::string> old, now;
    };
    static const std::vector<Route> routes{
        {{"paperseed", "corpus", "status"}, {"papers", "status"}},
        {{"paperseed", "corpus", "list"}, {"papers", "list"}},
        {{"paperseed", "corpus", "show"}, {"papers", "open"}},
        {{"paperseed", "corpus", "remove"}, {"papers", "remove"}},
        {{"paperseed", "corpus", "import"}, {"papers", "add"}},
        {{"paperseed", "corpus", "ingest"}, {"papers", "add"}},
        {{"paperseed", "corpus", "query"}, {"papers", "search", "--cache", "only"}},
        {{"paperseed", "corpus", "export"}, {"papers", "export"}},
        {{"paperseed", "corpus", "reindex"}, {"papers", "reindex"}},
        {{"paperseed", "seed", "check"}, {"papers", "share", "--check"}},
        {{"paperseed", "seed", "create"}, {"papers", "share"}},
        {{"papers", "structure"}, {"papers", "open", "--want", "structure"}},
        {{"papers", "query"}, {"papers", "quote"}},
        {{"papers", "resolve-doi"}, {"papers", "check"}},
        {{"library", "query"}, {"library", "search"}},
        {{"library", "read-search"}, {"library", "read"}},
        {{"config", "validate"}, {"config", "check"}},
        {{"config", "doctor"}, {"config", "check"}},
        {{"config", "resolve-user-id"}, {"config", "init", "--dry-run"}},
    };
    // --json can come before or between the command words.
    std::vector<std::string> flags, rest;
    std::size_t names = 0;
    for (auto& word : words)
        (names < 3 && word == "--json" ? flags : rest).push_back(word), names += word != "--json";
    for (const auto& [old, now] : routes) {
        if (rest.size() < old.size() || !std::equal(old.begin(), old.end(), rest.begin()))
            continue;
        const bool search = old.back() == "read-search",
                   query = old.back() == "query" && old.front() == "papers";
        rest.erase(rest.begin(), rest.begin() + static_cast<std::ptrdiff_t>(old.size()));
        auto route = now;
        const bool select = std::ranges::any_of(
            rest, [](const std::string& word) { return word.starts_with("--selector"); });
        if (query && select)
            route = {"papers", "open", "--want", "structure"};
        for (auto& word : rest) {
            if (query && (word == "--snippet" || word == "--verbatim"))
                word = "--text";
            else if (query && word.starts_with("--snippet="))
                word = "--text=" + word.substr(10);
            else if (query && word.starts_with("--verbatim="))
                word = "--text=" + word.substr(11);
            if (search && (word == "-q" || word == "--q"))
                word = "--query";
        }
        rest.insert(rest.begin(), route.begin(), route.end());
        break;
    }
    // Every paper command takes its identifier without a flag.
    static const std::set<std::string, std::less<>> identifiers{
        "--key", "--paper-id", "--hit-id", "--doi", "--url", "--item-key", "--arxiv-id", "--isbn"};
    if (!rest.empty() && (rest.front() == "papers" || rest.front() == "library")) {
        std::vector<std::string> plain;
        for (auto& word : rest) {
            const auto name = word.substr(0, word.find('='));
            if (identifiers.contains(name)) {
                if (name.size() != word.size())
                    plain.push_back(word.substr(name.size() + 1));
            } else if (word == "--q")
                plain.push_back("--query");
            else if (word == "--start")
                plain.push_back("--offset");
            else if (word == "--max-results")
                plain.push_back("--limit");
            else
                plain.push_back(std::move(word));
        }
        rest = std::move(plain);
    }
    flags.insert(flags.end(), std::make_move_iterator(rest.begin()),
                 std::make_move_iterator(rest.end()));
    return flags;
}

bool identify(const std::string& id, Json& args) {
    const std::string_view value = id;
    const auto prefix = value.substr(0, value.find(':'));
    const char* field = nullptr;
    if (value.starts_with("https://") || value.starts_with("http://"))
        field = normalizedDoi(id).empty() ? arxivId(id).empty() ? "url" : "arxiv_id" : "doi";
    else if (std::ranges::contains(std::initializer_list<std::string_view>{"paperseed", "research",
                                                                           "grimmory", "zotero",
                                                                           "doi", "arxiv", "isbn",
                                                                           "url", "pmid"},
                                   prefix) &&
             prefix.size() < value.size())
        field = "hit_id";
    else if (value.size() == 12 && value.find_first_not_of("0123456789abcdef") == value.npos)
        field = "paper_id";
    else if (libraryKey(value))
        field = "item_key";
    else if (!normalizedDoi(id).empty())
        field = "doi";
    else if (!arxivId(id).empty())
        field = "arxiv_id";
    else if (!canonicalIsbn(id).empty())
        field = "isbn";
    if (!field)
        return false;
    args[field] = id;
    return true;
}
} // namespace paperbridge::console
