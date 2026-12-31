#include "pages.hpp"
#include <nlohmann/json.hpp>
#include <paperbridge/app/access.hpp>
#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/discovery.hpp>
#include <paperbridge/app/identity.hpp>
#include <paperbridge/app/import.hpp>
#include <paperbridge/app/mirror.hpp>
#include <paperbridge/app/pdf.hpp>
#include <paperbridge/app/platform.hpp>
#include <paperbridge/app/providers.hpp>
#include <paperbridge/app/records.hpp>
#include <paperbridge/app/research.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <span>
#include <thread>
#include <unordered_set>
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
    result.reserve(text.size());
    for (const auto c : text) {
        utf8proc_uint8_t bytes[4];
        const auto width = utf8proc_encode_char(c, bytes);
        result.append(reinterpret_cast<const char*>(bytes), static_cast<std::size_t>(width));
    }
    return result;
}
} // namespace

Outcome<Json> findPaper(const fs::path& root, std::string_view id) try {
    constexpr Failure missing{"not_found", "The corpus has no such paper."};
    if (id.starts_with("paperseed:"))
        id.remove_prefix(10);
    std::error_code existsEc;
    if (!fs::exists(root / "corpus.json", existsEc) || existsEc)
        return std::unexpected(missing);
    const bool hash = id.size() >= 4 && id.find_first_not_of("0123456789abcdef") == id.npos;
    std::vector<DocumentId> wanted;
    std::string doiNorm, arxivNorm, isbnNorm;
    for (const auto* field : {"doi", "arxiv_id", "isbn"}) {
        auto value = id;
        const auto prefix = std::string(field == std::string_view("arxiv_id") ? "arxiv" : field);
        if (value.starts_with(prefix + ":"))
            value.remove_prefix(prefix.size() + 1);
        if (auto known = documentId(field, value)) {
            if (std::string_view(field) == "doi")
                doiNorm = known->value;
            else if (std::string_view(field) == "arxiv_id")
                arxivNorm = known->value;
            else
                isbnNorm = known->value;
            wanted.push_back(std::move(*known));
        }
    }
    if (auto cached = readCachedCatalogRow(root, id, hash, doiNorm, arxivNorm, isbnNorm)) {
        if (cached->status == CatalogRowStatus::Ambiguous)
            return std::unexpected(
                Failure{"ambiguous_id", "More than one stored paper starts with this ID. Use "
                                        "more characters."});
        if (cached->status == CatalogRowStatus::NotFound)
            return std::unexpected(missing);
        auto parsed = Json::parse(cached->rowJson, nullptr, false);
        if (!parsed.is_discarded() && parsed.is_object())
            return parsed;
    }
    auto catalog = loadCatalog(root);
    if (!catalog)
        return std::unexpected(catalog.error());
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

bool indexStoredPaper(const fs::path& root, const Json& paper) try {
    const auto& metadata = paper.at("metadata");
    CachedPaper entry{};
    entry.id = metadata.at("id").get<std::string>();
    entry.hash = paper.contains("file") ? paper.at("file").value("hash", "") : "";
    if (entry.hash.size() == 64 && entry.id.size() == 12 && entry.hash.starts_with(entry.id)) {
        std::error_code ec;
        const auto textPath = root / "text" / entry.hash.substr(0, 2) / (entry.hash + ".txt");
        entry.fullText = fs::is_regular_file(fs::symlink_status(textPath, ec)) && !ec;
    }
    return static_cast<bool>(indexPaper(root, entry));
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

    const auto itemType = text(metadata, {"item_type", "work_type"});
    const char* entryType = "article";
    if (itemType == "proceedings-article")
        entryType = "inproceedings";
    else if (itemType == "book-chapter" || itemType == "book-section" || itemType == "book-part" ||
             itemType == "reference-entry")
        entryType = "incollection";
    else if (itemType == "book" || itemType == "monograph" || itemType == "edited-book" ||
             itemType == "reference-book" || itemType == "proceedings")
        entryType = "book";
    else if (itemType == "dissertation")
        entryType = "phdthesis";
    else if (itemType == "report" || itemType == "report-component")
        entryType = "techreport";
    else if (!itemType.empty() && itemType != "journal-article")
        entryType = "misc";

    std::string result = std::string("@") + entryType + "{" + key;
    auto add = [&](const char* field, const std::string& value) {
        if (!value.empty())
            result += std::string(",\n  ") + field + " = {" + value + "}";
    };
    const auto title = escaped(text(metadata, {"title"}));
    if (!title.empty())
        add("title", "{" + title + "}");
    add("author", authors);
    const auto venue = escaped(
        text(metadata, {"booktitle", "container_title", "venue", "journal", "publication_title"}));
    const bool inBook =
        std::string_view(entryType) == "inproceedings" || std::string_view(entryType) == "incollection";
    if (inBook)
        add("booktitle", venue);
    else if (std::string_view(entryType) == "article")
        add("journal", venue);
    else if (std::string_view(entryType) != "book")
        add(!text(metadata, {"booktitle"}).empty() ? "booktitle" : "journal", venue);
    add("year", year);
    add("volume", escaped(text(metadata, {"volume"})));
    add("number", escaped(text(metadata, {"issue", "number"})));
    auto pages = text(metadata, {"page", "pages"});
    if (!pages.empty() && !pages.contains("--")) {
        const auto dash = pages.find('-');
        if (dash != pages.npos && dash > 0 && dash + 1 < pages.size() &&
            pages.find('-', dash + 1) == pages.npos)
            pages = pages.substr(0, dash) + "--" + pages.substr(dash + 1);
    }
    add("pages", escaped(pages));
    add("articleno", escaped(text(metadata, {"article_number"})));
    const auto publisher = escaped(text(metadata, {"publisher"}));
    add("publisher", !publisher.empty() ? publisher : (std::string_view(entryType) == "book" ? venue : ""));
    add("address", escaped(text(metadata, {"publisher_location", "address"})));
    add("doi", escaped(doi));
    add("url", escaped(text(metadata, {"url"})));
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
    if (pages.size() > 1 && pages.back().find_first_not_of(" \t\r\n") == std::string_view::npos)
        pages.pop_back();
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
            if (pages[n].find_first_not_of(" \t\r\n") == std::string_view::npos)
                continue;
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

namespace {
bool isValidHash(std::string_view hash) {
    return hash.size() == 64 && hash.find_first_not_of("0123456789abcdef") == hash.npos;
}

std::string sanitizeSegment(std::string_view input, std::size_t maxChars) {
    std::string cleaned;
    cleaned.reserve(input.size());
    bool prevSpace = true;
    for (const char c : input) {
        const auto uc = static_cast<unsigned char>(c);
        const bool bad = uc < 0x20 || uc == 0x7f || std::string_view("\\/:*?\"<>|").contains(c);
        if (bad || c == ' ') {
            if (!prevSpace) {
                cleaned += ' ';
                prevSpace = true;
            }
        } else {
            cleaned += c;
            prevSpace = false;
        }
    }
    while (!cleaned.empty() && (cleaned.back() == ' ' || cleaned.back() == '.'))
        cleaned.pop_back();
    while (!cleaned.empty() && (cleaned.front() == ' ' || cleaned.front() == '.'))
        cleaned.erase(cleaned.begin());

    // Truncate by UTF-8 codepoints so we never split a multibyte sequence.
    std::size_t codepoints = 0;
    std::size_t bytes = 0;
    while (bytes < cleaned.size() && codepoints < maxChars) {
        utf8proc_int32_t cp = 0;
        const auto width =
            utf8proc_iterate(reinterpret_cast<const utf8proc_uint8_t*>(cleaned.data() + bytes),
                             static_cast<utf8proc_ssize_t>(cleaned.size() - bytes), &cp);
        if (width <= 0) {
            ++bytes;
        } else {
            bytes += static_cast<std::size_t>(width);
        }
        ++codepoints;
    }
    cleaned.resize(bytes);
    while (!cleaned.empty() && (cleaned.back() == ' ' || cleaned.back() == '.'))
        cleaned.pop_back();
    return cleaned;
}

std::string authorShard(std::string_view author) {
    if (!author.empty()) {
        const auto uc = static_cast<unsigned char>(author.front());
        if ((uc >= 'A' && uc <= 'Z') || (uc >= 'a' && uc <= 'z'))
            return std::string(1, static_cast<char>(std::toupper(uc)));
    }
    return "0-9";
}
} // namespace

Outcome<Json> verifyCorpus(const fs::path& root) try {
    Json rows = Json::array();
    std::size_t damaged = 0;
    std::error_code existsEc;
    if (fs::exists(root / "corpus.json", existsEc) && !existsEc) {
        auto catalog = loadCatalog(root, &damaged);
        if (!catalog)
            return std::unexpected(catalog.error());
        rows = **catalog;
    }

    std::size_t verified = 0;
    Json missingFiles = Json::array();
    Json corruptFiles = Json::array();
    Json missingText = Json::array();
    struct VerifyTask {
        fs::path filesDir;
        fs::path filesShard;
        fs::path filePath;
        fs::path textDir;
        fs::path textShard;
        fs::path textPath;
        std::string hash;
        bool checkText = false;
    };
    std::vector<VerifyTask> tasks;
    tasks.reserve(rows.size());
    std::unordered_set<std::string> referencedFiles;
    std::unordered_set<std::string> referencedText;
    std::vector<std::string> missingFilesVec;
    std::vector<std::string> corruptFilesVec;
    std::vector<std::string> missingTextVec;
    const auto filesDir = root / "files";
    const auto textDir = root / "text";
    const bool filesDirIsLink = platform::isLink(filesDir);
    const bool textDirIsLink = platform::isLink(textDir);

    for (const auto& row : rows) {
        const auto& paper = row.at("paper");
        if (!paper.contains("file") || !paper.at("file").is_object())
            continue;
        const auto& file = paper.at("file");
        const auto id = paper.at("metadata").at("id").get<std::string>();
        const auto hash = file.value("hash", "");
        if (!isValidHash(hash) || id.size() != 12 || !hash.starts_with(id)) {
            corruptFilesVec.push_back(hash.empty() ? id : hash);
            continue;
        }
        const auto shard = hash.substr(0, 2);
        auto ext = fs::path(file.value("path", "")).extension().string();
        if (ext.empty())
            ext = ".pdf";
        const auto filesShard = filesDir / shard;
        const auto filePath = (filesShard / (hash + ext)).lexically_normal();
        referencedFiles.insert(filePath.string());

        VerifyTask task;
        task.filesDir = filesDir;
        task.filesShard = filesShard;
        task.filePath = filePath;
        task.hash = hash;
        if (hasText(row)) {
            task.textDir = textDir;
            task.textShard = textDir / shard;
            task.textPath = (task.textShard / (hash + ".txt")).lexically_normal();
            task.checkText = true;
            referencedText.insert(task.textPath.string());
        }
        tasks.push_back(std::move(task));
    }

    struct WorkerOut {
        std::size_t verified = 0;
        std::vector<std::string> missingFiles;
        std::vector<std::string> corruptFiles;
        std::vector<std::string> missingText;
    };
    auto isSymlinkNoThrow = [](const fs::path& p) noexcept {
        std::error_code ec;
        const auto st = fs::symlink_status(p, ec);
        return !ec && fs::is_symlink(st);
    };
    auto runSlice = [&](std::size_t begin, std::size_t end, WorkerOut& out) {
        for (std::size_t i = begin; i < end; ++i) {
            const auto& task = tasks[i];
            try {
                std::error_code statEc;
                const auto status = fs::symlink_status(task.filePath, statEc);
                if (filesDirIsLink || isSymlinkNoThrow(task.filesShard)) {
                    out.corruptFiles.push_back(task.filePath.string());
                } else if (statEc || status.type() == fs::file_type::not_found) {
                    out.missingFiles.push_back(task.filePath.string());
                } else if (!fs::is_regular_file(status)) {
                    out.corruptFiles.push_back(task.filePath.string());
                } else {
                    auto bytes = loadFile(task.filePath);
                    if (!bytes || contentHash(*bytes) != task.hash)
                        out.corruptFiles.push_back(task.filePath.string());
                    else
                        ++out.verified;
                }
                if (task.checkText) {
                    std::error_code textEc;
                    const auto textStatus = fs::symlink_status(task.textPath, textEc);
                    if (textDirIsLink || isSymlinkNoThrow(task.textShard) || textEc ||
                        !fs::is_regular_file(textStatus))
                        out.missingText.push_back(task.textPath.string());
                }
            } catch (...) {
                out.corruptFiles.push_back(task.filePath.string());
            }
        }
    };

    const std::size_t hw = std::max<std::size_t>(1, std::thread::hardware_concurrency());
    const std::size_t numWorkers =
        tasks.size() < 16 ? 1 : std::min<std::size_t>({hw, 8uz, tasks.size() / 4});
    std::vector<WorkerOut> workerOuts(numWorkers);
    if (numWorkers == 1) {
        runSlice(0, tasks.size(), workerOuts[0]);
    } else {
        std::vector<std::jthread> workers;
        workers.reserve(numWorkers);
        const std::size_t chunk = (tasks.size() + numWorkers - 1) / numWorkers;
        for (std::size_t w = 0; w < numWorkers; ++w) {
            const std::size_t begin = w * chunk;
            const std::size_t end = std::min(tasks.size(), begin + chunk);
            if (begin < end)
                workers.emplace_back([&, begin, end, w] { runSlice(begin, end, workerOuts[w]); });
        }
    }
    for (auto& out : workerOuts) {
        verified += out.verified;
        missingFilesVec.insert(missingFilesVec.end(),
                               std::make_move_iterator(out.missingFiles.begin()),
                               std::make_move_iterator(out.missingFiles.end()));
        corruptFilesVec.insert(corruptFilesVec.end(),
                               std::make_move_iterator(out.corruptFiles.begin()),
                               std::make_move_iterator(out.corruptFiles.end()));
        missingTextVec.insert(missingTextVec.end(),
                              std::make_move_iterator(out.missingText.begin()),
                              std::make_move_iterator(out.missingText.end()));
    }
    std::ranges::sort(missingFilesVec);
    std::ranges::sort(corruptFilesVec);
    std::ranges::sort(missingTextVec);
    for (auto& s : missingFilesVec)
        missingFiles.push_back(std::move(s));
    for (auto& s : corruptFilesVec)
        corruptFiles.push_back(std::move(s));
    for (auto& s : missingTextVec)
        missingText.push_back(std::move(s));

    std::vector<std::string> orphans;
    auto scanOrphans = [&](const char* subdir, const std::unordered_set<std::string>& referenced) {
        const auto base = root / subdir;
        std::error_code dirEc;
        const auto baseStatus = fs::symlink_status(base, dirEc);
        if (dirEc || !fs::is_directory(baseStatus))
            return;
        std::error_code iterEc;
        for (fs::recursive_directory_iterator it(
                 base, fs::directory_options::skip_permission_denied, iterEc),
             end;
             !iterEc && it != end; it.increment(iterEc)) {
            std::error_code entryEc;
            const auto entryStatus = fs::symlink_status(it->path(), entryEc);
            if (entryEc || !fs::is_regular_file(entryStatus))
                continue;
            const auto norm = it->path().lexically_normal().string();
            if (!referenced.contains(norm))
                orphans.push_back(norm);
        }
    };
    scanOrphans("files", referencedFiles);
    scanOrphans("text", referencedText);
    std::ranges::sort(orphans);

    Json orphanFiles = Json::array();
    for (auto& p : orphans)
        orphanFiles.push_back(std::move(p));

    const bool ok = missingFiles.empty() && corruptFiles.empty() && damaged == 0;
    Json result = {
        {"corpus", root.string()},
        {"papers", rows.size()},
        {"verified", verified},
        {"missing_files", std::move(missingFiles)},
        {"corrupt_files", std::move(corruptFiles)},
        {"missing_text", std::move(missingText)},
        {"orphan_files", std::move(orphanFiles)},
        {"ok", ok},
    };
    if (damaged > 0)
        result["damaged_records"] = damaged;
    return result;
} catch (const Json::exception&) {
    return std::unexpected(kInvalidCorpus);
}

namespace {
struct InferredMeta {
    std::string title;
    std::string arxivId;
    std::string doi;
};

InferredMeta inferMetadataFromText(std::string_view fulltext, std::string_view fallbackId) {
    InferredMeta out;
    const auto head = fulltext.substr(0, std::min<std::size_t>(fulltext.size(), 4096));

    // Extract arXiv ID (e.g. arXiv:2401.12345 or arXiv:2401.12345v2)
    auto findCaseInsensitive = [](std::string_view hay, std::string_view needle) -> std::size_t {
        for (std::size_t i = 0; i + needle.size() <= hay.size(); ++i) {
            bool match = true;
            for (std::size_t j = 0; j < needle.size(); ++j) {
                if (std::tolower(static_cast<unsigned char>(hay[i + j])) !=
                    std::tolower(static_cast<unsigned char>(needle[j]))) {
                    match = false;
                    break;
                }
            }
            if (match)
                return i;
        }
        return hay.npos;
    };
    if (const auto pos = findCaseInsensitive(head, "arxiv:"); pos != head.npos) {
        std::size_t start = pos + 6;
        while (start < head.size() && head[start] == ' ')
            ++start;
        std::size_t end = start;
        while (end < head.size() &&
               (std::isdigit(static_cast<unsigned char>(head[end])) || head[end] == '.' ||
                head[end] == 'v' || head[end] == 'V'))
            ++end;
        const auto cand = head.substr(start, end - start);
        if (cand.size() >= 9 && cand[4] == '.') {
            const auto vPos = cand.find_first_of("vV");
            out.arxivId = std::string(vPos == cand.npos ? cand : cand.substr(0, vPos));
        }
    }

    // Extract DOI (10.NNNN/...)
    for (std::size_t pos = head.find("10."); pos != head.npos; pos = head.find("10.", pos + 3)) {
        if (pos > 0 && std::isalnum(static_cast<unsigned char>(head[pos - 1])))
            continue;
        std::size_t end = pos + 3;
        while (end < head.size() && std::isdigit(static_cast<unsigned char>(head[end])))
            ++end;
        if (end - (pos + 3) < 4 || end >= head.size() || head[end] != '/')
            continue;
        ++end;
        while (end < head.size()) {
            const unsigned char c = static_cast<unsigned char>(head[end]);
            if (c <= 0x20 || c >= 0x7F || std::string_view("<>\"'{}|\\^`[]()").contains(static_cast<char>(c)))
                break;
            ++end;
        }
        auto cand = std::string(head.substr(pos, end - pos));
        while (!cand.empty() && std::string_view(".,;:").contains(cand.back()))
            cand.pop_back();
        if (const auto norm = normalizedDoi(cand); !norm.empty()) {
            out.doi = norm;
            break;
        }
    }

    // Extract first plausible title line from page 1
    std::size_t lineStart = 0;
    std::size_t linesSeen = 0;
    while (lineStart < head.size() && linesSeen < 25) {
        const auto nl = head.find_first_of("\r\n\f", lineStart);
        auto line = head.substr(lineStart, nl == head.npos ? head.size() - lineStart : nl - lineStart);
        lineStart = nl == head.npos ? head.size() : nl + 1;
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.front())))
            line.remove_prefix(1);
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back())))
            line.remove_suffix(1);
        if (line.empty())
            continue;
        ++linesSeen;
        if (line.size() < 8 || line.size() > 220)
            continue;
        std::string lower;
        lower.reserve(line.size());
        for (unsigned char c : line)
            lower.push_back(static_cast<char>(std::tolower(c)));
        if (lower.starts_with("arxiv:") || lower.starts_with("http://") ||
            lower.starts_with("https://") || lower.starts_with("published as ") ||
            lower.starts_with("preprint") || lower.starts_with("proceedings of ") ||
            (lower.starts_with("the ") && lower.contains("conference on ")) ||
            lower.contains("@"))
            continue;
        const auto alphaCount = std::ranges::count_if(
            line, [](unsigned char c) { return std::isalpha(c) != 0; });
        if (alphaCount < 6)
            continue;
        out.title = std::string(line);
        break;
    }
    if (out.title.empty())
        out.title = "Recovered paper " + std::string(fallbackId);
    return out;
}
} // namespace

