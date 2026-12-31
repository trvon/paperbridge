#include <nlohmann/json.hpp>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <tuple>
#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/document.hpp>
#include <paperbridge/app/import.hpp>
#include <paperbridge/app/pdf.hpp>
#include <paperbridge/app/platform.hpp>
#include <paperbridge/app/records.hpp>
#include <paperbridge/app/research.hpp>
#include <paperbridge/app/settings.hpp>
#include <paperbridge/app/vox.hpp>
#include <paperbridge/app/yams.hpp>

namespace paperbridge {
using Json = nlohmann::json;
namespace fs = std::filesystem;
namespace {
Failure explain(OpenError error) {
    switch (error) {
        case OpenError::InvalidId:
            return {"invalid_input",
                    "Supply one Paperseed ID or a supported hit_id. See papers open --help."};
        case OpenError::InvalidBudget:
            return {"invalid_input", "Use --max-chars between 1 and 32000."};
        case OpenError::SourceUnavailable:
            return {"source_unavailable", "This build opens local Paperseed hits only."};
        case OpenError::ViewUnavailable:
            return {"view_unavailable", "No cached text. Try --want metadata."};
        case OpenError::InvalidOffset:
            return {"invalid_input", "offset must be on a UTF-8 character boundary; use "
                                     "next_offset from the previous page."};
        case OpenError::Cancelled:
            return kCancelled;
        case OpenError::InvalidText:
            return {"invalid_text", "Cached text is not valid UTF-8. Reimport the document."};
    }
    std::unreachable();
}

Outcome<void> addMetadata(Json& result, const Json& entry, const OpenPlan& plan, bool hasText,
                          std::stop_token stop) {
    const auto& paper = entry.at("paper");
    const auto& source = paper.at("metadata");
    Json metadata = {{"paper_id", plan.id},
                     {"has_full_text", hasText},
                     {"title", source.at("title")},
                     {"authors", source.value("authors", Json::array())},
                     {"yams_hash", entry.value("yams_hash", Json(nullptr))}};
    for (auto field : {"abstract_note", "arxiv_id", "doi", "source_url", "venue", "year"})
        metadata[field] = source.value(field, Json(nullptr));
    const Json emptyFile = Json::object();
    const auto& file = paper.contains("file") ? paper.at("file") : emptyFile;
    metadata["mime"] = file.value("mime", Json(nullptr));
    // A stored path is descriptive only. loadText derives its own path from the hash.
    metadata["stored_path"] = file.value("path", Json(nullptr));
    auto& year = metadata.at("year");
    if (year.is_number_integer())
        year = year.dump();
    if (!metadata.at("authors").is_array() || !metadata.at("title").is_string())
        return std::unexpected(kInvalidCorpus);

    Json omitted = Json::array();
    std::size_t total = 0, returned = 0;
    auto clip = [&](Json& value, const std::string& path) -> Outcome<void> {
        if (!value.is_string())
            return std::unexpected(kInvalidCorpus);
        auto budget = plan;
        budget.offset = 0;
        budget.maxChars = std::max<std::size_t>(1, plan.maxChars - returned);
        auto part = readPage(value.get_ref<const std::string&>(), budget, stop);
        if (!part)
            return std::unexpected(explain(part.error()));
        const auto used = std::min(plan.maxChars - returned, part->totalChars);
        total += part->totalChars;
        returned += used;
        if (used < part->totalChars) {
            omitted.push_back(path);
            value = used ? std::move(part->content) : "";
        }
        return {};
    };
    // Metadata spends its own scalar budget in lexical field order, excluding IDs.
    for (auto& [key, value] : metadata.items()) {
        if (value.is_null() || key == "has_full_text")
            continue;
        if (key == "authors") {
            std::size_t i = 0;
            for (auto& author : value) {
                if (auto ok = clip(author, "metadata.authors[" + std::to_string(i++) + "]"); !ok)
                    return ok;
            }
        } else if (key == "paper_id" || key == "doi" || key == "arxiv_id" || key == "yams_hash") {
            if (!value.is_string())
                return std::unexpected(kInvalidCorpus);
        } else if (auto ok = clip(value, "metadata." + key); !ok)
            return ok;
    }
    result["metadata"] = std::move(metadata);
    result["metadata_status"] = "retrieved";
    result["metadata_page"] = {
        {"total_chars", total},
        {"returned_chars", returned},
        {"truncated", returned < total},
        {"omitted_fields", std::move(omitted)},
        {"recovery", "Increase max_chars (up to 32000) or use resolved identifiers for a targeted "
                     "metadata lookup. Identity fields are outside the content character budget."}};
    return {};
}

Outcome<Json> openCached(const fs::path& root, OpenPlan plan, const OpenRequest& request,
                         const Json& catalog) {
    const auto& stop = request.stop;
    const Json* match = nullptr;
    for (const auto& entry : catalog) {
        if (stop.stop_requested())
            return std::unexpected(kCancelled);
        if (entry.at("paper").at("metadata").at("id") == plan.id) {
            if (match) {
                return std::unexpected(kInvalidCorpus);
            }
            match = &entry;
        }
    }
    if (!match) {
        return std::unexpected(
            Failure{"not_found", "No matching paper. Check the ID and --corpus."});
    }
    Json result = {{"resolved", {{"paper_id", plan.id}}}};
    if (!request.hitId.empty()) {
        result["resolved"]["hit_id"] = "paperseed:" + plan.id;
    }
    const auto& paper = match->at("paper");
    const bool hasText =
        match->contains("full_text_path") && match->at("full_text_path").is_string();
    if (plan.view == View::Metadata || request.includeMetadata) {
        if (auto ok = addMetadata(result, *match, plan, hasText, stop); !ok)
            return std::unexpected(ok.error());
        if (plan.view == View::Metadata)
            return result;
    }
    const bool pdf =
        paper.contains("file") && paper.at("file").value("mime", "") == "application/pdf";
    if (!hasText && !pdf) {
        if (!request.completeStructure)
            return std::unexpected(explain(OpenError::ViewUnavailable));
        const auto& data = paper.at("metadata");
        result["content_provenance"] = {{"origin", "paperseed_metadata"},
                                        {"retrieval", "paperseed_cache"}};
        auto doi = data.find("doi");
        return withTextPage(
            std::move(result), {}, plan, request, data.at("title").get_ref<const std::string&>(),
            doi != data.end() && doi->is_string() ? doi->get_ref<const std::string&>() : "", &data);
    }
    const auto& hash = paper.at("file").at("hash").get_ref<const std::string&>();
    Outcome<std::string> text = std::unexpected(explain(OpenError::ViewUnavailable));
    if (hasText)
        text = loadText(root, plan.id, hash);
    bool extracted = false;
    if (pdf && (!hasText || (text && text->empty()) ||
                (!text && std::string_view(text.error().code) == "not_found"))) {
        if (stop.stop_requested())
            return std::unexpected(kCancelled);
        if (std::chrono::steady_clock::now() >= request.deadline)
            return std::unexpected(kTimeout);
        auto bytes = loadPdf(root, plan.id, hash);
        if (!bytes)
            return std::unexpected(bytes.error());
        text = extractPdf(*bytes, stop, request.deadline);
        extracted = true;
    }
    if (!text)
        return std::unexpected(text.error());
    result["content_provenance"] = {
        {"origin", extracted ? "direct_pdf_text" : "paperseed_fulltext"},
        {"retrieval", "paperseed_cache"}};
    const auto& metadata = paper.at("metadata");
    const auto doi = metadata.find("doi");
    return withTextPage(std::move(result), *text, plan, request,
                        metadata.at("title").get_ref<const std::string&>(),
                        doi != metadata.end() && doi->is_string()
                            ? std::string_view(doi->get_ref<const std::string&>())
                            : std::string_view{},
                        &metadata);
}

} // namespace

Outcome<Json> withTextPage(Json result, std::string_view text, OpenPlan plan,
                           const OpenRequest& request, std::string_view title, std::string_view doi,
                           const Json* fields) {
    auto stop = request.stop;
    if (request.toc || request.chapter) {
        auto index = chapters(text, stop);
        if (!index)
            return std::unexpected(index.error());
        if (request.toc) {
            if (index->empty()) {
                result["toc_status"] = "failed";
                result["toc_error"] = {
                    {"error", "invalid_input"},
                    {"reason", "No numbered chapters detected. Read fulltext instead."},
                    {"retryable", false},
                    {"try", Json::array({"open_paper with want: [\"fulltext\"]"})},
                    {"recovery", Json::array()}};
            } else {
                Json rows = Json::array();
                for (const auto& chapter : *index)
                    rows.push_back({{"id", "ch-" + std::to_string(chapter.number)},
                                    {"number", chapter.number},
                                    {"title", chapter.title}});
                result["toc_status"] = "retrieved";
                result["toc"] = {{"title", title},
                                 {"total_chapters", rows.size()},
                                 {"chapters", std::move(rows)}};
            }
        }
        if (request.chapter) {
            auto item = std::ranges::find(*index, *request.chapter, &Chapter::number);
            if (item == index->end())
                return std::unexpected(
                    Failure{"chapter_not_found",
                            "Chapter not found. Request toc to list available chapters."});
            result["chapter"] = item->number;
            result["resolved"]["chapter"] = item->number;
            result["chapter_title"] = item->title;
            text = text.substr(item->start, item->end - item->start);
        }
    }
    if (request.structure) {
        const auto& origin =
            result.at("content_provenance").at("origin").get_ref<const std::string&>();
        if (auto added = addStructure(result,
                                      {result.at("resolved").value("item_key", plan.id), plan.id,
                                       title, doi, origin, fields},
                                      text, request);
            !added)
            return std::unexpected(added.error());
    }
    if (!request.retainText && !request.chunks) {
        if (!request.structure)
            result.erase("content_provenance");
        return result;
    }
    if (request.clampPastEnd)
        plan.offset = std::min(plan.offset, text.size());
    auto page = readPage(text, plan, stop);
    if (!page) {
        return std::unexpected(explain(page.error()));
    }
    if (request.chunks) {
        auto chunks =
            voxChunks(request.wholeChunks ? text : page->content, request.chunkChars, stop);
        if (!chunks)
            return std::unexpected(chunks.error());
        result["chunks"] = {{"chunk_count", chunks->size()},
                            {"chunks", std::move(*chunks)},
                            {"source", "open:" + plan.id}};
        result["chunks_page"] = {
            {"offset", plan.offset},
            {"next_offset", page->nextOffset ? Json(*page->nextOffset) : Json(nullptr)},
            {"total_chars", page->totalChars},
            {"returned_chars", page->returnedChars},
            {"truncated", plan.offset != 0 || page->nextOffset.has_value()}};
        if (!request.retainText)
            return result;
    }
    auto& body = result["fulltext"];
    body = {{"content", page->content},
            {"indexed_chars", page->returnedChars},
            {"item_key", plan.id},
            {"total_chars", page->totalChars}};
    if (plan.offset != 0) {
        body["offset"] = plan.offset;
    }
    if (page->nextOffset) {
        body["next_offset"] = *page->nextOffset;
    }
    return result;
}

Outcome<Json> openCatalog(const LocalPolicy& policy, const Json& catalog,
                          const OpenRequest& request) {
    auto plan = planOpen(request, LocalPolicy::available);
    if (!plan)
        return std::unexpected(kInvalidCorpus);
    return openCached(policy.corpus, std::move(*plan), request, catalog);
}

Outcome<Json> openLocal(const LocalPolicy& policy, const OpenRequest& request) try {
    auto plan = planOpen(request, LocalPolicy::available);
    if (!plan)
        return std::unexpected(explain(plan.error()));
    if (auto row = readCachedCatalogRow(policy.corpus, plan->id)) {
        if (row->status == CatalogRowStatus::Found) {
            auto parsed = Json::parse(row->rowJson, nullptr, false);
            if (!parsed.is_discarded() && parsed.is_object()) {
                Json single = Json::array();
                single.push_back(std::move(parsed));
                return openCached(policy.corpus, std::move(*plan), request, single);
            }
        } else if (row->status == CatalogRowStatus::NotFound) {
            return openCached(policy.corpus, std::move(*plan), request, Json::array());
        }
    }
    auto catalog = loadCatalog(policy.corpus);
    if (!catalog)
        return std::unexpected(catalog.error());
    return openCached(policy.corpus, std::move(*plan), request, **catalog);
} catch (const Json::exception&) {
    return std::unexpected(kInvalidCorpus);
} catch (const fs::filesystem_error&) {
    return std::unexpected(kInvalidCorpus);
}

Outcome<Json> openSnapshot(const OpenRequest& request) {
    if (request.view != View::Metadata || request.offset || !request.paperId.empty())
        return std::unexpected(
            Failure{"view_unavailable", "Grimmory snapshots support metadata only."});
    auto policy = resolveGrimmoryPolicy();
    if (!policy)
        return std::unexpected(Failure{"invalid_config", policy.error()});
    auto book = openGrimmory(*policy, std::string(request.hitId));
    if (!book)
        return std::unexpected(book.error());
    return Json{{"resolved", {{"hit_id", book->hitId}}},
                {"metadata", {{"title", book->title}, {"authors", book->authors}}},
                {"metadata_status", "retrieved"},
                {"content_provenance", {{"origin", "grimmory_snapshot"}}}};
}

namespace {
// Two writes in one tick of the file system's clock look the same, so a fresh file is read again.
bool settled(const platform::FileStamp& stamp) {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return now - std::max(stamp.modified, stamp.changed) > std::chrono::seconds(2);
}
} // namespace

Outcome<Catalog> loadCatalog(const fs::path& root, std::size_t* damaged) {
    static std::mutex mutex;
    static struct {
        fs::path file;
        platform::FileStamp stamp;
        Catalog rows;
        std::size_t damaged = 0;
    } last;
    const auto file = root / "corpus.json";
    const std::scoped_lock lock(mutex);
    const auto stamp = platform::fileStamp(file);
    if (!last.rows || !stamp || last.file != file || last.stamp != *stamp) {
        last.rows.reset();
        auto manifest = loadFile(file);
        if (!manifest)
            return std::unexpected(manifest.error());
        auto catalog = Json::parse(*manifest, nullptr, false);
        if (!catalog.contains("papers") || !catalog.at("papers").is_array())
            return std::unexpected(kInvalidCorpus);
        auto& rows = catalog.at("papers").get_ref<Json::array_t&>();
        const auto left = std::erase_if(rows, [](const Json& row) { return !usableRecord(row); });
        auto loaded = std::make_shared<const Json>(std::move(catalog.at("papers")));
        if (damaged)
            *damaged = left;
        if (stamp && settled(*stamp) && platform::fileStamp(file) == stamp)
            last = {file, *stamp, loaded, left};
        return loaded;
    }
    if (damaged)
        *damaged = last.damaged;
    return last.rows;
}

namespace {
// Stored abstracts can hold markup and the line breaks of their source.
std::string plainAbstract(std::string_view text) {
    std::string result;
    bool gap = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto next = i + 1 < text.size() ? text[i + 1] : ' ';
        const bool tag = text[i] == '<' && (next == '/' || (next >= 'a' && next <= 'z') ||
                                            (next >= 'A' && next <= 'Z'));
        if (const auto end = text.find('>', i); tag && end != text.npos) {
            i = end;
            gap = true;
        } else if (static_cast<unsigned char>(text[i]) <= ' ')
            gap = true;
        else {
            if (gap && !result.empty())
                result += ' ';
            gap = false;
            result += text[i];
        }
    }
    return result;
}
} // namespace

