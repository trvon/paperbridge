#include <nlohmann/json.hpp>
#include "update.hpp"
#include "console.hpp"
#include <CLI/CLI.hpp>
#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/platform.hpp>
#include <paperbridge/app/providers.hpp>
#include <paperbridge/app/settings.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <iostream>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
constexpr const char* command = "npm install -g paperbridge@latest";

struct Version {
    std::array<unsigned, 3> numbers{};
    bool final = true; // 3.0.0-rc.1 comes before 3.0.0.
    auto operator<=>(const Version&) const = default;
};

std::optional<Version> version(std::string_view text) {
    Version result;
    const auto* at = text.data();
    const auto* const end = at + text.size();
    for (std::size_t i = 0; i < 3; ++i) {
        const auto [next, error] = std::from_chars(at, end, result.numbers[i]);
        if (error != std::errc{} || (i < 2 && (next == end || *next != '.')))
            return std::nullopt;
        at = next + (i < 2);
    }
    result.final = at == end;
    return result;
}

bool installedByNpm() {
    std::error_code error;
    const auto path = fs::canonical(platform::ownProgram(), error);
    return !error && std::ranges::contains(path, fs::path("node_modules"));
}

Outcome<std::string> latest(std::chrono::milliseconds limit) {
    const auto record = providerJson(Provider::Npm, "/paperbridge/latest",
                                     {{}, std::chrono::steady_clock::now() + limit});
    if (!record)
        return std::unexpected(record.error());
    const auto found = record->is_object() ? record->find("version") : record->end();
    if (found == record->end() || !found->is_string() ||
        !version(found->get_ref<const std::string&>()) ||
        !std::ranges::all_of(found->get_ref<const std::string&>(), [](unsigned char c) {
            return std::isalnum(c) || c == '.' || c == '-';
        }))
        return std::unexpected(Failure{"invalid_response", "npm gave no usable version."});
    return found->get<std::string>();
}

bool newer(const std::string& found) {
    return version(found) > version(PAPERBRIDGE_VERSION);
}
} // namespace

Update::Update(CLI::App& app)
    : update_(app.add_subcommand("update", "Install the newest version with npm")->fallthrough()) {}

std::optional<int> Update::run(bool json) const {
    if (!*update_)
        return std::nullopt;
    if (!installedByNpm())
        return console::report({"not_from_npm", "npm did not install this copy. Update it the way "
                                                "it was installed."},
                               json);
    const auto found = latest(10s);
    if (!found)
        return console::report(found.error(), json);
    Json result = {{"status", "current"}, {"version", PAPERBRIDGE_VERSION}, {"latest", *found}};
    if (newer(*found)) {
        const auto done = platform::replaceOwnProgram(command);
        if (done == false)
            return console::report(
                {"update_failed", "npm could not install the update. See its message above."},
                json);
        result["status"] = done ? "updated" : "ready";
        if (!done)
            result["run"] = command;
    }
    console::print(result, json);
    return 0;
}

void mentionUpdate() {
    const auto* setting = findSetting("update_check_enabled");
    const auto wanted = readSetting(*setting);
    if (!platform::terminal(2) || !wanted || wanted->value == "false" || !installedByNpm() ||
        platform::dataBase().empty())
        return;
    const auto file = platform::dataBase() / "paperbridge/update-check.json";
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    const auto bytes = loadFile(file);
    auto known = Json::parse(bytes ? *bytes : std::string{}, nullptr, false);
    const bool usable = known.is_object() && known.contains("checked_at") &&
                        known.at("checked_at").is_number_integer() && known.contains("latest") &&
                        known.at("latest").is_string();
    const auto age = usable ? now - known.at("checked_at").get<std::int64_t>() : -1;
    if (age < 0 || age >= 24 * 3600) {
        const auto found = latest(1500ms);
        // A failure waits a day too.
        known = {{"checked_at", now}, {"latest", found ? *found : ""}};
        std::error_code error;
        fs::create_directories(file.parent_path(), error);
        platform::StagedFile staged(file.parent_path(), ".update-check-", known.dump());
        if (staged.ready())
            static_cast<void>(staged.replace(file));
    }
    const auto text = known.at("latest").get<std::string>();
    if (version(text) && newer(text))
        std::cerr << "Paperbridge " << version(text)->numbers[0] << '.' << version(text)->numbers[1]
                  << '.' << version(text)->numbers[2] << " is available. Run paperbridge update.\n";
}
} // namespace paperbridge
