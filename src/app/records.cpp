#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/discovery.hpp>
#include <paperbridge/app/identity.hpp>
#include <paperbridge/app/providers.hpp>
#include <paperbridge/app/records.hpp>
#include <paperbridge/app/research.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <span>
#include <utf8proc.h>
#include <vector>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
namespace fs = std::filesystem;

// The first nonempty text among several spellings of a field.
std::string text(const Json& value, std::initializer_list<const char*> names) {
    for (const auto* name : names)
        if (const auto it = value.find(name); it != value.end() && it->is_string() && *it != "")
            return it->get<std::string>();
    return {};
}

bool hasText(const Json& row) {
    return row.contains("full_text_path") && row.at("full_text_path").is_string();
}

std::string escaped(std::string_view value) {
    std::string result;
    for (const char c : value) {
        if (c == '\\')
            result += "\\textbackslash{}";
        else if (static_cast<unsigned char>(c) < 32)
            result += ' ';
        else {
            if (std::string_view("{}&%#_$").contains(c))
                result += '\\';
            result += c;
        }
    }
    return result;
}

std::vector<std::string> names(const Json& metadata) {
    std::vector<std::string> result;
    for (const auto* field : {"authors", "creators"})
        for (const auto& who : metadata.value(field, Json::array())) {
            if (who.is_string()) {
                result.push_back(who);
                continue;
            }
            auto name = text(who, {"name"});
            const auto given = text(who, {"firstName", "first_name"});
            const auto family = text(who, {"lastName", "last_name"});
            if (name.empty())
                name = given + (given.empty() || family.empty() ? "" : " ") + family;
            if (!name.empty())
                result.push_back(std::move(name));
        }
    return result;
}

// White space, including the line breaks of a wrapped sentence, counts as one space.
struct Folded {
    std::vector<utf8proc_int32_t> text;
    std::vector<std::size_t> origin; // Index of each character in the source.
};

Folded fold(std::span<const utf8proc_int32_t> source, bool matchCase) {
    Folded result;
    for (std::size_t n = 0; n < source.size(); ++n) {
        const auto c = source[n];
        const bool space = c == ' ' || (c >= 9 && c <= 13) || c == 0xa0;
        if (space && !result.text.empty() && result.text.back() == ' ')
            continue;
        result.text.push_back(space ? ' ' : matchCase ? c : utf8proc_tolower(c));
        result.origin.push_back(n);
    }
    return result;
}

std::vector<utf8proc_int32_t> characters(std::string_view text) {
    std::vector<utf8proc_int32_t> result;
    while (!text.empty()) {
        utf8proc_int32_t c;
        const auto width = utf8proc_iterate(reinterpret_cast<const utf8proc_uint8_t*>(text.data()),
                                            static_cast<utf8proc_ssize_t>(text.size()), &c);
        if (width <= 0)
            return {};
        result.push_back(c);
        text.remove_prefix(static_cast<std::size_t>(width));
    }
    return result;
}

std::string encoded(std::span<const utf8proc_int32_t> text) {
    std::string result;
    for (const auto c : text) {
        utf8proc_uint8_t bytes[4];
        const auto width = utf8proc_encode_char(c, bytes);
        result.append(reinterpret_cast<const char*>(bytes), static_cast<std::size_t>(width));
    }
    const auto first = result.find_first_not_of(" \t\r\n");
    return first == result.npos
               ? ""
               : result.substr(first, result.find_last_not_of(" \t\r\n") - first + 1);
}
} // namespace

