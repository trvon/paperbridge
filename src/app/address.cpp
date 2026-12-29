#include <paperbridge/app/address.hpp>

namespace paperbridge {
bool publicAddress(std::span<const unsigned char> bytes) {
    if (bytes.size() == 4) {
        const unsigned a = bytes[0], b = bytes[1], c = bytes[2];
        return a != 0 && a != 10 && a != 127 && a < 224 && !(a == 100 && b >= 64 && b < 128) &&
               !(a == 169 && b == 254) && !(a == 172 && b >= 16 && b < 32) &&
               !(a == 192 && (b == 168 || (b == 0 && c == 0))) &&
               !(a == 198 && (b == 18 || b == 19));
    }
    if (bytes.size() != 16)
        return false;
    // Only 2000::/3 is public. In it, 6to4 and Teredo carry an address of the older kind.
    const bool translated =
        bytes[0] == 0x20 && ((bytes[1] == 0x02) || (bytes[1] == 0x01 && !bytes[2] && !bytes[3]));
    return (bytes[0] & 0xe0) == 0x20 && !translated;
}
} // namespace paperbridge
