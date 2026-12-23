#include <algorithm>
#include <paperbridge/app/document.hpp>
#include <paperbridge/app/research.hpp>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
constexpr Failure missing{"invalid_input",
                          "Selector not found. Inspect structure_page.available_selectors."};
constexpr auto recovery =
    "Select a field using selector with want: [structure]. String selections support max_chars and "
    "UTF-8 offset paging. Counts refer to the complete structure; omitted_fields lists up to 16 "
    "examples. Identity and source are envelope metadata, outside the content character budget.";

struct Budget {
    const OpenRequest& request;
    size_t total = 0, used = 0;
    Json omitted = Json::array();

    std::string clip(std::string_view value, const std::string& path, bool snippet = false) {
        auto remaining = request.maxChars - used;
        if (snippet)
            remaining = std::min(remaining, 80uz);
        auto page = readPage(value, 0, std::max(remaining, 1uz), request.stop);
        if (!page)
            throw request.stop.stop_requested()
                ? kCancelled
                : Failure{"invalid_text", "Expected UTF-8 document text."};
        total += page->totalChars;
        auto count = std::min(remaining, page->returnedChars);
        used += count;
        if (count < page->totalChars && omitted.size() < 16)
            omitted.push_back(path);
        return count ? std::move(page->content) : std::string{};
    }

    Json section(const Section& s, const std::string& prefix, bool outline) {
        Json row = {{"heading", clip(s.heading, prefix + "heading")},
                    {"id", clip(s.id, prefix + "id")},
                    {"kind", clip(s.kind, prefix + "kind")},
                    {"level", 1}};
        auto before = total;
        row["text"] = clip(s.text, prefix + "text", outline);
        if (outline)
            row["text_chars"] = total - before;
        return row;
    }
};

Outcome<void> stringPage(Json& result, std::string_view value, const OpenRequest& request) {
    const auto offset = std::min(value.size(), request.offset);
    auto page = readPage(value, offset, request.maxChars, request.stop);
    if (!page) {
        if (page.error() == OpenError::Cancelled)
            return std::unexpected(kCancelled);
        return std::unexpected(Failure{"invalid_input",
                                       "offset must be on a UTF-8 character boundary; use "
                                       "next_offset from the previous page."});
    }
    result["structure"] = std::move(page->content);
    result["structure_page"] = {
        {"selector", request.selector},
        {"offset", offset},
        {"next_offset", page->nextOffset ? Json(*page->nextOffset) : Json(nullptr)},
        {"returned_chars", page->returnedChars},
        {"total_chars", page->totalChars},
        {"truncated", offset != 0 || page->nextOffset.has_value()}};
    return {};
}
} // namespace