Outcome<Json> findPaper(const fs::path& root, std::string_view id) try {
    constexpr Failure missing{"not_found", "The corpus has no such paper."};
    if (id.starts_with("paperseed:"))
        id.remove_prefix(10);
    if (!fs::exists(root / "corpus.json"))
        return std::unexpected(missing);
    auto catalog = loadCatalog(root);
    if (!catalog)
        return std::unexpected(catalog.error());
    const bool hash = id.size() >= 4 && id.find_first_not_of("0123456789abcdef") == id.npos;
    std::vector<DocumentId> wanted;
    for (const auto* field : {"doi", "arxiv_id", "isbn"}) {
        auto value = id;
        const auto prefix = std::string(field == std::string_view("arxiv_id") ? "arxiv" : field);
        if (value.starts_with(prefix + ":"))
            value.remove_prefix(prefix.size() + 1);
        if (auto known = documentId(field, value))
            wanted.push_back(std::move(*known));
    }
    const Json *found = nullptr, *named = nullptr;
    for (const auto& row : **catalog) {
        const auto& paper = row.at("paper");
        const auto& metadata = paper.at("metadata");
        const auto& key = metadata.at("id").get_ref<const std::string&>();
        if (key == id)
            return row;
        const auto digest = paper.contains("file") ? paper.at("file").value("hash", key) : key;
        if (hash && digest.starts_with(id)) {
            if (found)
                return std::unexpected(
                    Failure{"ambiguous_id", "More than one stored paper starts with this ID. Use "
                                            "more characters."});
            found = &row;
        }
        if (std::ranges::any_of(wanted, [&](const DocumentId& one) {
                const auto value = documentId(one.field(), text(metadata, {one.field()}));
                return value && value->value == one.value;
            }))
            if (!named || (!hasText(*named) && hasText(row)))
                named = &row;
    }
    // An ISBN can look like a hash.
    if (!found && !named)
        return std::unexpected(missing);
    return found ? *found : *named;
} catch (const Json::exception&) {
    return std::unexpected(kInvalidCorpus);
}

bool indexStored(const fs::path& root) try {
    const auto papers = cachedPapers(root);
    return papers && updateIndex(root, *papers);
} catch (const Json::exception&) {
    return false;
}

Json paperSummary(const fs::path& root, const Json& row) {
    const auto& paper = row.at("paper");
    const auto& metadata = paper.at("metadata");
    Json result = {{"hit_id", "paperseed:" + metadata.at("id").get<std::string>()},
                   {"title", metadata.at("title")},
                   {"full_text", hasText(row)}};
    for (const auto* field : {"doi", "arxiv_id", "isbn", "authors", "year", "venue", "license"})
        if (const auto it = metadata.find(field);
            it != metadata.end() && !it->is_null() && !(it->is_array() && it->empty()))
            result[field] = *it;
    if (paper.contains("file")) {
        // The record can hold the path of a corpus that has moved.
        const auto& file = paper.at("file");
        const auto hash = file.value("hash", "");
        if (hash.size() == 64)
            result["path"] = (root / "files" / hash.substr(0, 2) /
                              (hash + fs::path(file.value("path", "")).extension().string()))
                                 .string();
    }
    return result;
}

std::string bibtex(const Json& metadata) {
    const auto doi = text(metadata, {"doi"});
    std::string key;
    for (const char c : doi)
        if (std::isalnum(static_cast<unsigned char>(c)))
            key += c;
    if (key.empty())
        key = metadata.value("id", "paper");
    std::string authors, year;
    for (const auto& name : names(metadata))
        authors += (authors.empty() ? "" : " and ") + escaped(name);
    if (const auto it = metadata.find("year"); it != metadata.end() && !it->is_null())
        year = it->is_string() ? it->get<std::string>() : it->dump();
    const auto type = text(metadata, {"work_type"});
    const bool book = type == "book" || type == "monograph";
    std::string result = std::string(book ? "@book{" : "@article{") + key;
    auto add = [&](const char* field, const std::string& value) {
        if (!value.empty())
            result += std::string(",\n  ") + field + " = {" + value + "}";
    };
    add("title", escaped(text(metadata, {"title"})));
    add("author", authors);
    add("year", year);
    add("doi", doi);
    add(book ? "publisher" : "journal",
        escaped(text(metadata, {"venue", "journal", "container_title", "publication_title"})));
    add("isbn", text(metadata, {"isbn"}));
    add("eprint", text(metadata, {"arxiv_id"}));
    return result + "\n}\n";
}

