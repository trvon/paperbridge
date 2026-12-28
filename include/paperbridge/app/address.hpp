#pragma once
#include <span>

namespace paperbridge {
// Whether an IP address, as 4 or 16 bytes, is on the public internet. False for this computer,
// its network and every special use.
[[nodiscard]] bool publicAddress(std::span<const unsigned char> bytes);
} // namespace paperbridge
