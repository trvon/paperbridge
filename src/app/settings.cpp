#include <paperbridge/app/settings.hpp>

#include "config_file.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <sstream>
#include <unistd.h>
#include <sys/file.h>
#include <sys/stat.h>

namespace paperbridge {
namespace {
namespace fs = std::filesystem;
using enum SettingKind;

constexpr Failure unwritable{"config_unwritable", "Could not save config.toml. Check the "
                                                  "permissions of the file and its directory."};
constexpr Failure unchanged{"config_unwritable",
                            "Could not change this setting safely. Edit config.toml by hand."};

fs::path environmentPath(const char* name) {
    const auto* value = std::getenv(name);
    return value ? fs::path(value) : fs::path{};
}

std::string render(const Setting& setting, const std::string& value) {
    if (setting.kind == Switch || setting.kind == Number)
        return value;
    std::ostringstream out;
    out << toml::value<std::string>(value);
    return out.str();
}

// The byte offset of a position. Columns count characters, not bytes.
std::size_t offsetOf(const std::string& text, toml::source_position at) {
    std::size_t offset = 0;
    for (toml::source_index line = 1; line < at.line && offset < text.size(); ++line) {
        const auto end = text.find('\n', offset);
        offset = end == text.npos ? text.size() : end + 1;
    }
    for (toml::source_index column = 1; column < at.column && offset < text.size(); ++column)
        do
            ++offset;
        while (offset < text.size() && (static_cast<unsigned char>(text[offset]) & 0xC0) == 0x80);
    return offset;
}

// Edits only the text of one setting, so that comments and layout stay.
std::optional<std::string> edit(const std::string& text, const SettingChange& change) {
    const auto table = toml::parse(text);
    auto expected = table;
    auto next = text;
    std::string line;
    if (change.value) {
        const auto value = render(*findSetting(change.name), *change.value);
        line = std::string(change.name) + " = " + value;
        expected.insert_or_assign(change.name, *toml::parse(line).get(change.name));
    } else
        expected.erase(change.name);

    std::optional<std::size_t> firstTable;
    bool found = false;
    for (const auto& [key, node] : table) {
        const auto begin = offsetOf(text, {key.source().begin.line, 1});
        if (node.is_table() || node.is_array_of_tables())
            firstTable = std::min(firstTable.value_or(text.size()), begin);
        if (key.str() != change.name)
            continue;
        found = true;
        const auto start = offsetOf(text, node.source().begin),
                   end = offsetOf(text, node.source().end);
        if (change.value)
            next.replace(start, end - start, line.substr(change.name.size() + 3));
        else
            next.erase(begin, offsetOf(text, {node.source().end.line + 1, 1}) - begin);
    }
    if (!found && change.value) {
        const auto at = firstTable.value_or(text.size());
        const bool open = at && text[at - 1] != '\n';
        next.insert(at, (open ? "\n" : "") + line + '\n');
    }
    if (toml::parse(next) != expected)
        return std::nullopt;
    return next;
}

struct Handle {
    int fd;
    explicit Handle(int value) : fd(value) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() {
        if (fd >= 0)
            close(fd);
    }
};

// The file can hold keys, so only its owner may read it.
bool replaceFile(const fs::path& file, std::string_view text) {
    auto name = file.string() + ".XXXXXX";
    Handle staged(mkstemp(name.data()));
    if (staged.fd < 0)
        return false;
    bool ready = fchmod(staged.fd, 0600) == 0;
    while (ready && !text.empty()) {
        const auto n = write(staged.fd, text.data(), text.size());
        if (n < 0 && errno == EINTR)
            continue;
        ready = n > 0;
        if (ready)
            text.remove_prefix(static_cast<std::size_t>(n));
    }
    ready = ready && fsync(staged.fd) == 0 && rename(name.c_str(), file.c_str()) == 0;
    if (!ready)
        unlink(name.c_str());
    return ready;
}
} // namespace

std::span<const Setting> settings() {
    static const std::vector<Setting> all{
        {"allow_providers", Switch, "true", false},
        {"allow_zotero", Switch, "true", false},
        {"allow_writes", Switch, "false", false},
        {"allow_browser", Switch, "false", false},
        {"backend_mode", Choice, "cloud", false, {"cloud", "local", "hybrid"}},
        {"library_type", Choice, "user", false, {"user", "group"}},
        {"user_id", Number, nullptr, false},
        {"group_id", Number, nullptr, false},
        {"api_key", Key, nullptr, true},
        {"cloud_api_base", CloudBase, "https://api.zotero.org", false},
        {"local_api_base", LocalBase, "http://127.0.0.1:23119/api", false},
        {"paperseed_corpus_root", Path, nullptr, false},
        {"pdftotext", Path, nullptr, false},
        {"semantic_scholar_api_key", Text, nullptr, true},
        {"core_api_key", Text, nullptr, true},
        {"ads_api_token", Text, nullptr, true},
        {"scholarapi_key", Text, nullptr, true},
        {"institution_access_mode", Choice, "off", false, {"off", "fallback", "prefer"}},
        {"institution_resolver_url", Https, nullptr, true},
        {"institution_gateway_url", Https, nullptr, true},
        {"institution_access_url", Https, nullptr, true},
        {"grimmory_opds_url", Text, nullptr, true},
        {"grimmory_snapshot_dir", Path, nullptr, false}};
    return all;
}

const Setting* findSetting(std::string_view name) {
    const auto all = settings();
    const auto found = std::ranges::find(all, name, &Setting::name);
    return found == all.end() ? nullptr : &*found;
}

std::string overrideName(const Setting& setting) {
    if (setting.name.starts_with("grimmory_"))
        return {};
    std::string name = "PAPERBRIDGE_";
    for (const char c : setting.name)
        name += c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
    return name;
}

fs::path configPath() {
    if (auto chosen = environmentPath("PAPERBRIDGE_CONFIG"); !chosen.empty())
        return chosen;
    const auto home = environmentPath("HOME");
    auto base = environmentPath("XDG_CONFIG_HOME");
    if (!base.is_absolute()) {
        if (!home.is_absolute())
            return {};
        base = home / ".config";
    }
    auto file = base / "paperbridge/config.toml";
#ifdef __APPLE__
    // Where earlier versions keep it on macOS.
    std::error_code error;
    if (environmentPath("XDG_CONFIG_HOME").empty() && !fs::exists(file, error))
        if (auto old = home / "Library/Application Support/paperbridge/config.toml";
            fs::exists(old, error))
            return old;
#endif
    return file;
}

std::expected<toml::table, const char*> readConfig() {
    const auto file = configPath();
    const bool chosen = !environmentPath("PAPERBRIDGE_CONFIG").empty();
    try {
        if (!chosen && (file.empty() || !fs::exists(file)))
            return toml::table{};
        if (!fs::is_regular_file(file))
            return std::unexpected("Check PAPERBRIDGE_CONFIG. Expected a readable TOML file.");
        return toml::parse_file(file.string());
    } catch (const toml::parse_error&) {
        return std::unexpected("Check config.toml syntax and file permissions.");
    } catch (const fs::filesystem_error&) {
        return std::unexpected("Check config.toml permissions.");
    }
}

std::string configProblem() {
    const auto table = readConfig();
    if (table)
        return {};
    try {
        std::ifstream stream(configPath());
        if (stream)
            static_cast<void>(toml::parse(stream));
    } catch (const toml::parse_error& error) {
        return "config.toml is not valid TOML. Check line " +
               std::to_string(error.source().begin.line) + ".";
    }
    return table.error();
}

Outcome<SettingValue> readSetting(const Setting& setting) {
    if (const auto name = overrideName(setting); !name.empty())
        if (const auto* value = std::getenv(name.c_str())) {
            std::string text = value;
            if (setting.kind == Switch)
                text = text == "1" ? "true" : "false";
            return SettingValue{text, "environment"};
        }
    const auto table = readConfig();
    if (!table)
        return std::unexpected(Failure{"invalid_config", table.error()});
    const auto* node = table->get(setting.name);
    if (!node)
        return SettingValue{setting.standard ? std::optional<std::string>(setting.standard)
                                             : std::nullopt};
    SettingValue result{std::nullopt, "file"};
    if (const auto* text = node->as_string()) {
        result.value = text->get();
        result.wrongType = setting.kind == Switch || setting.kind == Number;
    } else if (const auto* number = node->as_integer()) {
        result.value = std::to_string(number->get());
        result.wrongType = setting.kind != Number;
    } else if (const auto* flag = node->as_boolean()) {
        result.value = flag->get() ? "true" : "false";
        result.wrongType = setting.kind != Switch;
    } else
        result.wrongType = true;
    return result;
}

const char* valueProblem(const Setting& setting, const std::string& value) {
    if (value.empty())
        return "Give a value, or use config unset.";
    if (value.size() > 4096 ||
        std::ranges::any_of(value, [](unsigned char c) { return c < 0x20 || c == 0x7F; }))
        return "Use one line of up to 4096 characters.";
    switch (setting.kind) {
        case Switch:
            return value == "true" || value == "false" ? nullptr : "Use true or false.";
        case Number:
            // The desktop library is user 0.
            return value.size() <= 18 && (value == "0" || value.front() != '0') &&
                           value.find_first_not_of("0123456789") == value.npos
                       ? nullptr
                       : "Use a whole number. config init finds your user ID.";
        case Choice:
            if (std::ranges::contains(setting.choices, value))
                return nullptr;
            return setting.name == "backend_mode"   ? "Use cloud, local or hybrid."
                   : setting.name == "library_type" ? "Use user or group."
                                                    : "Use off, fallback or prefer.";
        case Path:
            return value.front() == '/' ? nullptr : "Use an absolute path.";
        case Key:
            return isZoteroKey(value) ? nullptr : "This is not a Zotero API key.";
        case Https:
            return isHttpsEndpoint(value) ? nullptr
                                          : "Use an absolute HTTPS address without a user name.";
        case CloudBase:
        case LocalBase:
            return zoteroBaseProblem(value, setting.kind == CloudBase);
        case Text:
            return nullptr;
    }
    return nullptr;
}

Outcome<std::vector<std::string>> unusedSettings() {
    const auto table = readConfig();
    if (!table)
        return std::unexpected(Failure{"invalid_config", table.error()});
    std::vector<std::string> names;
    for (const auto& [key, node] : *table)
        if (!findSetting(key.str()))
            names.emplace_back(key.str());
    return names;
}

Outcome<void> saveSettings(const std::vector<SettingChange>& changes) {
    try {
        auto file = configPath();
        if (file.empty())
            return std::unexpected(Failure{"invalid_config", "Set HOME or PAPERBRIDGE_CONFIG."});
        // Change the file that a link points to, and keep the link.
        if (fs::is_symlink(file))
            file = fs::weakly_canonical(file);
        const auto directory = fs::absolute(file).parent_path();
        fs::create_directories(directory);
        // Two commands at once must not lose a change.
        const Handle lock(open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (lock.fd < 0 || flock(lock.fd, LOCK_EX) != 0)
            return std::unexpected(unwritable);
        std::string text;
        if (fs::exists(file)) {
            std::ifstream stream(file, std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(stream), {});
            if (!fs::is_regular_file(file) || !stream)
                return std::unexpected(unwritable);
        }
        for (const auto& change : changes) {
            auto next = edit(text, change);
            if (!next)
                return std::unexpected(unchanged);
            text = std::move(*next);
        }
        if (!replaceFile(file, text) || fsync(lock.fd) != 0)
            return std::unexpected(unwritable);
        return {};
    } catch (const toml::parse_error&) {
        return std::unexpected(
            Failure{"invalid_config", "Check config.toml syntax. Nothing was changed."});
    } catch (const fs::filesystem_error&) {
        return std::unexpected(unwritable);
    }
}

bool isLoopback(std::string_view base) {
    return base.starts_with("http://127.0.0.1:");
}

const char* zoteroBaseProblem(std::string_view base, bool cloud) {
    while (base.ends_with('/'))
        base.remove_suffix(1);
    if (!isLoopback(base))
        return cloud && base == "https://api.zotero.org"
                   ? nullptr
                   : "Use the official cloud API or numeric loopback desktop API.";
    base.remove_prefix(std::string_view("http://127.0.0.1:").size());
    unsigned port = 0;
    const auto [tail, error] = std::from_chars(base.data(), base.data() + base.size(), port);
    if (error != std::errc{} || !port || port > 65535 ||
        std::string_view(tail, base.data() + base.size()) != (cloud ? "" : "/api"))
        return "Check numeric loopback port and path.";
    return nullptr;
}

bool isHttpsEndpoint(std::string_view url) {
    if (!url.starts_with("https://"))
        return false;
    const auto authority = url.substr(0, url.find_first_of("/?#", 8));
    return authority.size() > 8 && !authority.contains('@') &&
           url.find_first_of(" \\\r\n\t") == url.npos;
}

bool isZoteroKey(std::string_view key) {
    return !key.empty() && key.size() <= 256 &&
           key.find_first_not_of(
               "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == key.npos;
}

} // namespace paperbridge
