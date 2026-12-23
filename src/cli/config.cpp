#include "config.hpp"
#include "console.hpp"
#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/library.hpp>
#include <paperbridge/app/policy.hpp>
#include <paperbridge/app/settings.hpp>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <termios.h>
#include <unistd.h>

namespace paperbridge {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

// Reads a secret from a file, or from standard input for "-".
Outcome<std::string> readSecret(const std::string& name) {
    std::string text;
    if (name == "-")
        text.assign(std::istreambuf_iterator<char>(std::cin), {});
    else if (auto bytes = loadFile(name))
        text = std::move(*bytes);
    else
        return std::unexpected(Failure{"invalid_input", "Could not read the file."});
    while (text.ends_with('\n') || text.ends_with('\r') || text.ends_with(' '))
        text.pop_back();
    return text;
}

// Reads one line from the terminal without showing it. Nothing if it is cancelled. Ctrl-C arrives
// as a character here, so the terminal always gets its settings back.
std::optional<std::string> askHidden(std::string_view prompt) {
    termios before{};
    if (tcgetattr(STDIN_FILENO, &before) != 0)
        return std::nullopt;
    auto quiet = before;
    quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO | ICANON | ISIG);
    // Before the prompt: a key pasted at once must be neither shown nor lost.
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &quiet);
    std::cerr << prompt;
    std::optional<std::string> line{""};
    for (char c = 0; line;) {
        const auto count = read(STDIN_FILENO, &c, 1);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0 || c == 3 || c == 4)
            line.reset();
        else if (c == '\n' || c == '\r')
            break;
        else if (c != 8 && c != 127)
            *line += c;
        else if (!line->empty())
            line->pop_back();
    }
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &before);
    std::cerr << '\n';
    return line;
}

int save(const std::vector<SettingChange>& changes, bool json) {
    if (auto saved = saveSettings(changes); !saved)
        return console::report(saved.error(), json);
    for (const auto& change : changes)
        if (const auto name = overrideName(*findSetting(change.name));
            !name.empty() && std::getenv(name.c_str()))
            std::cerr << name << " is set and overrides this.\n";
    return 0;
}
} // namespace

Config::Config(CLI::App& app) {
    auto* group = app.add_subcommand("config", "Set up Paperbridge and check its settings")
                      ->require_subcommand(1, 1)
                      ->fallthrough();
    auto command = [&](const char* name, const char* help) {
        return group->add_subcommand(name, help)->fallthrough();
    };
    std::vector<std::string> names;
    for (const auto& setting : settings())
        names.emplace_back(setting.name);
    const CLI::IsMember known(names);

    init_ = command("init", "Connect your Zotero library: find the user ID for your API key "
                            "and save both");
    init_->add_option("--key-file", keyFile_,
                      "File with the API key; - reads standard input. Default: the saved key, or "
                      "ask for one");
    init_->add_flag("--dry-run", dryRun_, "Show the user ID without saving anything");
    get_ = command("get", "Show one setting or all of them");
    get_->add_option("KEY", key_, "Setting. Default: all")->check(known);
    get_->add_flag("--show-secret", showSecret_, "Print keys and private addresses");
    set_ = command("set", "Change one setting and keep the rest of the file");
    set_->add_option("KEY", key_, "Setting")->required()->check(known);
    set_->add_option("VALUE", value_, "New value; - reads it from standard input")->required();
    unset_ = command("unset", "Remove one setting");
    unset_->add_option("KEY", key_, "Setting")->required()->check(known);
    check_ = command("check", "Find problems in the settings, without using the network");
    path_ = command("path", "Print where config.toml is");
    snippet_ = command("snippet", "Print the setup for an MCP client");
    snippet_->add_option("TARGET,--target", target_, "Client")
        ->required()
        ->check(CLI::IsMember({"claude", "opencode", "pi"}));
    snippet_->add_option("--binary-path", binary_, "Program to start (default paperbridge)");
    snippet_->add_option("--profile", profile_, "core (default) or full")
        ->check(CLI::IsMember({"core", "full"}));
}

std::optional<int> Config::run(bool json) {
    if (*path_) {
        const auto path = configPath();
        if (path.empty())
            return console::report({"invalid_config", "Set HOME or PAPERBRIDGE_CONFIG."}, json);
        std::error_code error;
        if (json)
            std::cout << Json{{"path", path.string()}, {"exists", fs::exists(path, error)}} << '\n';
        else
            std::cout << path.string() << '\n';
        return 0;
    }
    if (*init_)
        return init(json);
    if (*get_)
        return get(json);
    if (*set_ || *unset_)
        return change(json);
    if (*check_)
        return check(json);
    if (*snippet_)
        return snippet();
    return std::nullopt;
}