Outcome<Json> repairCorpus(const fs::path& root) try {
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    auto initial = verifyCorpus(root);
    if (!initial)
        return std::unexpected(initial.error());

    const auto filesBase = (root / "files").lexically_normal();
    const auto textBase = (root / "text").lexically_normal();
    std::size_t recovered = 0;
    std::size_t prunedInvalid = 0;
    std::size_t prunedText = 0;
    std::size_t failed = 0;

    const auto filesPrefix = filesBase.generic_string() + '/';
    const auto textPrefix = textBase.generic_string() + '/';
    std::vector<fs::path> fileOrphans;

    for (const auto& orphanVal : initial->at("orphan_files")) {
        const fs::path path(orphanVal.get<std::string>());
        if (platform::isLink(path)) {
            ++failed;
            continue;
        }
        std::error_code stEc;
        const auto status = fs::symlink_status(path, stEc);
        if (stEc || !fs::is_regular_file(status))
            continue;

        const auto normPath = path.lexically_normal();
        const auto normStr = normPath.generic_string();
        if (normStr.starts_with(textPrefix)) {
            std::error_code rmEc;
            if (fs::remove(normPath, rmEc) && !rmEc)
                ++prunedText;
            else
                ++failed;
            continue;
        }
        if (normStr.starts_with(filesPrefix))
            fileOrphans.push_back(normPath);
    }

    enum class OrphanKind { LoadFailed, InvalidPdf, ValidPdf };
    struct PreparedOrphan {
        fs::path normPath;
        OrphanKind kind = OrphanKind::LoadFailed;
        std::string bytes;
        std::string hash;
        InferredMeta inferred;
    };

    const std::size_t hw = std::max<std::size_t>(1, std::thread::hardware_concurrency());
    constexpr std::size_t kBatchSize = 8;
    for (std::size_t batchStart = 0; batchStart < fileOrphans.size(); batchStart += kBatchSize) {
        const std::size_t batchEnd = std::min(fileOrphans.size(), batchStart + kBatchSize);
        const std::size_t batchCount = batchEnd - batchStart;
        std::vector<PreparedOrphan> batch(batchCount);

        auto prepareSlice = [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i) {
                auto& slot = batch[i];
                try {
                    slot.normPath = fileOrphans[batchStart + i];
                    auto bytes = loadFile(slot.normPath);
                    if (!bytes) {
                        slot.kind = OrphanKind::LoadFailed;
                        continue;
                    }
                    if (!pages::pdfProblem(*bytes).empty()) {
                        slot.kind = OrphanKind::InvalidPdf;
                        continue;
                    }
                    slot.kind = OrphanKind::ValidPdf;
                    slot.hash = contentHash(*bytes);
                    std::string extractedText;
                    if (auto textRes = extractPdf(*bytes, {}, Clock::now() + 10s); textRes)
                        extractedText = std::move(*textRes);
                    slot.inferred = inferMetadataFromText(extractedText, slot.hash.substr(0, 12));
                    slot.bytes = std::move(*bytes);
                } catch (...) {
                    slot.kind = OrphanKind::LoadFailed;
                    slot.bytes.clear();
                }
            }
        };

        const std::size_t numWorkers =
            batchCount < 2 ? 1 : std::min<std::size_t>({hw, 8uz, batchCount});
        if (numWorkers == 1) {
            prepareSlice(0, batchCount);
        } else {
            std::vector<std::jthread> workers;
            workers.reserve(numWorkers);
            const std::size_t chunk = (batchCount + numWorkers - 1) / numWorkers;
            for (std::size_t w = 0; w < numWorkers; ++w) {
                const std::size_t b = w * chunk;
                const std::size_t e = std::min(batchCount, b + chunk);
                if (b < e)
                    workers.emplace_back([&, b, e] { prepareSlice(b, e); });
            }
        }

        for (auto& slot : batch) {
            if (slot.kind == OrphanKind::LoadFailed) {
                ++failed;
                continue;
            }
            if (slot.kind == OrphanKind::InvalidPdf) {
                std::error_code rmEc;
                if (fs::remove(slot.normPath, rmEc) && !rmEc)
                    ++prunedInvalid;
                else
                    ++failed;
                continue;
            }
            ImportRequest req;
            req.bytes = std::move(slot.bytes);
            req.name = "paper.pdf";
            req.metadata["title"] = slot.inferred.title;
            req.metadata["license"] = "unknown";
            if (!slot.inferred.arxivId.empty())
                req.metadata["arxiv_id"] = slot.inferred.arxivId;
            if (!slot.inferred.doi.empty())
                req.metadata["doi"] = slot.inferred.doi;
            req.fulltext = true;
            req.deadline = Clock::now() + 20s;

            auto saved = importPaper(root, req);
            if (!saved) {
                req.fulltext = false;
                req.deadline = Clock::now() + 20s;
                saved = importPaper(root, req);
            }
            if (!saved) {
                ++failed;
                continue;
            }
            const auto canonicalPath =
                (root / "files" / slot.hash.substr(0, 2) / (slot.hash + ".pdf"))
                    .lexically_normal();
            if (slot.normPath != canonicalPath) {
                std::error_code rmEc;
                fs::remove(slot.normPath, rmEc);
            }
            ++recovered;
        }
    }

    if (recovered > 0)
        static_cast<void>(indexStored(root));

    auto after = verifyCorpus(root);
    if (!after)
        return std::unexpected(after.error());
    (*after)["repair"] = {
        {"recovered", recovered},
        {"pruned_invalid", prunedInvalid},
        {"pruned_text", prunedText},
        {"failed", failed},
    };
    return after;
} catch (const Json::exception&) {
    return std::unexpected(kInvalidCorpus);
}