Outcome<void> addStructure(Json& result, DocumentInfo info, std::string_view text,
                           const OpenRequest& request) try {
    auto selection = parseSelector(request.selector);
    if (!selection)
        return std::unexpected(selection.error());
    if (request.stop.stop_requested())
        return std::unexpected(kCancelled);
    result["structure_provenance"] = {{"origin", info.origin}, {"parser", "heuristic_fulltext"}};
    const auto [field, index] = *selection;
    auto get = [&](const char* name) -> const Json* {
        if (!info.fields || !info.fields->contains(name) || info.fields->at(name).is_null())
            return nullptr;
        return &info.fields->at(name);
    };
    auto authors = get("authors");
    if (!authors)
        authors = get("creators");
    if (authors && (!authors->is_array() || authors->size() > 1024))
        return std::unexpected(Failure{"invalid_response", "Expected at most 1024 authors."});
    auto abstract = get("abstract_note");
    auto year = get("year");
    if (abstract && !abstract->is_string())
        return std::unexpected(missing);
    const auto yearText =
        year ? (year->is_string() ? year->get<std::string>() : year->dump()) : std::string{};
    if (field == Field::Abstract) {
        if (!abstract)
            return std::unexpected(missing);
        return stringPage(result, abstract->get_ref<const std::string&>(), request);
    }
    if (field == Field::Year) {
        if (!year)
            return std::unexpected(missing);
        return stringPage(result, yearText, request);
    }
    if (field == Field::Authors) {
        if (!authors || authors->empty())
            return std::unexpected(missing);
        if (index) {
            if (*index >= authors->size() || !authors->at(*index).is_string())
                return std::unexpected(missing);
            return stringPage(result, authors->at(*index).get_ref<const std::string&>(), request);
        }
    }
    switch (field) {
        case Field::Title:
            return stringPage(result, info.title, request);
        case Field::Doi:
            if (info.doi.empty())
                return std::unexpected(missing);
            return stringPage(result, info.doi, request);
        case Field::Item:
            return stringPage(result, info.item, request);
        case Field::Attachment:
            return stringPage(result, info.attachment, request);
        case Field::Origin:
            return stringPage(result, info.origin, request);
        default:
            break;
    }
    auto sections = extractSections(text, request.stop);
    if (!sections)
        return std::unexpected(sections.error());
    if (abstract && !abstract->get_ref<const std::string&>().empty() &&
        !std::ranges::any_of(*sections, [](const Section& s) { return s.kind == "abstract"; }))
        sections->insert(sections->begin(), Section{"Abstract", "abstract", "abstract",
                                                    abstract->get_ref<const std::string&>()});
    if (sections->size() > 256)
        return std::unexpected(
            Failure{"invalid_input", "Too many sections. Read fulltext instead."});
    if (index) {
        if (*index >= sections->size())
            return std::unexpected(missing);
        const auto& section = sections->at(*index);
        switch (field) {
            case Field::Heading:
                return stringPage(result, section.heading, request);
            case Field::Id:
                return stringPage(result, section.id, request);
            case Field::Kind:
                return stringPage(result, section.kind, request);
            case Field::Text:
                return stringPage(result, section.text, request);
            default:
                break;
        }
    }
    if (request.offset)
        return std::unexpected(Failure{"invalid_input",
                                       "Structure offset requires a string selector, e.g. "
                                       "sections[0].text; use its structure_page.next_offset."});
    Budget budget{request};
    bool outline = field == Field::Outline;
    auto& out = result["structure"];
    if (outline) {
        out = {{"item_key", info.item},
               {"attachment_key", info.attachment},
               {"source", {{"kind", info.origin}}}};
    }
    if (outline || field == Field::Metadata || field == Field::Authors) {
        auto& metadata = outline ? out["metadata"] : out;
        const std::string prefix = outline ? "metadata." : "";
        if (abstract && field != Field::Authors)
            metadata["abstract"] =
                budget.clip(abstract->get_ref<const std::string&>(), prefix + "abstract");
        if (authors && !authors->empty()) {
            auto& list = field == Field::Authors ? metadata : metadata["authors"];
            list = Json::array();
            for (const auto& author : *authors) {
                if (!author.is_string())
                    return std::unexpected(missing);
                list.push_back(budget.clip(author.get_ref<const std::string&>(),
                                           (field == Field::Authors ? "" : prefix + "authors") +
                                               "[" + std::to_string(list.size()) + "]"));
            }
        }
        if (field != Field::Authors) {
            if (!info.doi.empty())
                metadata["doi"] = budget.clip(info.doi, outline ? "metadata.doi" : "doi");
            metadata["title"] = budget.clip(info.title, outline ? "metadata.title" : "title");
            if (year)
                metadata["year"] = budget.clip(yearText, prefix + "year");
        }
    }
    if (field == Field::Source)
        out["kind"] = budget.clip(info.origin, "kind");
    if (field == Field::Level)
        out = 1;
    if (field == Field::Section)
        out = budget.section(sections->at(*index), "", false);
    Json available = {"metadata.title"};
    if (!info.doi.empty())
        available.push_back("metadata.doi");
    if (authors && !authors->empty())
        available.push_back("metadata.authors");
    if (abstract)
        available.push_back("metadata.abstract");
    if (year)
        available.push_back("metadata.year");
    Json rows = Json::array();
    for (size_t i = 0; i < sections->size(); ++i) {
        if (request.stop.stop_requested())
            return std::unexpected(kCancelled);
        const auto path = "[" + std::to_string(i) + "].";
        if (available.size() < 16)
            available.push_back("sections" + path + "text");
        if (outline || field == Field::Sections)
            rows.push_back(budget.section(sections->at(i), outline ? "sections" + path : path,
                                          outline && !request.completeStructure));
    }
    if (outline)
        out["sections"] = std::move(rows);
    if (field == Field::Sections)
        out = std::move(rows);
    result["structure_page"] = {{"mode", outline ? "outline" : "selection"},
                                {"offset", 0},
                                {"next_offset", nullptr},
                                {"section_count", sections->size()},
                                {"reference_count", 0},
                                {"figure_count", 0},
                                {"total_chars", budget.total},
                                {"returned_chars", budget.used},
                                {"truncated", budget.used < budget.total},
                                {"available_selectors", std::move(available)},
                                {"omitted_fields", std::move(budget.omitted)},
                                {"recovery", recovery}};
    return {};
} catch (Failure failure) {
    return std::unexpected(failure);
}
} // namespace paperbridge
