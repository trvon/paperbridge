#include <paperbridge/app/open.hpp>
#include <paperbridge/app/pdf.hpp>
#include <paperbridge/app/platform.hpp>
#include <paperbridge/app/policy.hpp>

namespace paperbridge {
namespace {
using Clock = std::chrono::steady_clock;
constexpr Failure unavailable{
    "pdf_extractor_unavailable",
    "The PDF reader did not start. Check pdftotext in config.toml, or remove it to use the "
    "built-in reader."};
constexpr Failure encrypted{"pdf_extraction_failed",
                            "The PDF is encrypted and needs a password. Store a copy without one."};
constexpr Failure failed{"pdf_extraction_failed",
                         "No readable PDF text. Check the document or supply indexed text."};
constexpr Failure oversized{"pdf_too_large",
                            "Use a PDF up to 64 MiB with at most 4 MiB of extracted text."};

Outcome<std::string> runExtractor(const std::string& program, std::string_view bytes,
                                  const std::stop_token& stop, Clock::time_point deadline) {
    // Page breaks stay in the text as form feeds. Quotes use them for page numbers.
    auto worker =
        platform::runWorker(program,
                            program.empty() ? std::vector<std::string>{kPdfText}
                                            : std::vector<std::string>{"-enc", "UTF-8", "-", "-"},
                            bytes, 4 * 1024 * 1024, stop, deadline);
    using enum platform::Worker::End;
    switch (worker.end) {
        case Cancelled:
            return std::unexpected(kCancelled);
        case TimedOut:
            return std::unexpected(kTimeout);
        case NotStarted:
            return std::unexpected(unavailable);
        case TooLarge:
            return std::unexpected(oversized);
        case Broken:
            return std::unexpected(failed);
        case Exited:
            break;
    }
    if (worker.status == kPdfEncrypted)
        return std::unexpected(encrypted);
    auto& output = worker.output;
    output.resize(output.find_last_not_of(" \t\n\r\f") + 1);
    if (worker.status != 0 || !worker.tookAll || output.empty())
        return std::unexpected(failed);
    // Validate the complete output even for requests that only read headings.
    auto checked = readPage(output, 0, 1, stop);
    if (stop.stop_requested())
        return std::unexpected(kCancelled);
    if (Clock::now() >= deadline)
        return std::unexpected(kTimeout);
    if (!checked || output.contains('\0'))
        return std::unexpected(failed);
    return output;
}

} // namespace

Outcome<std::string> extractPdf(std::string_view bytes, std::stop_token stop,
                                Clock::time_point deadline) {
    if (stop.stop_requested())
        return std::unexpected(kCancelled);
    if (Clock::now() >= deadline)
        return std::unexpected(kTimeout);
    if (bytes.size() > 64 * 1024 * 1024)
        return std::unexpected(oversized);
    if (!bytes.starts_with("%PDF-"))
        return std::unexpected(failed);
    const auto program = pdfExtractor();
    auto primary = runExtractor(program, bytes, stop, deadline);
    if (primary || !program.empty())
        return primary;
    const std::string_view code = primary.error().code;
    if (code != "pdf_extraction_failed" || stop.stop_requested() || Clock::now() >= deadline)
        return primary;
    const auto fallbackProgram = platform::findProgram("pdftotext");
    if (fallbackProgram.empty())
        return primary;
    auto fallback = runExtractor(fallbackProgram.string(), bytes, stop, deadline);
    if (fallback)
        return fallback;
    const std::string_view fbCode = fallback.error().code;
    if (fbCode == "cancelled" || fbCode == "timeout" || fbCode == "pdf_too_large")
        return fallback;
    return primary;
}
} // namespace paperbridge
