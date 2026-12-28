#include <nlohmann/json.hpp>
#include <algorithm>
#include <paperbridge/app/identity.hpp>
#include <paperbridge/app/policy.hpp>
#include <paperbridge/app/writes.hpp>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
constexpr auto keyRule = "Use an eight-character uppercase Zotero key.";

bool blank(std::string_view text) {
    return text.find_first_not_of(" \t\r\n") == text.npos;
}

// Optional fields arrive as null or are absent.
const std::string* text(const Json& value, const char* field) {
    if (!value.is_object())
        return nullptr;
    const auto it = value.find(field);
    return it == value.end() || !it->is_string() ? nullptr : &it->get_ref<const std::string&>();
}

bool given(const Json& value, const char* field) {
    const auto it = value.find(field);
    return it != value.end() && !it->is_null();
}

bool doiShaped(std::string_view value) {
    const auto start = value.find("10.");
    if (start == value.npos)
        return false;
    value.remove_prefix(start + 3);
    const auto slash = value.find('/');
    return slash != value.npos && slash > 0 && slash + 1 < value.size() &&
           value.substr(0, slash).find_first_not_of("0123456789.") == value.npos;
}

class Issues {
public:
    void error(std::string field, const char* message) {
        list_.push_back({{"level", "Error"}, {"field", std::move(field)}, {"message", message}});
    }
    void warning(std::string field, const std::string& message) {
        list_.push_back({{"level", "Warning"}, {"field", std::move(field)}, {"message", message}});
    }
    void key(const std::string& field, const std::string& value) {
        if (!libraryKey(value))
            error(field, keyRule);
    }
    [[nodiscard]] bool failed() const {
        return std::ranges::any_of(list_, [](const Json& i) { return i.at("level") == "Error"; });
    }
    [[nodiscard]] const Json& list() const { return list_; }

private:
    Json list_ = Json::array();
};

void checkFields(Issues& issues, const Json& item, bool update) {
    std::size_t index = 0;
    if (given(item, "creators"))
        for (const auto& creator : item.at("creators")) {
            const auto field = "creators[" + std::to_string(index++) + "]";
            const auto* creatorType = text(creator, "creator_type");
            if (!creatorType || blank(*creatorType))
                issues.error(field + ".creator_type", "creator_type cannot be empty");
            const bool named = std::ranges::any_of(
                std::initializer_list<const char*>{"name", "first_name", "last_name"},
                [&](const char* part) {
                    const auto* value = text(creator, part);
                    return value && !blank(*value);
                });
            if (!named)
                issues.error(field, "creator must include either name or first/last name");
        }
    if (const auto* doi = text(item, "doi"); doi && !blank(*doi) && !doiShaped(*doi))
        issues.warning("doi", "DOI does not match a common DOI pattern");
    if (const auto* isbn = text(item, "isbn");
        isbn && !blank(*isbn) && !documentId("isbn", *isbn)) {
        constexpr auto message = "ISBN is not a valid ISBN-10 or ISBN-13 (check digit or format)";
        if (update)
            issues.error("isbn", message);
        else
            issues.warning("isbn", message);
    }
    index = 0;
    if (given(item, "tags"))
        for (const auto& tag : item.at("tags")) {
            const auto field = "tags[" + std::to_string(index++) + "]";
            const auto* tagText = text(tag, "tag");
            if (!tagText || blank(*tagText))
                issues.error(field, "tag text cannot be empty");
        }
    index = 0;
    if (given(item, "collections"))
        for (const auto& key : item.at("collections"))
            issues.key("collections[" + std::to_string(index++) + "]", key.get<std::string>());
    if (const auto* parent = text(item, "parent_item"))
        issues.key("parent_item", *parent);
}

