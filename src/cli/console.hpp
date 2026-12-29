#pragma once
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>
#include <paperbridge/app/outcome.hpp>

namespace paperbridge::console {
// Sets the help command to suggest after invalid input.
void suggest(std::string help);
// The wire name of a search source or its alias, or an empty string.
[[nodiscard]] std::string sourceName(std::string_view name);
// Prints an error on stderr with commands to try next. Returns the exit status.
int report(const Failure& failure, bool json);
// Prints a usage error. Returns exit status 2.
int usage(const std::string& reason, bool json, const std::string& help);
// Prints a result as JSON, or as indented text for people.
void print(const nlohmann::json& value, bool json);
// Rewrites commands of the Rust release to their current form.
[[nodiscard]] std::vector<std::string> currentRoute(std::vector<std::string> words);
// Sets the open_paper argument that fits an identifier. Returns false if none does.
[[nodiscard]] bool identify(const std::string& id, nlohmann::json& args);
} // namespace paperbridge::console