Outcome<std::vector<CachedPaper>> cachedPapers(const fs::path& root, std::stop_token stop,
                                               bool abstracts, std::size_t* damagedOut) {
    std::vector<CachedPaper> papers;
    if (!fs::exists(root / "corpus.json")) {
        if (damagedOut)
            *damagedOut = 0;
        return papers;
    }
    if (auto cached = readCachedCatalogPapers(
            root, stop, abstracts, 0, std::numeric_limits<std::size_t>::max(), nullptr, damagedOut);
        cached) {
        return std::move(*cached);
    }
    const auto readStamp = platform::fileStamp(root / "corpus.json");
    std::size_t damaged = 0;
    const auto loaded = loadCatalog(root, &damaged);
    if (!loaded) {
        return std::unexpected(loaded.error());
    }
    if (damagedOut)
        *damagedOut = damaged;
    const auto& catalog = *loaded;
    papers.reserve(catalog->size());
    std::vector<std::string> summaries;
    summaries.reserve(catalog->size());
    std::vector<std::string> rawRows;
    rawRows.reserve(catalog->size());
    std::vector<CatalogNormIds> normIds;
    normIds.reserve(catalog->size());
    for (const auto& entry : *catalog) {
        if (stop.stop_requested())
            return std::unexpected(kCancelled);
        const auto& paper = entry.at("paper");
        const auto& metadata = paper.at("metadata");
        const auto doi = metadata.find("doi");
        papers.push_back(
            {metadata.at("id").get<std::string>(), metadata.at("title").get<std::string>(),
             doi != metadata.end() && !doi->is_null() ? doi->get<std::string>() : "",
             entry.contains("full_text_path") && entry.at("full_text_path").is_string(),
             paper.contains("file") && paper.at("file").value("mime", "") == "application/pdf",
             paper.contains("file") ? paper.at("file").value("hash", "") : ""});
        // Optional fields come from an external writer. Ignore unexpected shapes.
        auto& row = papers.back();
        row.yams = entry.contains("yams_hash") && entry.at("yams_hash").is_string();
        if (const auto names = metadata.find("authors");
            names != metadata.end() && names->is_array())
            for (const auto& author : *names)
                if (author.is_string() && !author.get_ref<const std::string&>().empty())
                    row.authors.push_back(author.get<std::string>());
        for (auto [field, target] : {std::pair{"year", &row.year},
                                     {"venue", &row.venue},
                                     {"source_url", &row.url},
                                     {"abstract_note", &row.abstractText},
                                     {"arxiv_id", &row.arxivId},
                                     {"isbn", &row.isbn}}) {
            const auto value = metadata.find(field);
            if (value == metadata.end())
                continue;
            if (value->is_string())
                *target = value->get<std::string>();
            else if (value->is_number_integer())
                *target = value->dump();
        }
        summaries.push_back(
            paperSummary(root, entry).dump(-1, ' ', false, Json::error_handler_t::replace));
        rawRows.push_back(entry.dump(-1, ' ', false, Json::error_handler_t::replace));
        normIds.push_back({row.doi.empty() ? std::string{} : normalizedDoi(row.doi),
                           row.arxivId.empty() ? std::string{} : arxivId(row.arxivId),
                           row.isbn.empty() ? std::string{} : canonicalIsbn(row.isbn)});
    }
    if (readStamp && settled(*readStamp))
        syncCatalogCache(root, *readStamp, papers, damaged, summaries, rawRows, normIds);
    if (!abstracts) {
        for (auto& row : papers)
            row.abstractText.clear();
    }
    return papers;
}