Issues checkNewItem(const Json& item) {
    Issues issues;
    const auto* typePtr = text(item, "item_type");
    const std::string_view type = typePtr ? std::string_view(*typePtr) : std::string_view{};
    const auto* title = text(item, "title");
    if (blank(type))
        issues.error("item_type", "item_type cannot be empty");
    if (title && blank(*title))
        issues.error("title", "title cannot be blank when provided");
    if (type == "journalArticle" && (!title || blank(*title)))
        issues.error("title", "journalArticle items should include a title");
    checkFields(issues, item, false);
    return issues;
}

bool collectionTool(WriteTool tool) {
    return tool == WriteTool::CreateCollection || tool == WriteTool::UpdateCollection ||
           tool == WriteTool::DeleteCollection;
}

// Creating a collection takes bare arguments. Every other tool wraps them.
const Json& payload(WriteTool tool, const Json& args) {
    if (tool == WriteTool::CreateCollection)
        return args;
    return args.at(collectionTool(tool) ? "collection" : "item");
}

Issues check(WriteTool tool, const Json& args) {
    const auto& change = payload(tool, args);
    if (tool == WriteTool::CreateItem)
        return checkNewItem(change);
    Issues issues;
    const bool collection = collectionTool(tool);
    const bool remove = tool == WriteTool::DeleteItem || tool == WriteTool::DeleteCollection;
    if (tool != WriteTool::CreateCollection) {
        const auto* keyPtr = text(change, "key");
        if (!keyPtr || blank(*keyPtr))
            issues.error("key", remove       ? "key cannot be empty"
                                : collection ? "collection key cannot be empty"
                                             : "item key cannot be empty");
        else
            issues.key("key", *keyPtr);
    }
    if (collection && !remove) {
        const auto* name = text(change, "name");
        if (name && blank(*name))
            issues.error("name", tool == WriteTool::CreateCollection
                                     ? "collection name cannot be empty"
                                     : "collection name cannot be blank when provided");
        if (const auto* parent = text(change, "parent_collection"))
            issues.key("parent_collection", *parent);
    }
    if (tool == WriteTool::UpdateItem) {
        if (const auto* type = text(change, "item_type"); type && blank(*type))
            issues.error("item_type", "item_type cannot be blank when provided");
        if (const auto* title = text(change, "title"); title && blank(*title))
            issues.error("title", "title cannot be blank when provided");
        checkFields(issues, change, true);
    }
    if (tool == WriteTool::UpdateItem || tool == WriteTool::UpdateCollection) {
        const bool any = std::ranges::any_of(change.items(), [](const auto& entry) {
            return entry.key() != "key" && entry.key() != "version" && !entry.value().is_null() &&
                   !(entry.key() == "clear_parent" && entry.value() == false);
        });
        if (!any)
            issues.error("change", "provide at least one field to change");
    }
    if (tool != WriteTool::CreateCollection && !given(change, "version"))
        issues.error("version", collection ? "read the current version with list_collections"
                                           : "read the current version with get_item");
    return issues;
}

Json itemBody(const Json& item) {
    Json body = Json::object();
    for (auto [from, to] :
         {std::pair{"item_type", "itemType"}, std::pair{"title", "title"}, std::pair{"doi", "DOI"},
          std::pair{"isbn", "ISBN"}, std::pair{"url", "url"}, std::pair{"date", "date"},
          std::pair{"abstract_note", "abstractNote"}, std::pair{"extra", "extra"},
          std::pair{"parent_item", "parentItem"}, std::pair{"collections", "collections"}})
        if (given(item, from))
            body[to] = item.at(from);
    if (item.value("clear_parent", false))
        body["parentItem"] = false;
    if (given(item, "tags")) {
        body["tags"] = Json::array();
        for (const auto& tag : item.at("tags")) {
            Json row = {{"tag", tag.at("tag")}};
            if (given(tag, "type"))
                row["type"] = tag.at("type");
            body["tags"].push_back(std::move(row));
        }
    }
    if (given(item, "creators")) {
        body["creators"] = Json::array();
        for (const auto& creator : item.at("creators")) {
            Json row = {{"creatorType", creator.at("creator_type")}};
            // Zotero takes one name, or a first and last name. Never both.
            const auto* name = text(creator, "name");
            if (name && !blank(*name))
                row["name"] = *name;
            else
                for (auto [from, to] :
                     {std::pair{"first_name", "firstName"}, std::pair{"last_name", "lastName"}}) {
                    const auto* part = text(creator, from);
                    row[to] = part ? *part : "";
                }
            body["creators"].push_back(std::move(row));
        }
    }
    return body;
}

