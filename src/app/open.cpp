#include <paperbridge/app/open.hpp>

#include <utf8proc.h>

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace paperbridge {
namespace {
constexpr bool validBudget(std::size_t limit) {
    return limit > 0 && limit <= 32000;
}

// Length of the leading ASCII run, in whole words. Each byte is one character.
std::size_t asciiRun(std::string_view text) {
    constexpr std::uint64_t kHighBits = 0x8080808080808080;
    std::size_t pos = 0;
    for (std::uint64_t word; text.size() - pos >= sizeof(word); pos += sizeof(word)) {
        std::memcpy(&word, text.data() + pos, sizeof(word));
        if (word & kHighBits)
            break;
    }
    return pos;
}
} // namespace

Result<OpenPlan> planOpen(OpenRequest request, std::span<const Capability> available) {
    if (request.hitId.empty() == request.paperId.empty()) {
        return std::unexpected(OpenError::InvalidId);
    }
    auto source = Source::Paperseed;
    auto id = request.paperId;
    if (!request.hitId.empty()) {
        const auto separator = request.hitId.find(':');
        const auto prefix = request.hitId.substr(0, separator);
        if (separator == std::string_view::npos ||
            (prefix != "paperseed" && prefix != "research")) {
            return std::unexpected(OpenError::InvalidId);
        }
        source = prefix == "research" ? Source::Research : Source::Paperseed;
        id = request.hitId.substr(separator + 1);
    }
    const auto length = source == Source::Paperseed ? 12U : 64U;
    if (id.size() != length || id.find_first_not_of("0123456789abcdef") != std::string_view::npos) {
        return std::unexpected(OpenError::InvalidId);
    }
    if (!validBudget(request.maxChars)) {
        return std::unexpected(OpenError::InvalidBudget);
    }
    auto error = OpenError::SourceUnavailable;
    for (const auto& capability : available) {
        if (capability.source != source) {
            continue;
        }
        if (capability.view == request.view) {
            return OpenPlan{source, std::string(id), request.view, request.maxChars,
                            request.offset};
        }
        error = OpenError::ViewUnavailable;
    }
    return std::unexpected(error);
}

Result<TextPage> readPage(std::string_view text, const OpenPlan& plan, std::stop_token stop) {
    return readPage(text, plan.offset, plan.maxChars, stop);
}

Result<TextPage> readPage(std::string_view text, std::size_t offset, std::size_t maxChars,
                          std::stop_token stop) {
    if (!validBudget(maxChars)) {
        return std::unexpected(OpenError::InvalidBudget);
    }
    if (offset > text.size()) {
        return std::unexpected(OpenError::InvalidOffset);
    }
    TextPage page{};
    auto end = offset;
    constexpr std::size_t kStopInterval = 65536;
    std::size_t nextCheck = 0;
    for (std::size_t pos = 0; pos < text.size();) {
        if (pos >= nextCheck) {
            if (stop.stop_requested())
                return std::unexpected(OpenError::Cancelled);
            nextCheck = pos + kStopInterval;
        }
        // Outside the page only the character count matters.
        if (pos < offset || page.returnedChars == maxChars) {
            const auto stretch = pos < offset ? std::min(offset, nextCheck) : nextCheck;
            if (const auto run = asciiRun(text.substr(pos, stretch - pos))) {
                page.totalChars += run;
                pos += run;
                continue;
            }
        }
        utf8proc_int32_t scalar;
        const auto width =
            utf8proc_iterate(reinterpret_cast<const utf8proc_uint8_t*>(text.data() + pos),
                             static_cast<utf8proc_ssize_t>(text.size() - pos), &scalar);
        if (width <= 0) {
            return std::unexpected(OpenError::InvalidText);
        }
        const auto next = pos + static_cast<std::size_t>(width);
        if (pos < offset && next > offset) {
            return std::unexpected(OpenError::InvalidOffset);
        }
        if (pos >= offset && page.returnedChars < maxChars) {
            end = next;
            ++page.returnedChars;
        }
        ++page.totalChars;
        pos = next;
    }
    page.content = text.substr(offset, end - offset);
    if (end < text.size()) {
        page.nextOffset = end;
    }
    return page;
}

} // namespace paperbridge