Outcome<Json> exportGrimmoryTree(const fs::path& root, const fs::path& outDir, bool hardlink,
                                 bool incremental) try {
    Json rows = Json::array();
    std::error_code existsEc;
    if (fs::exists(root / "corpus.json", existsEc) && !existsEc) {
        auto catalog = loadCatalog(root);
        if (!catalog)
            return std::unexpected(catalog.error());
        rows = **catalog;
    }

    if (platform::isLink(outDir))
        return std::unexpected(
            Failure{"export_failed", "Export output directory must not be a symbolic link."});
    std::error_code mkEc;
    fs::create_directories(outDir, mkEc);
    if (mkEc || platform::isLink(outDir))
        return std::unexpected(
            Failure{"export_failed", "Could not create export output directory."});
    const auto filesRoot = root / "files";
    if (platform::isLink(filesRoot))
        return std::unexpected(kInvalidCorpus);

    std::unordered_set<std::string> existingIds;
    if (incremental) {
        std::error_code iterEc;
        for (fs::recursive_directory_iterator it(
                 outDir, fs::directory_options::skip_permission_denied, iterEc),
             end;
             !iterEc && it != end; it.increment(iterEc)) {
            std::error_code stEc;
            const auto st = fs::symlink_status(it->path(), stEc);
            if (stEc || !fs::is_regular_file(st))
                continue;
            const auto fname = it->path().filename().string();
            // Match trailing "[<12-hex-id>].pdf"
            if (fname.size() >= 18 && fname.ends_with("].pdf") &&
                fname[fname.size() - 18] == '[') {
                const auto candidate = fname.substr(fname.size() - 17, 12);
                if (candidate.find_first_not_of("0123456789abcdef") == std::string::npos)
                    existingIds.insert(candidate);
            }
        }
    }

    std::size_t exportedCount = 0;
    std::size_t skippedCount = 0;

    for (const auto& row : rows) {
        const auto& paper = row.at("paper");
        const auto& metadata = paper.at("metadata");
        const auto id = metadata.at("id").get<std::string>();
        if (incremental && existingIds.contains(id)) {
            ++skippedCount;
            continue;
        }
        if (!paper.contains("file") || !paper.at("file").is_object()) {
            ++skippedCount;
            continue;
        }
        const auto& file = paper.at("file");
        const auto hash = file.value("hash", "");
        if (!isValidHash(hash)) {
            ++skippedCount;
            continue;
        }
        auto ext = fs::path(file.value("path", "")).extension().string();
        std::string lowerExt = ext;
        std::ranges::transform(lowerExt, lowerExt.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (lowerExt.empty())
            lowerExt = ".pdf";
        if (lowerExt != ".pdf") {
            ++skippedCount;
            continue;
        }
        const auto srcShard = filesRoot / hash.substr(0, 2);
        const auto srcPath = srcShard / (hash + (ext.empty() ? ".pdf" : ext));
        std::error_code srcEc;
        if (platform::isLink(srcShard) || !fs::is_regular_file(fs::symlink_status(srcPath, srcEc)) ||
            srcEc) {
            ++skippedCount;
            continue;
        }

        const auto authors = names(metadata);
        auto author = sanitizeSegment(authors.empty() ? std::string_view("Unknown")
                                                      : std::string_view(authors.front()),
                                      36);
        if (author.empty())
            author = "Unknown";
        auto title = sanitizeSegment(text(metadata, {"title"}), 72);
        if (title.empty())
            title = "Untitled";

        const auto shardDir = outDir / authorShard(author);
        if (platform::isLink(shardDir))
            return std::unexpected(
                Failure{"export_failed", "Shard directory must not be a symbolic link."});
        std::error_code shardEc;
        fs::create_directories(shardDir, shardEc);
        if (shardEc || platform::isLink(shardDir))
            return std::unexpected(
                Failure{"export_failed", "Could not create shard directory for export."});

        const auto dest = shardDir / (author + " - " + title + " [" + id + "].pdf");
        std::error_code destEc;
        if (fs::exists(fs::symlink_status(dest, destEc)) && !destEc) {
            ++skippedCount;
            continue;
        }

        bool copied = false;
        if (hardlink) {
            std::error_code linkEc;
            fs::create_hard_link(srcPath, dest, linkEc);
            if (!linkEc) {
                copied = true;
            } else if (linkEc == std::errc::cross_device_link ||
                       linkEc == std::errc::operation_not_supported ||
                       linkEc == std::errc::operation_not_permitted) {
                std::error_code copyEc;
                copied = fs::copy_file(srcPath, dest, fs::copy_options::skip_existing, copyEc) &&
                         !copyEc;
            }
        } else {
            std::error_code copyEc;
            copied =
                fs::copy_file(srcPath, dest, fs::copy_options::skip_existing, copyEc) && !copyEc;
        }

        if (copied)
            ++exportedCount;
        else
            ++skippedCount;
    }

    return Json{
        {"exported", exportedCount},
        {"skipped", skippedCount},
        {"out", outDir.string()},
    };
} catch (const Json::exception&) {
    return std::unexpected(kInvalidCorpus);
}

Outcome<Json> mergeCorpus(const fs::path& dstRoot, const fs::path& srcRoot) try {
    std::error_code canonEc;
    const auto dstCanon = fs::weakly_canonical(dstRoot, canonEc);
    const auto srcCanon = fs::weakly_canonical(srcRoot, canonEc);
    if (!canonEc && dstCanon == srcCanon)
        return std::unexpected(
            Failure{"invalid_input", "Source and destination corpora must be different."});
    std::error_code eqEc;
    if (fs::equivalent(dstRoot, srcRoot, eqEc) && !eqEc)
        return std::unexpected(
            Failure{"invalid_input", "Source and destination corpora must be different."});
    std::error_code existsEc;
    if (!fs::exists(srcRoot / "corpus.json", existsEc) || existsEc)
        return std::unexpected(
            Failure{"not_found", "Source corpus has no corpus.json to merge."});
    auto catalog = loadCatalog(srcRoot);
    if (!catalog)
        return std::unexpected(catalog.error());

    std::unordered_set<std::string> existingHashes;
    if (fs::exists(dstRoot / "corpus.json", existsEc) && !existsEc) {
        if (auto dstCatalog = loadCatalog(dstRoot)) {
            for (const auto& row : **dstCatalog) {
                const auto& p = row.at("paper");
                if (p.contains("file") && p.at("file").is_object()) {
                    if (const auto h = p.at("file").value("hash", ""); !h.empty())
                        existingHashes.insert(h);
                }
            }
        }
    }

    std::size_t mergedCount = 0;
    std::size_t skippedCount = 0;
    std::size_t errorCount = 0;

    for (const auto& row : **catalog) {
        const auto& paper = row.at("paper");
        const auto& metadata = paper.at("metadata");
        const auto id = metadata.at("id").get<std::string>();
        if (!paper.contains("file") || !paper.at("file").is_object()) {
            ++skippedCount;
            continue;
        }
        const auto& file = paper.at("file");
        const auto hash = file.value("hash", "");
        if (!isValidHash(hash) || existingHashes.contains(hash)) {
            ++skippedCount;
            continue;
        }

        auto pdfBytes = loadPdf(srcRoot, id, hash);
        if (!pdfBytes) {
            ++skippedCount;
            continue;
        }

        ImportRequest request{};
        request.bytes = std::move(*pdfBytes);
        request.name = fs::path(file.value("path", "")).filename();
        if (request.name.empty())
            request.name = id + ".pdf";
        request.metadata = nlohmann::ordered_json::object();
        for (const auto& [k, v] : metadata.items()) {
            if (k != "id")
                request.metadata[k] = nlohmann::ordered_json::parse(v.dump());
        }
        request.fulltext = hasText(row);
        request.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);

        auto saved = importPaper(dstRoot, request);
        if (!saved) {
            ++errorCount;
            continue;
        }
        static_cast<void>(indexStoredPaper(dstRoot, Json::parse(saved->paper.dump())));
        ++mergedCount;
    }

    return Json{
        {"merged", mergedCount},
        {"skipped", skippedCount},
        {"errors", errorCount},
    };
} catch (const Json::exception&) {
    return std::unexpected(kInvalidCorpus);
}

