#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <sstream>
#include <paperbridge/app/providers.hpp>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
constexpr Failure invalid{"invalid_response", "Expected a catalog search response."};
bool digits(std::string_view s) {
    return !s.empty() && s.find_first_not_of("0123456789") == s.npos;
}
bool pmid(std::string_view s) {
    return s.size() <= 9 && digits(s) && s.front() != '0';
}
std::string text(const Json& row, const char* key) {
    auto found = row.find(key);
    if (found == row.end())
        return {};
    const auto& value = found->is_array() && !found->empty() ? found->front() : *found;
    if (value.is_number_unsigned())
        return value.dump();
    return value.is_string() ? value.get<std::string>() : std::string{};
}
std::string year(std::string_view date) {
    for (size_t i = 0; i + 4 <= date.size(); ++i)
        if (digits(date.substr(i, 4)))
            return std::string(date.substr(i, 4));
    return {};
}
std::string pubmedUrl(const std::string& id) {
    return "https://pubmed.ncbi.nlm.nih.gov/" + id + "/";
}

ProviderHit europe(const Json& row, SearchDetail detail) {
    ProviderHit hit;
    hit.title = text(row, "title");
    hit.year = year(text(row, "pubYear"));
    hit.doi = normalizedDoi(text(row, "doi"));
    hit.pmid = text(row, "pmid");
    if (hit.pmid.empty() && text(row, "source") == "MED")
        hit.pmid = text(row, "id");
    if (!pmid(hit.pmid))
        hit.pmid.clear();
    hit.venue = text(row, "journalTitle");
    if (detail.full)
        hit.abstractText = text(row, "abstractText");
    if (row.contains("citedByCount") && row.at("citedByCount").is_number_unsigned())
        hit.citations = row.at("citedByCount").get<size_t>();
    if (row.contains("authorList") && row.at("authorList").contains("author")) {
        for (const auto& author : row.at("authorList").at("author")) {
            auto name = text(author, "fullName");
            if (!name.empty())
                hit.authors.push_back(std::move(name));
        }
    }
    if (hit.authors.empty()) {
        std::istringstream names(text(row, "authorString"));
        for (std::string name; std::getline(names, name, ',');) {
            auto first = name.find_first_not_of(" \t");
            if (first != name.npos)
                hit.authors.push_back(name.substr(first));
        }
    }
    if (!hit.doi.empty())
        hit.url = "https://doi.org/" + hit.doi;
    else if (!hit.pmid.empty())
        hit.url = pubmedUrl(hit.pmid);
    else if (!text(row, "source").empty() && !text(row, "id").empty())
        hit.url = "https://europepmc.org/article/" + encodeComponent(text(row, "source")) + "/" +
                  encodeComponent(text(row, "id"));
    return hit;
}

Outcome<ProviderWindow> pubmed(const SearchRequest& request, ProviderBudget budget) {
    std::vector<std::string> ids;
    if (pmid(request.query))
        ids.push_back(request.query);
    else {
        auto search =
            providerJson(Provider::Pubmed,
                         "/esearch.fcgi?db=pubmed&term=" + encodeComponent(request.query) +
                             "&retmode=json&retmax=" + std::to_string(request.perSource),
                         budget);
        if (!search)
            return std::unexpected(search.error());
        const auto& list = search->at("esearchresult").at("idlist");
        if (!list.is_array())
            return std::unexpected(invalid);
        for (const auto& value : list) {
            if (ids.size() >= request.perSource)
                break;
            auto id = value.get<std::string>();
            if (!pmid(id))
                return std::unexpected(invalid);
            ids.push_back(std::move(id));
        }
    }
    ProviderWindow hits;
    for (size_t start = 0; start < ids.size(); start += 100) {
        const auto end = std::min(start + 100, ids.size());
        std::string batch = ids[start];
        for (auto i = start + 1; i < end; ++i)
            batch += "," + ids[i];
        auto summary = providerJson(
            Provider::Pubmed, "/esummary.fcgi?db=pubmed&id=" + batch + "&retmode=json", budget);
        if (!summary)
            return std::unexpected(summary.error());
        const auto& rows = summary->at("result");
        if (!rows.is_object())
            return std::unexpected(invalid);
        for (auto i = start; i < end; ++i) {
            if (request.stop.stop_requested())
                return std::unexpected(kCancelled);
            if (request.expired())
                return std::unexpected(kTimeout);
            const auto& id = ids[i];
            if (!rows.contains(id))
                continue;
            const auto& row = rows.at(id);
            if (row.contains("error"))
                continue;
            if (text(row, "uid") != id)
                return std::unexpected(invalid);
            ProviderHit hit;
            hit.pmid = id;
            hit.title = text(row, "title");
            hit.url = pubmedUrl(id);
            hit.year = year(text(row, "pubdate"));
            hit.venue = text(row, "fulljournalname");
            if (hit.venue.empty())
                hit.venue = text(row, "source");
            if (row.contains("articleids"))
                for (const auto& article : row.at("articleids"))
                    if (text(article, "idtype") == "doi")
                        hit.doi = normalizedDoi(text(article, "value"));
            if (row.contains("authors"))
                for (const auto& author : row.at("authors")) {
                    auto name = text(author, "name");
                    if (!name.empty())
                        hit.authors.push_back(std::move(name));
                }
            hits.push_back(std::move(hit));
        }
    }
    return hits;
}

