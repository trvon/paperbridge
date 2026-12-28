#include <nlohmann/json.hpp>
#include "changes.hpp"
#include "console.hpp"
#include <CLI/CLI.hpp>
#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/writes.hpp>

#include <cstdint>
#include <iostream>
#include <iterator>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
} // namespace

Changes::Changes(CLI::App& app) {
    auto group = [&](const char* name, const char* help) {
        return app.add_subcommand(name, help)->require_subcommand(1, 1)->fallthrough();
    };
    auto* item = group("item", "Create, change or delete Zotero items");
    auto* collection = group("collection", "Create, change or delete Zotero collections");
    auto command = [&](CLI::App* parent, const char* name, const char* help, const char* tool,
                       const char* wrapper) {
        auto* sub = parent->add_subcommand(name, help)->fallthrough();
        commands.push_back({sub, tool, wrapper});
        sub->add_option("--file", file, "JSON file with the fields; - reads standard input");
        return sub;
    };
    auto text = [&](CLI::App* sub, const char* option, const char* field, const char* help) {
        sub->add_option_function<std::string>(
            option, [this, field](const std::string& value) { fields[field] = value; }, help);
    };
    auto version = [&](CLI::App* sub, const char* help) {
        sub->add_option_function<std::uint64_t>(
            "--version", [this](const std::uint64_t& value) { fields["version"] = value; }, help);
    };
    auto* create = command(item, "create", "Create an item", "create_item", "item");
    auto* update =
        command(item, "update", "Change only the fields you give", "update_item", "item");
    auto* validate =
        command(item, "validate", "Check an item without saving it", "validate_item", "item");
    validate->add_flag("--online", online, "Also compare the DOI with Crossref");
    text(update, "KEY", "key", "Item key");
    version(update, "Version you last read (default: read it now)");
    for (auto* sub : {create, update, validate}) {
        text(sub, "--type", "item_type", "Item type, such as journalArticle");
        text(sub, "--title", "title", "Title");
        text(sub, "--doi", "doi", "DOI");
        text(sub, "--date", "date", "Date");
        text(sub, "--url", "url", "URL");
        text(sub, "--abstract", "abstract_note", "Abstract");
    }
    auto* remove = command(item, "delete", "Delete an item", "delete_item", "item");
    text(remove, "KEY", "key", "Item key");
    version(remove, "Version from papers open KEY (required)");

    auto* add = command(collection, "create", "Create a collection", "create_collection", nullptr);
    auto* change = command(collection, "update", "Rename or move a collection", "update_collection",
                           "collection");
    auto* drop =
        command(collection, "delete", "Delete a collection", "delete_collection", "collection");
    text(add, "NAME,--name", "name", "Collection name");
    text(change, "--name", "name", "New name");
    for (auto* sub : {add, change})
        text(sub, "--parent,--parent-collection", "parent_collection", "Parent collection key");
    for (auto* sub : {change, drop}) {
        text(sub, "KEY", "key", "Collection key");
        version(sub, "Version from library collections (required)");
    }
}

std::optional<int> Changes::run(Tools& tools, bool json) {
    for (const auto& [app, tool, wrapper] : commands) {
        if (!*app)
            continue;
        const std::string_view name = tool;
        if (!file.empty()) {
            std::string raw;
            if (file == "-")
                raw.assign(std::istreambuf_iterator<char>(std::cin), {});
            else if (auto read = loadFile(file))
                raw = std::move(*read);
            auto given = Json::parse(raw, nullptr, false);
            if (!given.is_object())
                return console::report(
                    {"invalid_input", "Use a readable JSON file with one object of fields."}, json);
            // Options override the file.
            given.update(fields);
            fields = std::move(given);
        }
        if (name == "update_item" && !fields.contains("version") && fields.contains("key")) {
            auto current = tools.run("get_item", {{"key", fields.at("key")}});
            if (!current)
                return console::report(current.error(), json);
            fields["version"] = current->at("version");
        }
        Json args = wrapper ? Json{{wrapper, fields}} : fields;
        if (name == "validate_item")
            args["online"] = online;
        auto result = tools.run(tool, args);
        if (result) {
            console::print(*result, json);
            return name == "validate_item" && !result->value("valid", true) ? 1 : 0;
        }
        std::string reason = result.error().reason;
        auto missing = [&](const char* field) { return !fields.contains(field); };
        if (std::string_view(result.error().code) == "invalid_input") {
            if ((name == "create_item" || name == "validate_item") && missing("item_type"))
                reason = "Give the item --type, such as journalArticle.";
            else if (name == "create_collection" && missing("name"))
                reason = "Give the collection a NAME.";
            else if (name != "create_collection" && name != "create_item" &&
                     name != "validate_item" && missing("key"))
                reason = "Give the KEY to change.";
        }
        for (auto [change, kind] :
             {std::pair<const char*, WriteTool>{"create_item", WriteTool::CreateItem},
              {"update_item", WriteTool::UpdateItem},
              {"delete_item", WriteTool::DeleteItem},
              {"create_collection", WriteTool::CreateCollection},
              {"update_collection", WriteTool::UpdateCollection},
              {"delete_collection", WriteTool::DeleteCollection}})
            if (name == change && std::string_view(result.error().code) == "invalid_change")
                reason = changeProblems(kind, args);
        // Problems name the server's tools. Name the commands here.
        for (auto [from, to] : {std::pair<std::string_view, const char*>{"get_item", "papers open"},
                                {"list_collections", "library collections"}})
            if (const auto at = reason.find(from); at != reason.npos)
                reason.replace(at, from.size(), to);
        return console::report({result.error().code, reason.c_str()}, json);
    }
    return std::nullopt;
}
} // namespace paperbridge