Outcome<nlohmann::ordered_json> importFields(const Json& metadata) {
    if (!metadata.is_object())
        return std::unexpected(Failure{"invalid_input", "Use a JSON object for --metadata."});
    auto fields = nlohmann::ordered_json::object();
    auto copy = [&](const char* field, std::initializer_list<const char*> spellings) {
        if (auto value = text(metadata, spellings); !value.empty())
            fields[field] = std::move(value);
    };
    copy("title", {"title"});
    copy("doi", {"doi", "DOI"});
    copy("arxiv_id", {"arxiv_id"});
    copy("isbn", {"isbn", "ISBN"});
    copy("work_type", {"work_type"});
    copy("venue", {"venue", "journal", "publicationTitle", "publication_title"});
    copy("abstract_note", {"abstract_note", "abstractNote", "abstract"});
    copy("source_url", {"source_url", "url"});
    copy("license", {"license"});
    if (auto authors = names(metadata); !authors.empty())
        fields["authors"] = std::move(authors);
    if (const auto it = metadata.find("year"); it != metadata.end() && it->is_number_integer())
        fields["year"] = it->get<int>();
    else {
        const auto date = text(metadata, {"year", "date"});
        int year = 0;
        if (std::from_chars(date.data(), date.data() + std::min(date.size(), 4uz), year).ec ==
                std::errc{} &&
            year >= 1000)
            fields["year"] = year;
    }
    return fields;
}

Outcome<Json> quotes(std::string_view source, const QuoteRequest& request) {
    std::vector<std::string_view> pages;
    for (std::size_t start = 0;;) {
        const auto end = source.find('\f', start);
        pages.push_back(source.substr(start, end == source.npos ? end : end - start));
        if (end == source.npos)
            break;
        start = end + 1;
    }
    if (request.page && (!*request.page || *request.page > pages.size()))
        return std::unexpected(Failure{"page_not_found",
                                       "The text has no such page. Quote without --page to see "
                                       "total_pages."});
    const auto needle = fold(characters(request.text), request.matchCase).text;
    if (!request.text.empty() && needle.empty())
        return std::unexpected(Failure{"invalid_input", "Use UTF-8 text."});
    Json found = Json::array();
    std::size_t total = 0;
    for (std::size_t n = 0; n < pages.size(); ++n) {
        if (request.page && n + 1 != *request.page)
            continue;
        const auto page = characters(pages[n]);
        const std::span whole(page);
        if (needle.empty()) {
            ++total;
            found.push_back({{"page", n + 1},
                             {"page_char_offset", 0},
                             {"matched_text", ""},
                             {"snippet", encoded(whole)}});
            continue;
        }
        const auto folded = fold(page, request.matchCase);
        for (auto at = folded.text.begin();;) {
            at = std::search(at, folded.text.end(), needle.begin(), needle.end());
            if (at == folded.text.end())
                break;
            ++total;
            const auto first = static_cast<std::size_t>(at - folded.text.begin());
            const auto start = folded.origin[first];
            const auto end = folded.origin[first + needle.size() - 1] + 1;
            const auto from = start - std::min(start, request.context);
            const auto to = std::min(page.size(), end + request.context);
            if (found.size() < request.limit)
                found.push_back({{"page", n + 1},
                                 {"page_char_offset", start},
                                 {"matched_text", encoded(whole.subspan(start, end - start))},
                                 {"snippet", encoded(whole.subspan(from, to - from))}});
            at += static_cast<std::ptrdiff_t>(needle.size());
        }
    }
    Json result = {{"total_pages", pages.size()},
                   {"page_anchor_kind", pages.size() == 1 ? "single_page" : "fulltext_form_feed"},
                   {"total_matches", total},
                   {"returned_matches", found.size()},
                   {"snippets", std::move(found)}};
    if (!request.text.empty())
        result["query"] = request.text;
    if (request.page)
        result["page_filter"] = *request.page;
    return result;
}
} // namespace paperbridge
