#pragma once
#include <chrono>
#include <stop_token>
#include <string>
#include <string_view>
#include <paperbridge/app/outcome.hpp>

namespace paperbridge {
// Runs the configured pdftotext, or this program again with kPdfText. PDFs are untrusted, so a
// crash or a hang in the parser must not reach the caller.
[[nodiscard]] Outcome<std::string> extractPdf(std::string_view bytes, std::stop_token stop,
                                              std::chrono::steady_clock::time_point deadline);
// The child side: reads a PDF on stdin and writes its text. Returns the exit status.
inline constexpr const char* kPdfText = "__pdf-text";
inline constexpr int kPdfEncrypted = 3;
[[nodiscard]] int writePdfText();
} // namespace paperbridge