ProviderHit book(const Json& row, const std::string& isbn, SearchDetail detail) {
    ProviderHit hit;
    hit.title = text(row, "title");
    hit.workType = "book";
    hit.isbn = isbn;
    bool direct = !isbn.empty();
    hit.year = year(text(row, direct ? "publish_date" : "first_publish_year"));
    hit.venue = text(row, direct ? "publishers" : "publisher");
    if (row.contains("author_name"))
        hit.authors = row.at("author_name").get<std::vector<std::string>>();
    if (detail.full) {
        hit.abstractText = text(row, direct ? "description" : "first_sentence");
        if (direct && row.contains("description") && row.at("description").is_object())
            hit.abstractText = text(row.at("description"), "value");
    }
    if (direct) {
        bool listed = false, matched = false;
        for (auto key : {"isbn_10", "isbn_13"})
            if (row.contains(key))
                for (const auto& id : row.at(key)) {
                    listed = true;
                    if (canonicalIsbn(id.get<std::string>()) == isbn)
                        matched = true;
                }
        if ((listed && !matched) || hit.title.empty())
            throw invalid;
        hit.url = "https://openlibrary.org/isbn/" + isbn;
    } else {
        if (row.contains("isbn"))
            for (const auto& id : row.at("isbn")) {
                hit.isbn = canonicalIsbn(id.get<std::string>());
                if (!hit.isbn.empty())
                    break;
            }
        auto key = text(row, "key");
        if (key.starts_with("/works/") || key.starts_with("/books/"))
            hit.url = "https://openlibrary.org" + key;
    }
    return hit;
}
} // namespace

std::string canonicalIsbn(std::string_view input) {
    std::string value;
    for (unsigned char c : input) {
        if (c == '-' || std::isspace(c))
            continue;
        value += static_cast<char>(std::toupper(c));
        if (value.size() > 20)
            return {};
    }
    for (std::string_view prefix : {"ISBN10:", "ISBN13:", "ISBN:", "ISBN"})
        if (value.starts_with(prefix)) {
            value.erase(0, prefix.size());
            break;
        }
    if (value.size() == 10) {
        if (!digits(value.substr(0, 9)) || (!digits(value.substr(9)) && value.back() != 'X'))
            return {};
        int sum = 0;
        for (int i = 0; i < 10; ++i)
            sum += (10 - i) * (value[i] == 'X' ? 10 : value[i] - '0');
        if (sum % 11)
            return {};
        value = "978" + value.substr(0, 9);
    } else if (value.size() != 13 || !digits(value) ||
               (!value.starts_with("978") && !value.starts_with("979")))
        return {};
    int sum = 0;
    for (int i = 0; i < 12; ++i)
        sum += (value[i] - '0') * (i % 2 ? 3 : 1);
    char check = static_cast<char>('0' + (10 - sum % 10) % 10);
    if (value.size() == 12)
        value += check;
    return value.back() == check ? value : std::string{};
}

Outcome<ProviderWindow> catalogWindow(Provider source, const SearchRequest& request,
                                      SearchDetail detail) try {
    const ProviderBudget budget{request.stop, request.deadline};
    if (source == Provider::Pubmed)
        return pubmed(request, budget);
    const bool books = source == Provider::OpenLibrary;
    const auto isbn = books ? canonicalIsbn(request.query) : std::string{};
    const auto term = encodeComponent(request.query), limit = std::to_string(request.perSource);
    std::string path;
    if (!isbn.empty())
        path = "/isbn/" + isbn + ".json";
    else if (books)
        path = "/search.json?q=" + term + "&limit=" + limit +
               "&fields=key,title,author_name,first_publish_year,isbn,publisher,first_sentence";
    else
        path = "/search?query=" + term + "&format=json&resultType=core&pageSize=" + limit;
    auto data = providerJson(source, path, budget);
    if (!data) {
        if (!isbn.empty() && std::string_view(data.error().code) == "not_found")
            return ProviderWindow{};
        return std::unexpected(data.error());
    }
    if (!isbn.empty())
        return ProviderWindow{book(*data, isbn, detail)};
    const auto& rows = books ? data->at("docs") : data->at("resultList").at("result");
    if (!rows.is_array())
        return std::unexpected(invalid);
    ProviderWindow hits;
    for (const auto& row : rows) {
        if (hits.size() >= request.perSource)
            break;
        if (request.stop.stop_requested())
            return std::unexpected(kCancelled);
        if (request.expired())
            return std::unexpected(kTimeout);
        hits.push_back(books ? book(row, {}, detail) : europe(row, detail));
    }
    return hits;
} catch (const Json::exception&) {
    return std::unexpected(invalid);
} catch (Failure error) {
    return std::unexpected(error);
}
} // namespace paperbridge