Json cacheSummary(const CachedPaper& paper) {
    return {{"paper_id", paper.id},
            {"cached", true},
            {"has_full_text", paper.fullText},
            {"yams_indexed", paper.yams}};
}

bool web(std::string_view url) {
    return url.starts_with("https://") || url.starts_with("http://");
}

Json searchResponse(const SearchRequest& request, const SearchPage& page, SearchDetail detail) {
    Json hits = Json::array();
    for (const auto& hit : page.hits) {
        const auto& paper = hit.paper;
        Json ids = {{"paper_id", paper.id}};
        if (!paper.doi.empty()) {
            ids["doi"] = paper.doi;
        }
        if (!paper.arxivId.empty()) {
            ids["arxiv"] = paper.arxivId;
        }
        if (!paper.isbn.empty()) {
            ids["isbn"] = paper.isbn;
        }
        // Public match confidence is distinct from the local ordering score.
        double confidence = hit.score;
        if (hit.kind == "tokens")
            confidence = 0.5;
        else if (hit.kind == "phrase")
            confidence = 0.8F;
        else if (hit.kind == "exact_title")
            confidence = 0.95F;
        Json row = {
            {"hit_id", "paperseed:" + paper.id},
            {"source", "paperseed"},
            {"title", paper.title},
            {"ids", std::move(ids)},
            {"match", matchInfo(hit.kind, confidence)},
            {"access", {{"cached", true}, {"full_text", paper.fullText}, {"pdf", paper.pdf}}},
            {"next", {"open_paper"}}};
        if (!paper.authors.empty())
            row["authors"] = paper.authors;
        if (!paper.year.empty())
            row["year"] = paper.year;
        if (!paper.venue.empty())
            row["venue"] = paper.venue;
        if (request.snippets && !paper.bodySnippet.empty())
            row["snippet"] = paper.bodySnippet;
        if (detail.full) {
            row["cache"] = cacheSummary(paper);
            if (!paper.doi.empty())
                row["doi"] = paper.doi;
            if (!paper.arxivId.empty())
                row["arxiv_id"] = paper.arxivId;
            if (!paper.isbn.empty())
                row["isbn"] = paper.isbn;
            if (web(paper.url))
                row["url"] = paper.url;
            if (auto text = plainAbstract(paper.abstractText); !text.empty()) {
                cutAbstract(text, detail);
                row["abstract"] = std::move(text);
            }
        }
        hits.push_back(std::move(row));
    }
    const bool more = request.offset < page.total && hits.size() < page.total - request.offset;
    Json response = {
        {"query", request.query},           {"total_count", page.total},
        {"count_kind", "candidate_window"}, {"offset", request.offset},
        {"limit", request.limit},           {"has_more", more},
        {"hits", std::move(hits)},          {"diagnostics", {{"sources_ok", {"paperseed"}}}}};
    if (more) {
        response["next_offset"] = request.offset + page.hits.size();
    }
    return response;
}