int Config::init(bool json) {
    if (!permitted(Permission::Library))
        return console::report({"invalid_config", "Zotero is off. Run config set allow_zotero "
                                                  "true first."},
                               json);
    const auto saved = readSetting(*findSetting("api_key"));
    const auto base = readSetting(*findSetting("cloud_api_base"));
    if (!saved || !base)
        return console::report((saved ? base : saved).error(), json);
    std::string key;
    const bool given = !keyFile_.empty();
    bool typed = false;
    if (given) {
        auto read = readSecret(keyFile_);
        if (!read)
            return console::report(read.error(), json);
        key = std::move(*read);
    } else if (saved->value && !saved->value->empty())
        key = *saved->value;
    else if (isatty(STDIN_FILENO)) {
        auto line =
            askHidden("Create a key at https://www.zotero.org/settings/keys/new\nAPI key: ");
        if (!line)
            return console::report(kCancelled, json);
        key = std::move(*line);
        typed = true;
    } else
        return console::usage("Give the API key with --key-file.", json,
                              "paperbridge config init --help");
    if (!isZoteroKey(key))
        return console::report({"invalid_input", "This is not a Zotero API key."}, json);
    if (!base->value || base->wrongType)
        return console::report({"invalid_config", "cloud_api_base has the wrong type."}, json);
    auto address = *base->value;
    while (address.ends_with('/'))
        address.pop_back();
    if (const auto* problem = zoteroBaseProblem(address, true))
        return console::report({"invalid_config", problem}, json);
    // A test server on this machine never receives a real key.
    if (const auto* fixture = std::getenv("PAPERBRIDGE_LOOPBACK_FIXTURE_KEY");
        isLoopback(address) && (!fixture || key != fixture))
        return console::report({"invalid_config", "cloud_api_base is not the Zotero service."},
                               json);
    const auto owner =
        keyOwner(address, key, std::chrono::steady_clock::now() + std::chrono::seconds(10));
    if (!owner)
        return console::report(owner.error(), json);
    if (!dryRun_) {
        std::vector<SettingChange> changes{{"user_id", owner->userId}};
        if (given || typed)
            changes.push_back({"api_key", key});
        if (const auto status = save(changes, json))
            return status;
    }
    if (json)
        std::cout << Json{{"user_id", owner->userId},
                          {"key_can_write", owner->canWrite},
                          {"saved", !dryRun_}}
                  << '\n';
    else
        std::cout << "User ID: " << owner->userId << '\n'
                  << (owner->canWrite ? "The key can change your library.\n"
                                      : "The key can only read your library.\n")
                  << (dryRun_ ? "Nothing was saved.\n" : "Saved.\n");
    return 0;
}

int Config::get(bool json) {
    auto show = [&](const Setting& setting, const SettingValue& found) {
        Json row{{"key", setting.name}, {"source", found.source}};
        if (!found.value)
            row["value"] = nullptr;
        else if (setting.masked && !showSecret_)
            row["masked"] = true;
        else
            row["value"] = *found.value;
        return row;
    };
    auto text = [&](const Json& row) {
        return row.contains("masked")      ? std::string("<set>")
               : row.at("value").is_null() ? std::string("<unset>")
                                           : row.at("value").get<std::string>();
    };
    if (!key_.empty()) {
        const auto& setting = *findSetting(key_);
        const auto found = readSetting(setting);
        if (!found)
            return console::report(found.error(), json);
        const auto row = show(setting, *found);
        if (json)
            std::cout << row << '\n';
        else
            std::cout << text(row) << '\n';
        if (!json && row.contains("masked"))
            std::cerr << "Print it with --show-secret.\n";
        return 0;
    }
    Json rows = Json::array();
    for (const auto& setting : settings()) {
        const auto found = readSetting(setting);
        if (!found)
            return console::report(found.error(), json);
        rows.push_back(show(setting, *found));
    }
    if (json) {
        std::cout << Json{{"path", configPath().string()}, {"settings", rows}} << '\n';
        return 0;
    }
    for (const auto& row : rows)
        std::cout << row.at("key").get<std::string>() << " = " << text(row)
                  << (row.at("source") == "environment" ? "  (environment)" : "") << '\n';
    return 0;
}

