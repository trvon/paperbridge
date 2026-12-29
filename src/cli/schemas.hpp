#pragma once
#include <nlohmann/json_fwd.hpp>
#include <string_view>

namespace paperbridge::schema {
// Descriptor from the public contract. Callers declare their differences on it.
[[nodiscard]] nlohmann::json tool(std::string_view name);
// Checks the keywords the contract uses. References resolve against root.
[[nodiscard]] bool accepts(const nlohmann::json& value, const nlohmann::json& spec,
                           const nlohmann::json& root);
} // namespace paperbridge::schema