Json matchInfo(std::string_view kind, double score) {
    if (kind == "fulltext")
        return {{"kind", "weak"}, {"score", 0.2F}};
    if (kind.starts_with("exact_") && kind != "exact_title")
        kind = "exact_id";
    return {{"kind", kind}, {"score", score}};
}

void noteSource(Json& page, const char* list, std::string_view source, std::string_view reason) {
    page["diagnostics"][list].push_back({{"source", source}, {"reason", reason}});
}

Outcome<void> annotateCached(const LocalPolicy& policy, Json& page, const SearchRequest& request,
                             SearchDetail detail) try {
    auto papers = cachedPapers(policy.corpus, request.stop);
    if (!papers) {
        if (request.stop.stop_requested())
            return std::unexpected(kCancelled);
        noteSource(page, "sources_failed", "paperseed", papers.error().code);
        return {};
    }
    std::map<std::string, const CachedPaper*> held;
    for (const auto& paper : *papers) {
        if (auto doi = normalizedDoi(paper.doi); !doi.empty())
            held.try_emplace("doi:" + doi, &paper);
        if (auto arxiv = arxivId(paper.arxivId); !arxiv.empty())
            held.try_emplace("arxiv:" + arxiv, &paper);
        if (auto isbn = canonicalIsbn(paper.isbn); !isbn.empty())
            held.try_emplace("isbn:" + isbn, &paper);
    }
    constexpr std::string_view preprint = "10.48550/arxiv.";
    for (auto& hit : page.at("hits")) {
        const auto& ids = hit.at("ids");
        const CachedPaper* matched = nullptr;
        if (const auto rawDoi = ids.value("doi", std::string{}); !rawDoi.empty()) {
            if (const auto doi = normalizedDoi(rawDoi); !doi.empty()) {
                if (const auto it = held.find("doi:" + doi); it != held.end())
                    matched = it->second;
                else if (doi.starts_with(preprint)) {
                    if (const auto ax = arxivId(std::string_view(doi).substr(preprint.size()));
                        !ax.empty())
                        if (const auto axIt = held.find("arxiv:" + ax); axIt != held.end())
                            matched = axIt->second;
                }
            }
        }
        if (!matched) {
            if (const auto rawArxiv = ids.value("arxiv", std::string{}); !rawArxiv.empty())
                if (const auto ax = arxivId(rawArxiv); !ax.empty())
                    if (const auto it = held.find("arxiv:" + ax); it != held.end())
                        matched = it->second;
        }
        if (!matched) {
            if (const auto rawIsbn = ids.value("isbn", std::string{}); !rawIsbn.empty())
                if (const auto isbn = canonicalIsbn(rawIsbn); !isbn.empty())
                    if (const auto it = held.find("isbn:" + isbn); it != held.end())
                        matched = it->second;
        }
        if (!matched)
            continue;
        const auto& paper = *matched;
        hit["ids"]["paper_id"] = paper.id;
        hit["access"]["cached"] = true;
        hit["access"]["full_text"] = paper.fullText;
        if (std::ranges::find(hit["next"], "open_paper") == hit["next"].end())
            hit["next"].insert(hit["next"].begin(), "open_paper");
        if (detail.full)
            hit["cache"] = cacheSummary(paper);
    }
    return {};
} catch (const Json::exception&) {
    return std::unexpected(kInvalidCorpus);
} catch (const fs::filesystem_error&) {
    return std::unexpected(kInvalidCorpus);
}

void finishPage(Json& page, SearchDetail detail) {
    if (detail.full) {
        page["detail"] = "full";
        return;
    }
    // Lengths count Unicode scalars and include the ellipsis.
    auto shorten = [](Json& value, std::size_t limit) {
        auto& text = value.get_ref<std::string&>();
        std::size_t count = 0, cut = 0;
        for (std::size_t i = 0; i < text.size(); ++i) {
            if ((static_cast<unsigned char>(text[i]) & 0xc0) == 0x80)
                continue;
            if (++count == limit)
                cut = i;
        }
        if (count <= limit)
            return false;
        text.resize(cut);
        text += "\u2026";
        return true;
    };
    for (auto& hit : page.at("hits")) {
        hit.erase("oa_pdf_url");
        const bool title = shorten(hit.at("title"), 240);
        bool authors = false;
        if (hit.contains("authors")) {
            auto& names = hit.at("authors").get_ref<Json::array_t&>();
            if (names.size() > 3) {
                names.resize(3);
                authors = true;
            }
            for (auto& name : names)
                authors |= shorten(name, 80);
        }
        if (hit.contains("venue"))
            shorten(hit.at("venue"), 120);
        if (title || authors)
            hit["truncation"] = {{"title", title}, {"authors", authors}};
    }
}

