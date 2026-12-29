#pragma once

#include <paperbridge/app/outcome.hpp>

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace paperbridge {

enum class SettingKind {
    Switch,
    Number,
    Choice,
    Text,
    Path,
    Key,
    Https,
    Service,
    CloudBase,
    LocalBase
};

struct Setting {
    std::string_view name;
    SettingKind kind;
    const char* standard; // The value when nothing is set, or null.
    bool masked;          // Shown only on request.
    std::vector<std::string> choices = {};
};

// Every setting that this program reads from config.toml.
[[nodiscard]] std::span<const Setting> settings();
[[nodiscard]] const Setting* findSetting(std::string_view name);
// The environment variable that overrides a setting, or an empty string.
[[nodiscard]] std::string overrideName(const Setting& setting);

// The file that is read, or the one to create if there is none. Empty without a home directory.
[[nodiscard]] std::filesystem::path configPath();
// Says why config.toml cannot be read, with the line but without its text. Empty if it can.
[[nodiscard]] std::string configProblem();

struct SettingValue {
    std::optional<std::string> value;
    const char* source = "default"; // default, file or environment
    bool wrongType = false;         // For example, a quoted number.
};
[[nodiscard]] Outcome<SettingValue> readSetting(const Setting& setting);
// What is wrong with a value, or null.
[[nodiscard]] const char* valueProblem(const Setting& setting, const std::string& value);
// Settings in the file that this program does not read.
[[nodiscard]] Outcome<std::vector<std::string>> unusedSettings();

struct SettingChange {
    std::string_view name;
    std::optional<std::string> value; // Nothing removes the setting.
};
// Saves valid values. Keeps everything else in the file, comments included.
[[nodiscard]] Outcome<void> saveSettings(const std::vector<SettingChange>& changes);

// Null if the address may receive library requests.
[[nodiscard]] const char* zoteroBaseProblem(std::string_view base, bool cloud);
[[nodiscard]] bool isLoopback(std::string_view base);
// Also http, for a service in the user's own network.
[[nodiscard]] bool isServiceAddress(std::string_view url);
[[nodiscard]] bool isHttpsEndpoint(std::string_view url);
[[nodiscard]] bool isZoteroKey(std::string_view key);

} // namespace paperbridge