Outcome<Json> seedPaperRefs(const LocalPolicy& policy, std::string_view id, std::size_t limit,
                            std::stop_token stop) try {
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;

    std::string hitId(id);
    std::string localText;
    if (auto row = findPaper(policy.corpus, id)) {
        const auto& paper = row->at("paper");
        const auto& meta = paper.at("metadata");
        if (const auto doi = text(meta, {"doi"}); !doi.empty())
            hitId = "doi:" + doi;
        else if (const auto ax = text(meta, {"arxiv_id"}); !ax.empty())
            hitId = "arxiv:" + ax;
        else
            hitId = "paperseed:" + meta.at("id").get<std::string>();
        if (hasText(*row) && paper.contains("file")) {
            const auto hash = paper.at("file").value("hash", "");
            const auto pid = meta.at("id").get<std::string>();
            if (auto loaded = loadText(policy.corpus, pid, hash); loaded)
                localText = std::move(*loaded);
        }
    }

    std::vector<Json> candidates;
    std::unordered_set<std::string> seenKeys;
    auto pushCandidate = [&](Json candidate, const std::string& dedupKey) {
        if (dedupKey.empty() || !seenKeys.insert(dedupKey).second)
            return;
        candidates.push_back(std::move(candidate));
    };

    // 1. Walk citegraph.sqlite (works offline!) + optional online refs if enabled.
    const Json citeArgs = {
        {"direction", "refs"},
        {"hit_id", hitId},
        {"limit", std::min<std::size_t>(limit * 2, 100)},
        {"offset", 0},
        {"refresh", false},
    };
    if (auto refs = citations(policy, citeArgs, {stop, Clock::now() + 20s}); refs &&
        refs->contains("hits") && refs->at("hits").is_array()) {
        for (const auto& hit : refs->at("hits")) {
            if (!hit.is_object())
                continue;
            const auto& ids = hit.contains("ids") && hit.at("ids").is_object() ? hit.at("ids")
                                                                               : Json::object();
            const auto doi = normalizedDoi(text(ids, {"doi"}));
            const auto ax = arxivId(text(ids, {"arxiv"}));
            if (doi.empty() && ax.empty() && !hit.contains("oa_pdf_url"))
                continue;
            const std::string key = !doi.empty() ? "doi:" + doi
                                    : !ax.empty() ? "arxiv:" + ax
                                                  : text(hit, {"hit_id"});
            Json qHit = hit;
            if (text(qHit, {"hit_id"}).empty())
                qHit["hit_id"] = key;
            if (text(qHit, {"title"}).empty())
                qHit["title"] = key;
            pushCandidate(std::move(qHit), key);
        }
    }

    // 2. Scan the References tail (last 35%) of local fulltext for arXiv IDs and DOIs.
    if (!localText.empty()) {
        const std::size_t tailStart =
            localText.size() > 4096 ? (localText.size() * 65) / 100 : 0;
        const std::string_view tail(localText.data() + tailStart, localText.size() - tailStart);

        // arXiv:NNNN.NNNNN
        for (std::size_t pos = 0; pos + 15 <= tail.size(); ++pos) {
            if ((tail[pos] == 'a' || tail[pos] == 'A') &&
                (tail[pos + 1] == 'r' || tail[pos + 1] == 'R') &&
                (tail[pos + 2] == 'x' || tail[pos + 2] == 'X') &&
                (tail[pos + 3] == 'i' || tail[pos + 3] == 'I') &&
                (tail[pos + 4] == 'v' || tail[pos + 4] == 'V') && tail[pos + 5] == ':') {
                std::size_t s = pos + 6;
                while (s < tail.size() && tail[s] == ' ')
                    ++s;
                std::size_t e = s;
                while (e < tail.size() &&
                       (std::isdigit(static_cast<unsigned char>(tail[e])) || tail[e] == '.' ||
                        tail[e] == 'v' || tail[e] == 'V'))
                    ++e;
                if (const auto ax = arxivId(tail.substr(s, e - s)); !ax.empty()) {
                    const std::string key = "arxiv:" + ax;
                    pushCandidate(Json{{"hit_id", key},
                                       {"title", "arXiv:" + ax},
                                       {"ids", {{"arxiv", ax}}}},
                                  key);
                }
                pos = e;
            }
        }
        // DOIs (10.NNNN/...)
        for (std::size_t pos = tail.find("10."); pos != tail.npos; pos = tail.find("10.", pos + 3)) {
            if (pos > 0 && std::isalnum(static_cast<unsigned char>(tail[pos - 1])))
                continue;
            std::size_t e = pos + 3;
            while (e < tail.size() && std::isdigit(static_cast<unsigned char>(tail[e])))
                ++e;
            if (e - (pos + 3) < 4 || e >= tail.size() || tail[e] != '/')
                continue;
            ++e;
            while (e < tail.size()) {
                const unsigned char c = static_cast<unsigned char>(tail[e]);
                if (c <= 0x20 || c >= 0x7F ||
                    std::string_view("<>\"'{}|\\^`[]()").contains(static_cast<char>(c)))
                    break;
                ++e;
            }
            auto cand = std::string(tail.substr(pos, e - pos));
            while (!cand.empty() && std::string_view(".,;:").contains(cand.back()))
                cand.pop_back();
            if (const auto norm = normalizedDoi(cand); !norm.empty()) {
                const std::string key = "doi:" + norm;
                pushCandidate(Json{{"hit_id", key}, {"title", norm}, {"ids", {{"doi", norm}}}},
                              key);
            }
        }
    }

    std::size_t queued = 0;
    std::size_t alreadyCached = 0;
    for (const auto& candidate : candidates) {
        if (stop.stop_requested())
            return std::unexpected(kCancelled);
        if (queued >= limit)
            break;
        const auto& ids = candidate.contains("ids") && candidate.at("ids").is_object()
                              ? candidate.at("ids")
                              : Json::object();
        const auto doi = text(ids, {"doi"});
        const auto ax = text(ids, {"arxiv"});
        if ((!doi.empty() && findPaper(policy.corpus, doi)) ||
            (!ax.empty() && findPaper(policy.corpus, "arxiv:" + ax))) {
            ++alreadyCached;
            continue;
        }
        enqueueMirrorRetry(policy.corpus, candidate, "seed_refs");
        ++queued;
    }

    return Json{
        {"seed", std::string(id)},
        {"candidates_found", candidates.size()},
        {"already_cached", alreadyCached},
        {"queued", queued},
    };
} catch (const Json::exception&) {
    return std::unexpected(kInvalidCorpus);
}