namespace {
// Query YAMS semantic search and return paperseed_id -> 1-based rank map (empty if disabled or
// unavailable). Designed to run concurrently with SQLite catalog/FTS5 reads.
std::unordered_map<std::string, std::size_t> fetchYamsRanks(SearchRequest request) {
    std::unordered_map<std::string, std::size_t> yamsRankById;
    if (request.query.empty() || std::getenv("PAPERBRIDGE_PROVIDER_FIXTURE_PORT") != nullptr)
        return yamsRankById;
    const auto* setting = findSetting("paperseed_yams_enabled");
    if (!setting)
        return yamsRankById;
    const auto enabled = readSetting(*setting);
    if (!enabled || !enabled->value || *enabled->value != "true" || !Yams::installed())
        return yamsRankById;
    const auto now = std::chrono::steady_clock::now();
    if (request.stop.stop_requested() || now >= request.deadline)
        return yamsRankById;
    const Yams yams{request.stop, std::min(request.deadline, now + std::chrono::seconds(2))};
    auto out = yams({"search", "--limit", "20", "--json", "--", request.query});
    if (!out)
        return yamsRankById;
    const auto parsed = Json::parse(*out, nullptr, false);
    if (parsed.is_discarded())
        return yamsRankById;
    const Json* list = nullptr;
    if (parsed.is_array())
        list = &parsed;
    else if (parsed.is_object() && parsed.contains("results") && parsed.at("results").is_array())
        list = &parsed.at("results");
    else if (parsed.is_object() && parsed.contains("hits") && parsed.at("hits").is_array())
        list = &parsed.at("hits");
    if (!list || list->empty())
        return yamsRankById;

    std::size_t rank = 0;
    for (const auto& item : *list) {
        if (!item.is_object())
            continue;
        std::string paperId;
        if (const auto m = item.find("metadata"); m != item.end() && m->is_object()) {
            if (const auto pid = m->find("paperseed_id"); pid != m->end() && pid->is_string())
                paperId = pid->get<std::string>();
        }
        if (paperId.empty()) {
            if (const auto pid = item.find("paperseed_id"); pid != item.end() && pid->is_string())
                paperId = pid->get<std::string>();
        }
        if (paperId.empty()) {
            if (const auto p = item.find("path"); p != item.end() && p->is_string()) {
                const auto stem = fs::path(p->get<std::string>()).stem().string();
                if (stem.size() == 64 &&
                    stem.find_first_not_of("0123456789abcdef") == std::string::npos)
                    paperId = stem.substr(0, 12);
            }
        }
        if (paperId.size() >= 12) {
            ++rank;
            yamsRankById.try_emplace(paperId.substr(0, 12), rank);
        }
    }
    return yamsRankById;
}

// Hybrid FTS5 + YAMS semantic Reciprocal Rank Fusion (RRF) for local/offline search.
void applyYamsHybridRrf(const std::unordered_map<std::string, std::size_t>& yamsRankById,
                        std::vector<CachedPaper>& papers) {
    if (papers.empty() || yamsRankById.empty())
        return;

    // Collect FTS5 rank order for RRF fusion.
    std::vector<std::size_t> ftsIdx;
    for (std::size_t i = 0; i < papers.size(); ++i)
        if (papers[i].bodyMatch)
            ftsIdx.push_back(i);
    std::ranges::sort(ftsIdx, [&](std::size_t a, std::size_t b) {
        return papers[a].bodyScore > papers[b].bodyScore;
    });
    std::unordered_map<std::size_t, std::size_t> ftsRank;
    for (std::size_t i = 0; i < ftsIdx.size(); ++i)
        ftsRank.emplace(ftsIdx[i], i + 1);

    constexpr double kRrfK = 60.0;
    constexpr double kMaxRrf = 2.0 / (kRrfK + 1.0);
    for (std::size_t i = 0; i < papers.size(); ++i) {
        auto& p = papers[i];
        const auto it = yamsRankById.find(p.id);
        if (it == yamsRankById.end())
            continue;
        double rrf = 1.0 / (kRrfK + static_cast<double>(it->second));
        if (const auto fit = ftsRank.find(i); fit != ftsRank.end())
            rrf += 1.0 / (kRrfK + static_cast<double>(fit->second));
        const double fusedScore = 0.001 + 0.779 * std::clamp(rrf / kMaxRrf, 0.0, 1.0);
        p.bodyMatch = true;
        p.bodyScore = std::max(p.bodyScore, fusedScore);
    }
}
} // namespace