std::string folded(std::string_view title) {
    std::string result;
    for (const unsigned char c : title)
        if (c >= 0x80 || std::isalnum(c))
            result += static_cast<char>(c < 0x80 ? std::tolower(c) : c);
    return result;
}
} // namespace

std::string changeProblems(WriteTool tool, const Json& args) {
    constexpr const char* names[] = {"item",       "item update",       "delete item",
                                     "collection", "collection update", "delete collection"};
    std::string result = names[static_cast<int>(tool)];
    const char* separator = " validation failed: ";
    // Warnings never reject a change, but a rejection lists them too.
    const auto issues = check(tool, args);
    for (const auto& issue : issues.list()) {
        result += separator + issue.at("field").get<std::string>() + ": " +
                  issue.at("message").get<std::string>();
        separator = "; ";
    }
    return result;
}

Outcome<Json> validateItem(const Json& args, ProviderBudget budget) {
    const auto& item = args.at("item");
    auto issues = checkNewItem(item);
    const auto* doi = text(item, "doi");
    if (args.value("online", false) && doi && !blank(*doi) && doiShaped(*doi)) {
        auto work = resolveDoi(*doi, budget);
        if (budget.stop.stop_requested())
            return std::unexpected(kCancelled);
        if (!work)
            issues.warning("doi", std::string("Crossref lookup failed: ") + work.error().reason);
        else if (const auto* title = text(item, "title"), *found = text(*work, "title");
                 title && found && !blank(*title) && folded(*title) != folded(*found))
            issues.warning("title", "title differs from the Crossref record for this DOI");
    }
    return Json{{"valid", !issues.failed()}, {"issues", issues.list()}};
}

Outcome<Json> changeLibrary(WriteTool tool, const Json& args, LibraryBudget budget) {
    if (auto allowed = checkWriteAccess(); !allowed)
        return std::unexpected(allowed.error());
    if (check(tool, args).failed())
        return std::unexpected(Failure{"invalid_change", "Check the item or collection fields."});
    const auto& change = payload(tool, args);
    const bool collection = collectionTool(tool);
    const std::string root = collection ? "/collections" : "/items";
    LibraryWrite write;
    switch (tool) {
        case WriteTool::CreateItem:
            write = {"POST", root, itemBody(change), {}};
            break;
        case WriteTool::CreateCollection:
            write = {"POST", root, {{"name", change.at("name")}}, {}};
            if (given(change, "parent_collection"))
                write.body["parentCollection"] = change.at("parent_collection");
            break;
        default:
            write = {"DELETE", root + "/" + change.at("key").get<std::string>(), nullptr,
                     change.at("version").get<std::uint64_t>()};
            if (tool == WriteTool::UpdateItem) {
                write.method = "PATCH";
                write.body = itemBody(change);
            } else if (tool == WriteTool::UpdateCollection) {
                // Collections are replaced whole. writeLibrary merges the current record.
                write.method = "PUT";
                write.body = Json::object();
                if (given(change, "name"))
                    write.body["name"] = change.at("name");
                if (change.value("clear_parent", false))
                    write.body["parentCollection"] = false;
                else if (given(change, "parent_collection"))
                    write.body["parentCollection"] = change.at("parent_collection");
            }
    }
    return writeLibrary(write, budget);
}
} // namespace paperbridge
