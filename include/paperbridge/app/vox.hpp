#pragma once

#include <stop_token>
#include <string>
#include <string_view>
#include <vector>
#include <paperbridge/app/outcome.hpp>

namespace paperbridge {
[[nodiscard]] Outcome<std::vector<std::string>>
voxChunks(std::string_view text, std::size_t maxChars = 1200, std::stop_token stop = {});
} // namespace paperbridge