Outcome<Json> enrichCorpus(const LocalPolicy& policy, std::size_t limit, bool dryRun,
                           std::size_t concurrency, std::stop_token stop) try {
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;

    if (offlineMode() || !permitted(Permission::Providers))
        return std::unexpected(Failure{
            "provider_disabled",
            "External providers are disabled. Enable providers and disable offline_mode to enrich "
            "stored metadata."});

    std::error_code existsEc;
    if (!fs::exists(policy.corpus / "corpus.json", existsEc) || existsEc)
        return Json{{"inspected", 0}, {"enriched", 0}, {"unchanged", 0},
                    {"failed", 0},    {"dry_run", dryRun}};

    auto catalog = loadCatalog(policy.corpus);
    if (!catalog)
        return std::unexpected(catalog.error());

    struct Candidate {
        std::string id;
        std::string hash;
        std::string curTitle;
        bool needAuthors = false;
        bool needYear = false;
        bool needVenue = false;
        bool needDoi = false;
        bool hasFile = false;
        std::string lookupDoi;
        Outcome<Json> resolved = std::unexpected(Failure{"unavailable", ""});
    };

    std::vector<Candidate> candidates;
    candidates.reserve(std::min<std::size_t>(limit, (*catalog)->size()));
    for (const auto& row : **catalog) {
        if (stop.stop_requested())
            return std::unexpected(kCancelled);
        if (candidates.size() >= limit)
            break;
        const auto& paper = row.at("paper");
        const auto& meta = paper.at("metadata");
        const auto curTitle = text(meta, {"title"});
        const auto curAuthors = names(meta);
        const bool hasYear = meta.contains("year") && !meta.at("year").is_null();
        const bool hasVenue = !text(meta, {"venue"}).empty();
        const bool needsEnrich = curAuthors.empty() || !hasYear || !hasVenue ||
                                 curTitle.starts_with("Recovered paper ");
        if (!needsEnrich)
            continue;

        auto lookupDoi = normalizedDoi(text(meta, {"doi"}));
        const auto ax = arxivId(text(meta, {"arxiv_id"}));
        if (lookupDoi.empty() && !ax.empty())
            lookupDoi = normalizedDoi("10.48550/arXiv." + ax);
        if (lookupDoi.empty())
            continue;

        Candidate c;
        c.id = meta.at("id").get<std::string>();
        c.hasFile = paper.contains("file") && paper.at("file").is_object();
        c.hash = c.hasFile ? paper.at("file").value("hash", "") : std::string{};
        c.curTitle = curTitle;
        c.needAuthors = curAuthors.empty();
        c.needYear = !hasYear;
        c.needVenue = !hasVenue;
        c.needDoi = text(meta, {"doi"}).empty();
        c.lookupDoi = std::move(lookupDoi);
        candidates.push_back(std::move(c));
    }

    // Fetch Crossref records concurrently with bounded polite concurrency; keep corpus writes
    // strictly single-writer on the main thread below.
    const std::size_t maxWorkers = std::clamp<std::size_t>(concurrency, 1, 8);
    const std::size_t workerCount = std::min<std::size_t>(candidates.size(), maxWorkers);
    std::atomic<std::size_t> cursor{0};
    auto worker = [&] {
        try {
            while (!stop.stop_requested()) {
                const auto idx = cursor.fetch_add(1, std::memory_order_relaxed);
                if (idx >= candidates.size())
                    break;
                candidates[idx].resolved =
                    resolveDoi(candidates[idx].lookupDoi, {stop, Clock::now() + 15s});
            }
        } catch (...) {
        }
    };
    if (workerCount <= 1) {
        worker();
    } else {
        std::vector<std::jthread> pool;
        pool.reserve(workerCount);
        for (std::size_t i = 0; i < workerCount; ++i)
            pool.emplace_back(worker);
    }

    if (stop.stop_requested())
        return std::unexpected(kCancelled);

    const std::size_t inspected = candidates.size();
    std::size_t enriched = 0;
    std::size_t unchanged = 0;
    std::size_t failed = 0;

    for (const auto& c : candidates) {
        if (stop.stop_requested())
            return std::unexpected(kCancelled);
        if (!c.resolved || !c.resolved->is_object() || text(*c.resolved, {"source"}) == "paperseed") {
            ++failed;
            continue;
        }
        const auto& rec = *c.resolved;
        nlohmann::ordered_json patch = nlohmann::ordered_json::object();
        if (const auto t = text(rec, {"title"});
            !t.empty() && (c.curTitle.empty() || c.curTitle.starts_with("Recovered paper ")))
            patch["title"] = t;
        if (c.needAuthors && rec.contains("authors") && rec.at("authors").is_array() &&
            !rec.at("authors").empty())
            patch["authors"] = nlohmann::ordered_json::parse(rec.at("authors").dump());
        if (c.needYear) {
            if (rec.contains("year") && rec.at("year").is_number_integer()) {
                patch["year"] = rec.at("year").get<int>();
            } else {
                const auto yStr = text(rec, {"year", "published"});
                int y = 0;
                if (yStr.size() >= 4 &&
                    std::from_chars(yStr.data(), yStr.data() + 4, y).ec == std::errc{} &&
                    y >= 1000 && y <= 2999)
                    patch["year"] = y;
            }
        }
        if (c.needVenue) {
            if (const auto v = text(rec, {"venue", "container_title"}); !v.empty())
                patch["venue"] = v;
        }
        if (c.needDoi)
            patch["doi"] = c.lookupDoi;

        if (patch.empty()) {
            ++unchanged;
            continue;
        }
        if (dryRun) {
            ++enriched;
            continue;
        }
        if (!c.hasFile) {
            ++failed;
            continue;
        }
        auto pdfBytes = loadPdf(policy.corpus, c.id, c.hash);
        if (!pdfBytes) {
            ++failed;
            continue;
        }
        ImportRequest req{};
        req.bytes = std::move(*pdfBytes);
        req.name = "paper.pdf";
        req.metadata = std::move(patch);
        req.fulltext = false;
        req.stop = stop;
        req.deadline = Clock::now() + 20s;
        if (auto saved = importPaper(policy.corpus, req); saved)
            ++enriched;
        else
            ++failed;
    }

    return Json{
        {"inspected", inspected},
        {"enriched", enriched},
        {"unchanged", unchanged},
        {"failed", failed},
        {"dry_run", dryRun},
    };
} catch (const Json::exception&) {
    return std::unexpected(kInvalidCorpus);
}