int Config::change(bool json) {
    const auto& setting = *findSetting(key_);
    SettingChange next{setting.name, std::nullopt};
    if (*set_) {
        if (value_ == "-") {
            auto read = readSecret("-");
            if (!read)
                return console::report(read.error(), json);
            value_ = std::move(*read);
        }
        if (const auto* problem = valueProblem(setting, value_))
            return console::usage(key_ + ": " + problem, json, "paperbridge config set --help");
        next.value = value_;
    }
    if (const auto status = save({next}, json))
        return status;
    if (json)
        std::cout << Json{{"key", key_}, {"saved", true}, {"path", configPath().string()}} << '\n';
    else
        std::cout << (next.value ? "Saved " : "Removed ") << key_ << ".\n";
    return 0;
}

int Config::check(bool json) {
    Json problems = Json::array(), notes = Json::array();
    const auto path = configPath();
    auto problem = [&](const std::string& text) { problems.push_back(text); };
    if (const auto broken = configProblem(); !broken.empty())
        problem(broken);
    else {
        bool secret = false, connected = false;
        for (const auto& setting : settings()) {
            const auto found = readSetting(setting);
            if (!found || std::string_view(found->source) == "default")
                continue;
            const std::string name(setting.name);
            secret |= setting.masked && std::string_view(found->source) == "file";
            connected |= name == "api_key" || name == "user_id" || name == "group_id" ||
                         (name == "backend_mode" && found->value != "cloud");
            if (found->wrongType)
                problem(name + ": Wrong type of value. Run paperbridge config set " + name +
                        " VALUE.");
            else if (found->value->empty())
                continue; // Empty means unset.
            else if (const auto* wrong = valueProblem(setting, *found->value)) {
                if (name == "paperseed_corpus_root") // It works, from one directory.
                    notes.push_back(name + ": It depends on the current directory. " + wrong);
                else
                    problem(name + ": " + wrong);
            }
        }
        if (problems.empty()) {
            if (const auto library = resolveLibraryPolicy();
                !library && connected && permitted(Permission::Library))
                problem(std::string("Zotero: ") + library.error());
            else if (!library && permitted(Permission::Library))
                notes.push_back("No Zotero library is connected. Run paperbridge config init.");
            if (!permitted(Permission::Library))
                notes.push_back("Zotero is off: allow_zotero is false.");
            if (const auto institution = resolveInstitutionPolicy(); !institution)
                problem(institution.error());
            if (const auto grimmory = resolveGrimmoryPolicy(); !grimmory)
                problem(grimmory.error());
            if (const auto corpus = resolveLocalPolicy({}); !corpus)
                problem(corpus.error());
        }
        std::error_code error;
        const auto mode = fs::status(path, error).permissions();
        if (secret && !error &&
            (mode & (fs::perms::group_read | fs::perms::others_read)) != fs::perms::none)
            notes.push_back("Other accounts on this computer can read the keys in config.toml. "
                            "Run chmod 600 on it. Any config set also does this.");
        if (const auto unused = unusedSettings(); unused && !unused->empty()) {
            std::string text = "Not used by this version:";
            for (const auto& name : *unused)
                text += ' ' + name;
            notes.push_back(text);
        }
    }
    if (json)
        std::cout << Json{{"path", path.string()},
                          {"valid", problems.empty()},
                          {"problems", problems},
                          {"notes", notes}}
                  << '\n';
    else {
        for (const auto& text : problems)
            std::cout << "Problem: " << text.get<std::string>() << '\n';
        for (const auto& text : notes)
            std::cout << "Note: " << text.get<std::string>() << '\n';
        if (problems.empty())
            std::cout << "The settings are valid.\n";
    }
    return problems.empty() ? 0 : 1;
}

int Config::snippet() {
    Json serve = {"serve"};
    if (profile_ != "core")
        serve.insert(serve.end(), {"--profile", profile_});
    Json text;
    if (target_ == "claude")
        text["mcpServers"]["paperbridge"] = {{"command", binary_}, {"args", serve}};
    else if (target_ == "opencode") {
        serve.insert(serve.begin(), binary_);
        text["mcp"]["paperbridge"] = {{"type", "local"}, {"command", serve}};
    } else
        text["paperbridge"]["commands"] = {
            {"search", {binary_, "papers", "search", "<query>", "--json"}},
            {"open", {binary_, "papers", "open", "<id>", "--want", "fulltext", "--json"}},
            {"library_search", {binary_, "library", "search", "<query>", "--json"}},
            {"collections", {binary_, "library", "collections", "--top-only", "--json"}},
            {"read_item", {binary_, "library", "read", "<id>", "--json"}},
            {"read_search_result", {binary_, "library", "read", "--query", "<query>", "--json"}}};
    std::cout << text.dump(2) << '\n';
    return 0;
}
} // namespace paperbridge
