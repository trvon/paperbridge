#pragma once

#include <expected>

namespace paperbridge {

struct Failure {
    const char* code;
    const char* reason;
};

inline constexpr Failure kCancelled{"cancelled", "Request cancelled."};
inline constexpr Failure kTimeout{
    "timeout", "Request timed out. Narrow the query or increase the time budget."};

template <typename T> using Outcome = std::expected<T, Failure>;

} // namespace paperbridge