// Extract a compact, UTF-8-safe single-line snippet around the first query-term hit in a
// stored paper's full text (O(page.limit) on-demand, works with contentless FTS5 tables).
std::string extractBodySnippet(const fs::path& root, const CachedPaper& paper,
                               std::string_view query) {
    if (!paper.fullText || paper.hash.size() != 64)
        return {};
    auto body = loadText(root, paper.id, paper.hash);
    if (!body || body->empty())
        return {};

    // Collect lowercase ASCII/UTF-8 query tokens (>= 2 bytes) for case-insensitive matching.
    auto toLowerAscii = [](std::string_view s) {
        std::string out(s.size(), '\0');
        for (std::size_t i = 0; i < s.size(); ++i) {
            const auto c = static_cast<unsigned char>(s[i]);
            out[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : s[i];
        }
        return out;
    };
    const auto qFolded = foldedTitleWords(query);
    std::vector<std::string> terms;
    for (std::size_t pos = 0; pos < qFolded.size();) {
        const auto end = qFolded.find(' ', pos);
        const auto len = end == std::string::npos ? qFolded.size() - pos : end - pos;
        if (len >= 2)
            terms.emplace_back(qFolded.data() + pos, len);
        if (end == std::string::npos)
            break;
        pos = end + 1;
    }
    if (terms.empty() && !qFolded.empty())
        terms.push_back(qFolded);
    if (terms.empty())
        return {};

    // Scan at most the first 256 KiB of text to keep snippet extraction sub-millisecond.
    const std::string_view view(body->data(), std::min<std::size_t>(body->size(), 262144));
    const auto lowered = toLowerAscii(view);

    std::size_t bestPos = std::string::npos;
    std::size_t bestLen = 0;
    // Prefer the full phrase if present, otherwise the earliest matching term.
    if (const auto phrasePos = lowered.find(qFolded); phrasePos != std::string::npos) {
        bestPos = phrasePos;
        bestLen = qFolded.size();
    } else {
        for (const auto& term : terms) {
            if (const auto p = lowered.find(term); p != std::string::npos && p < bestPos) {
                bestPos = p;
                bestLen = term.size();
            }
        }
    }
    if (bestPos == std::string::npos)
        return {};

    // Snap slice boundaries to UTF-8 codepoint starts.
    auto snapStart = [&](std::size_t idx) {
        while (idx > 0 && idx < view.size() &&
               (static_cast<unsigned char>(view[idx]) & 0xC0) == 0x80)
            --idx;
        return idx;
    };
    auto snapEnd = [&](std::size_t idx) {
        while (idx < view.size() && (static_cast<unsigned char>(view[idx]) & 0xC0) == 0x80)
            ++idx;
        return idx;
    };

    constexpr std::size_t kContext = 80;
    const std::size_t winStart = snapStart(bestPos > kContext ? bestPos - kContext : 0);
    const std::size_t matchEnd = std::min(view.size(), bestPos + bestLen);
    const std::size_t winEnd = snapEnd(std::min(view.size(), matchEnd + kContext));

    // Sanitize bytes to valid UTF-8 and collapse whitespace so JSON serialization never throws.
    auto appendClean = [](std::string& dst, std::string_view src) {
        bool prevSpace = !dst.empty() && dst.back() == ' ';
        std::size_t i = 0;
        while (i < src.size()) {
            const auto b = static_cast<unsigned char>(src[i]);
            if (b < 0x80) {
                if (b == '\n' || b == '\r' || b == '\t' || b == '\f' || b == ' ') {
                    if (!prevSpace) {
                        dst.push_back(' ');
                        prevSpace = true;
                    }
                } else if (b >= 0x20 && b != 0x7F) {
                    dst.push_back(static_cast<char>(b));
                    prevSpace = false;
                }
                ++i;
            } else {
                std::size_t seqLen = 0;
                if (b >= 0xC2 && b <= 0xDF)
                    seqLen = 2;
                else if (b >= 0xE0 && b <= 0xEF)
                    seqLen = 3;
                else if (b >= 0xF0 && b <= 0xF4)
                    seqLen = 4;
                bool valid = seqLen >= 2 && i + seqLen <= src.size();
                if (valid) {
                    const auto b1 = static_cast<unsigned char>(src[i + 1]);
                    if ((b == 0xE0 && b1 < 0xA0) || (b == 0xED && b1 >= 0xA0) ||
                        (b == 0xF0 && b1 < 0x90) || (b == 0xF4 && b1 >= 0x90))
                        valid = false;
                }
                for (std::size_t k = 1; valid && k < seqLen; ++k)
                    if ((static_cast<unsigned char>(src[i + k]) & 0xC0) != 0x80)
                        valid = false;
                if (valid) {
                    dst.append(src.data() + i, seqLen);
                    prevSpace = false;
                    i += seqLen;
                } else {
                    ++i;
                }
            }
        }
    };

    std::string out;
    out.reserve((winEnd - winStart) + 16);
    if (winStart > 0)
        out += "\xE2\x80\xA6"; // …
    appendClean(out, view.substr(winStart, bestPos - winStart));
    out += "\xC2\xAB"; // «
    appendClean(out, view.substr(bestPos, matchEnd - bestPos));
    out += "\xC2\xBB"; // »
    appendClean(out, view.substr(matchEnd, winEnd - matchEnd));
    if (winEnd < view.size())
        out += "\xE2\x80\xA6"; // …
    return out;
}

Outcome<Json> localSearch(const LocalPolicy& policy, const SearchRequest& request,
                          SearchDetail detail) try {
    if (request.expired())
        return std::unexpected(kTimeout);
    // Overlap YAMS semantic lookup with local SQLite catalog + FTS5 reads, using a local
    // stop_source so early errors/unwinds cancel the subprocess immediately.
    std::stop_source yamsStop;
    std::stop_callback bridgeStop(request.stop, [&yamsStop] { yamsStop.request_stop(); });
    auto yamsReq = request;
    yamsReq.stop = yamsStop.get_token();
    auto yamsFuture = std::async(std::launch::async, fetchYamsRanks, std::move(yamsReq));
    struct StopGuard {
        std::stop_source& src;
        ~StopGuard() { src.request_stop(); }
    } stopGuard{yamsStop};

    auto papers = cachedPapers(policy.corpus, request.stop, detail.full);
    if (request.expired())
        return std::unexpected(kTimeout);
    if (!papers)
        return std::unexpected(papers.error());
    if (auto matched = matchBodies(policy.corpus, request, *papers); !matched)
        return std::unexpected(matched.error());
    applyYamsHybridRrf(yamsFuture.get(), *papers);
    auto page = searchCache(request, std::move(*papers));
    if (!page) {
        if (page.error() == SearchError::Cancelled)
            return std::unexpected(kCancelled);
        if (page.error() == SearchError::Timeout)
            return std::unexpected(kTimeout);
        if (page.error() == SearchError::InvalidCatalog)
            return std::unexpected(kInvalidCorpus);
        return std::unexpected(
            Failure{"invalid_input", "Check the query and page limits. See papers search --help."});
    }
    if (request.snippets) {
        for (auto& hit : page->hits) {
            if (request.stop.stop_requested() || request.expired())
                break;
            if (hit.paper.fullText)
                hit.paper.bodySnippet =
                    extractBodySnippet(policy.corpus, hit.paper, request.query);
        }
    }
    return searchResponse(request, *page, detail);
} catch (const Json::exception&) {
    return std::unexpected(kInvalidCorpus);
} catch (const fs::filesystem_error&) {
    return std::unexpected(kInvalidCorpus);
}

Json catalogHit(const CatalogBook& book, bool saved) {
    Json hit = {{"hit_id", book.hitId},
                {"title", book.title},
                {"authors", book.authors},
                {"source", "grimmory"},
                {"access", {{"full_text", false}, {"cached", saved}}},
                {"next", saved ? Json::array({"open_paper"}) : Json::array()}};
    if (!book.providerId.empty())
        hit["grimmory_book_id"] = book.providerId;
    if (!book.doi.empty())
        hit["ids"]["doi"] = book.doi;
    return hit;
}

namespace {
struct Work {
    Json hit;
    double score = 0;
    bool local = false;
};

using Pool = std::map<std::string, Work>;

// Reconcile identifiers before ranking: a later mirror may link two earlier rows.
class Identities {
    std::map<std::string, std::string> parents;

public:
    std::string root(std::string key) {
        while (parents.contains(key))
            key = parents.at(key);
        return key;
    }
    void observe(const Json& hit) {
        if (!hit.contains("ids"))
            return;
        auto key = root(hit.at("hit_id").get<std::string>());
        for (auto name : {"doi", "arxiv", "pmid", "isbn"}) {
            const auto& ids = hit.at("ids");
            if (!ids.contains(name))
                continue;
            auto other = root(std::string(name) + ":" + ids.at(name).get<std::string>());
            if (key == other)
                continue;
            if (other < key)
                std::swap(key, other);
            parents[other] = key;
        }
    }
};

void contribute(Pool& pool, Json hits, bool local, Identities& aliases) {
    std::set<std::string> ids, keys;
    std::size_t rank = 0;
    for (auto& hit : hits) {
        ++rank;
        const auto id = hit.at("hit_id").get<std::string>();
        const auto key = aliases.root(id);
        if (!ids.insert(id).second || !keys.insert(key).second)
            continue;
        Json origin = {{"source", hit.at("source")},
                       {"hit_id", id},
                       {"rank", rank},
                       {"access", hit.at("access")}};
        if (hit.contains("grimmory_book_id"))
            origin["grimmory_book_id"] = hit.at("grimmory_book_id");
        auto& work = pool[key];
        // Local candidates are visited first so the retained ID opens offline.
        if (work.hit.is_null()) {
            work.hit = std::move(hit);
            work.local = local;
        } else if (hit.at("source") != "grimmory") {
            for (auto field : {"pdf_url", "oa_pdf_url", "url", "abstract", "venue",
                               "citation_count", "authors", "year", "snippet"})
                if (hit.contains(field) && !work.hit.contains(field))
                    work.hit[field] = hit.at(field);
            for (auto& [field, value] : hit.at("ids").items())
                if (!work.hit["ids"].contains(field))
                    work.hit["ids"][field] = value;
            if (hit.at("access").value("pdf", false))
                work.hit["access"]["pdf"] = true;
            if (hit.at("ids").contains("doi") &&
                std::ranges::find(work.hit["next"], "resolve_doi") == work.hit["next"].end())
                work.hit["next"].push_back("resolve_doi");
        }
        work.hit["provenance"].push_back(std::move(origin));
        work.score += 1.0 / (60.0 + rank);
    }
}

} // namespace

Outcome<Json> catalogSearch(const SearchRequest& query, Snapshots snapshots) try {
    auto policy = resolveGrimmoryPolicy();
    if (!policy)
        return std::unexpected(Failure{"invalid_config", policy.error()});
    if (snapshots == Snapshots::Disabled)
        policy->snapshots.clear();
    if (query.expired())
        return std::unexpected(kTimeout);
    auto page = searchGrimmory(*policy, query);
    if (!page)
        return std::unexpected(page.error());
    Json hits = Json::array();
    for (auto& book : page->books)
        hits.push_back(catalogHit(book, !policy->snapshots.empty()));
    const auto next = query.offset + hits.size();
    Json result = {{"query", query.query},      {"hits", std::move(hits)},
                   {"offset", query.offset},    {"limit", query.limit},
                   {"count_kind", "unknown"},   {"total_count", nullptr},
                   {"has_more", page->hasMore}, {"diagnostics", {{"sources_ok", {"grimmory"}}}}};
    if (page->hasMore) {
        result["next_offset"] = next;
    }
    return result;
} catch (const Json::exception&) {
    return std::unexpected(Failure{"invalid_feed", "Invalid Grimmory metadata."});
}

Outcome<Json> federatedSearch(const LocalPolicy& policy, const SearchRequest& request,
                              Snapshots snapshots, Federation selection) {
    if (request.stop.stop_requested())
        return std::unexpected(kCancelled);
    if (request.expired())
        return std::unexpected(kTimeout);
    auto window = request;
    window.limit = request.perSource;
    window.offset = 0;
    const auto validation = searchCache(window, {});
    if (!validation && validation.error() == SearchError::Timeout)
        return std::unexpected(kTimeout);
    if (request.query.size() > 2048 || request.limit == 0 || request.limit > 50 || !validation) {
        return std::unexpected(
            Failure{"invalid_input",
                    "Use a searchable query up to 2048 bytes and 1..200 results per source."});
    }
    std::ranges::sort(selection.external);
    Json ok = Json::array(), failed = Json::array(), skipped = Json::array();
    std::vector<Provider> activeExternal;
    if (!selection.external.empty()) {
        if (auto allowed = checkProviderAccess(selection.external.front()); !allowed) {
            if (!selection.paperseed && !selection.research && !selection.grimmory)
                return std::unexpected(allowed.error());
            for (auto source : selection.external)
                skipped.push_back(
                    {{"source", adapter(source).name}, {"reason", allowed.error().code}});
        } else {
            activeExternal = selection.external;
        }
    }
    std::vector<std::future<Outcome<Json>>> pending;
    for (auto source : activeExternal)
        pending.push_back(std::async(std::launch::async, [&, source] {
            return externalSearch(window, {source}, selection.detail);
        }));
    std::vector<std::pair<Json, bool>> pages;
    Identities aliases;
    auto accept = [&](const char* source, Outcome<Json> page, bool local) {
        if (!page) {
            failed.push_back({{"source", source}, {"reason", page.error().code}});
            return;
        }
        if (page->contains("error")) {
            auto& diagnostics = page->at("diagnostics");
            for (auto field : {"sources_failed", "sources_skipped"}) {
                if (!diagnostics.contains(field))
                    continue;
                auto& dest = std::string_view(field) == "sources_failed" ? failed : skipped;
                for (auto& entry : diagnostics.at(field))
                    dest.push_back(std::move(entry));
            }
            return;
        }
        ok.push_back(source);
        auto& hits = page->at("hits");
        for (const auto& hit : hits)
            aliases.observe(hit);
        pages.emplace_back(std::move(hits), local);
    };
    // Overlap workspaceSearch (research) with localSearch (paperseed) while preserving
    // deterministic accept() order (paperseed first, then research).
    std::future<Outcome<Json>> researchPending;
    if (selection.research && selection.paperseed)
        researchPending =
            std::async(std::launch::async, [window] { return workspaceSearch(window); });
    if (selection.paperseed)
        accept("paperseed", localSearch(policy, window, selection.detail), true);
    if (selection.research)
        accept("research",
               researchPending.valid() ? researchPending.get() : workspaceSearch(window), true);
    if (request.stop.stop_requested())
        return std::unexpected(kCancelled);
    if (selection.grimmory) {
        // Grimmory pages hold at most 50 books.
        auto shelf = window;
        shelf.limit = std::min(shelf.limit, 50uz);
        accept("grimmory", catalogSearch(shelf, snapshots), false);
    }
    for (size_t i = 0; i < pending.size(); ++i)
        accept(adapter(activeExternal[i]).name, pending[i].get(), false);
    if (request.stop.stop_requested())
        return std::unexpected(kCancelled);
    if (ok.empty() && request.expired())
        return std::unexpected(kTimeout);
    Pool pool;
    for (auto& [hits, local] : pages) {
        if (request.stop.stop_requested())
            return std::unexpected(kCancelled);
        contribute(pool, std::move(hits), local, aliases);
    }

    std::vector<Work> ranked;
    for (auto& [key, work] : pool)
        ranked.push_back(std::move(work));
    auto hitYear = [](const Json& h) -> int {
        if (!h.contains("year"))
            return 0;
        const auto& yv = h.at("year");
        if (yv.is_number_integer()) {
            const int y = yv.get<int>();
            return (y >= 1000 && y <= 2999) ? y : 0;
        }
        if (yv.is_string()) {
            const auto& s = yv.get_ref<const std::string&>();
            int y = 0;
            if (s.size() >= 4 && std::from_chars(s.data(), s.data() + 4, y).ec == std::errc{} &&
                y >= 1000 && y <= 2999)
                return y;
        }
        return 0;
    };
    if (request.yearMin > 0 || request.yearMax > 0) {
        std::erase_if(ranked, [&](const Work& work) {
            const int y = hitYear(work.hit);
            return y == 0 || (request.yearMin > 0 && y < request.yearMin) ||
                   (request.yearMax > 0 && y > request.yearMax);
        });
    }
    if (!request.authorFilter.empty()) {
        const auto needle = foldedTitleWords(request.authorFilter);
        std::erase_if(ranked, [&](const Work& work) {
            if (needle.empty())
                return true;
            if (!work.hit.contains("authors") || !work.hit.at("authors").is_array())
                return true;
            for (const auto& a : work.hit.at("authors"))
                if (a.is_string() && foldedTitleWords(a.get_ref<const std::string&>()).contains(needle))
                    return false;
            return true;
        });
    }
    if (request.sortBy == "year-desc") {
        std::ranges::sort(ranked, {}, [&](const Work& work) {
            return std::tuple{-hitYear(work.hit), -work.score, !work.local,
                              std::string_view(work.hit.at("hit_id").get_ref<const std::string&>())};
        });
    } else if (request.sortBy == "year-asc") {
        std::ranges::sort(ranked, {}, [&](const Work& work) {
            const int y = hitYear(work.hit);
            return std::tuple{y == 0 ? 1 : 0, y, -work.score, !work.local,
                              std::string_view(work.hit.at("hit_id").get_ref<const std::string&>())};
        });
    } else {
        std::ranges::sort(ranked, {}, [](const Work& work) {
            const bool readyWorkspace =
                work.hit.at("source") == "research" && work.hit.at("access").at("full_text") == true;
            return std::tuple{-work.score, !work.local, !readyWorkspace,
                              std::string_view(work.hit.at("hit_id").get_ref<const std::string&>())};
        });
    }
    Json hits = Json::array();
    auto index = request.offset;
    while (index < ranked.size() && hits.size() < request.limit) {
        auto& work = ranked[index++];
        work.hit["fusion_score"] = work.score;
        hits.push_back(std::move(work.hit));
    }
    Json result = {
        {"query", request.query},
        {"offset", request.offset},
        {"limit", request.limit},
        {"per_source", request.perSource},
        {"ranking", "rrf_60"},
        {"hits", std::move(hits)},
        {"count_kind", "candidate_window"},
        {"total_count", ranked.size()},
        {"has_more", index < ranked.size()},
        {"diagnostics", {{"sources_ok", std::move(ok)}, {"sources_failed", std::move(failed)}}}};
    if (!skipped.empty())
        result["diagnostics"]["sources_skipped"] = std::move(skipped);
    if (result["diagnostics"]["sources_ok"].empty()) {
        result["error"] = "sources_failed";
        result["reason"] = "No selected source succeeded. Check diagnostics.";
        result["retryable"] = false;
        if (selection.paperseed && selection.grimmory && !selection.research &&
            selection.external.empty())
            return std::unexpected(Failure{
                "sources_failed",
                "Neither source succeeded. Check corpus and Grimmory settings separately."});
    }
    if (index < ranked.size())
        result["next_offset"] = index;
    return result;
}
Outcome<void> budgetMetadata(Json& result, Json item, const OpenRequest& request) try {
    Json omitted = Json::array();
    size_t total = 0, used = 0;
    auto clip = [&](auto& self, Json& value, const std::string& path) -> void {
        if (request.stop.stop_requested())
            throw kCancelled;
        if (std::chrono::steady_clock::now() >= request.deadline)
            throw kTimeout;
        if (value.is_string()) {
            auto left = request.maxChars - used;
            auto page =
                readPage(value.get_ref<const std::string&>(), 0, std::max(left, 1uz), request.stop);
            if (!page)
                throw request.stop.stop_requested()
                    ? kCancelled
                    : Failure{"invalid_response", "Invalid metadata text."};
            total += page->totalChars;
            used += std::min(left, page->totalChars);
            if (page->totalChars > left) {
                if (omitted.size() < 16)
                    omitted.push_back(path);
                value = left ? std::move(page->content) : "";
            }
        } else if (value.is_array()) {
            size_t index = 0;
            for (auto& child : value)
                self(self, child, path + "[" + std::to_string(index++) + "]");
        } else if (value.is_object()) {
            for (auto& [name, child] : value.items())
                self(self, child, path + "." + name);
        }
    };
    for (auto& [key, value] : item.items())
        if (key != "key" && key != "doi" && key != "parent_item" && key != "isbn" &&
            key != "arxiv_id" && key != "notices" && key != "notices_checked" &&
            key != "notices_failed")
            clip(clip, value, "metadata." + key);
    result["metadata"] = std::move(item);
    result["metadata_status"] = "retrieved";
    result["metadata_page"] = {
        {"total_chars", total},
        {"returned_chars", used},
        {"truncated", used < total},
        {"omitted_fields", std::move(omitted)},
        {"recovery", "Increase max_chars (up to 32000) or use resolved identifiers for a targeted "
                     "metadata lookup. Identity fields are outside the content character budget."}};
    return {};
} catch (Failure error) {
    return std::unexpected(error);
}
} // namespace paperbridge