Outcome<Json> corpusStats(const fs::path& root) try {
    std::vector<CachedPaper> papers;
    std::size_t damaged = 0;
    std::error_code existsEc;
    if (fs::exists(root / "corpus.json", existsEc) && !existsEc) {
        auto loaded = cachedPapers(root, {}, false, &damaged);
        if (!loaded)
            return std::unexpected(loaded.error());
        papers = std::move(*loaded);
    }

    std::size_t withPdf = 0, withFullText = 0, withYams = 0;
    std::size_t withDoi = 0, withArxiv = 0, withAuthors = 0, withVenue = 0, withYear = 0;
    std::size_t incompleteMetadata = 0;
    std::map<std::string, std::size_t> yearCounts;
    std::unordered_map<std::string, std::size_t> venueCounts;

    for (const auto& p : papers) {
        if (p.pdf)
            ++withPdf;
        if (p.fullText)
            ++withFullText;
        if (p.yams)
            ++withYams;
        if (!p.doi.empty())
            ++withDoi;
        if (!p.arxivId.empty())
            ++withArxiv;
        if (!p.authors.empty())
            ++withAuthors;
        if (!p.venue.empty()) {
            ++withVenue;
            ++venueCounts[p.venue];
        }
        bool hasValidYear = false;
        if (p.year.size() >= 4) {
            int y = 0;
            if (std::from_chars(p.year.data(), p.year.data() + 4, y).ec == std::errc{} &&
                y >= 1000 && y <= 2999) {
                ++withYear;
                ++yearCounts[p.year.substr(0, 4)];
                hasValidYear = true;
            }
        }
        if (p.authors.empty() || !hasValidYear || p.venue.empty() ||
            p.title.starts_with("Recovered paper "))
            ++incompleteMetadata;
    }

    std::vector<std::pair<std::string, std::size_t>> venues(venueCounts.begin(), venueCounts.end());
    std::ranges::sort(venues, [](const auto& a, const auto& b) {
        return a.second != b.second ? a.second > b.second : a.first < b.first;
    });
    if (venues.size() > 10)
        venues.resize(10);
    Json topVenues = Json::array();
    for (const auto& [name, count] : venues)
        topVenues.push_back({{"venue", name}, {"count", count}});

    Json yearsJson = Json::object();
    for (const auto& [yr, count] : yearCounts)
        yearsJson[yr] = count;

    auto fileBytes = [](const fs::path& p) -> std::uint64_t {
        std::error_code ec;
        const auto st = fs::symlink_status(p, ec);
        if (ec || !fs::is_regular_file(st))
            return 0;
        const auto sz = fs::file_size(p, ec);
        return ec ? 0 : sz;
    };
    auto dirBytes = [](const fs::path& dir) -> std::uint64_t {
        std::error_code ec;
        if (!fs::is_directory(fs::symlink_status(dir, ec)) || ec)
            return 0;
        std::uint64_t total = 0;
        fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
        for (const auto end = fs::recursive_directory_iterator{}; !ec && it != end;
             it.increment(ec)) {
            std::error_code stEc;
            const auto st = it->symlink_status(stEc);
            if (!stEc && fs::is_regular_file(st)) {
                const auto sz = it->file_size(stEc);
                if (!stEc)
                    total += sz;
            }
        }
        return total;
    };

    const auto corpusBytes = fileBytes(root / "corpus.json");
    const auto ftsBytes = fileBytes(root / "paperbridge-fts.sqlite3");
    const auto filesBytes = dirBytes(root / "files");
    const auto textBytes = dirBytes(root / "text");

    Json out = {
        {"papers", papers.size()},
        {"with_pdf", withPdf},
        {"with_full_text", withFullText},
        {"with_yams", withYams},
        {"with_doi", withDoi},
        {"with_arxiv", withArxiv},
        {"with_authors", withAuthors},
        {"with_venue", withVenue},
        {"with_year", withYear},
        {"incomplete_metadata", incompleteMetadata},
        {"years", std::move(yearsJson)},
        {"top_venues", std::move(topVenues)},
        {"storage_bytes",
         {{"corpus_json", corpusBytes},
          {"fts_index", ftsBytes},
          {"files", filesBytes},
          {"text", textBytes},
          {"total", corpusBytes + ftsBytes + filesBytes + textBytes}}},
    };
    if (damaged > 0)
        out["damaged_records"] = damaged;
    return out;
} catch (const Json::exception&) {
    return std::unexpected(kInvalidCorpus);
}
} // namespace paperbridge
