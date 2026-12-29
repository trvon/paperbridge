#pragma once
#include <toml++/toml.hpp>
#include <expected>

namespace paperbridge {
// An empty table if there is no file.
[[nodiscard]] std::expected<toml::table, const char*> readConfig();
} // namespace paperbridge
