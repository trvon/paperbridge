#include <paperbridge/app/vox.hpp>

#include <algorithm>
#include <utf8proc.h>

namespace paperbridge {
namespace {
bool space(utf8proc_int32_t c) {
    const auto category = utf8proc_category(c);
    return (c >= 9 && c <= 13) || c == 0x85 || category == UTF8PROC_CATEGORY_ZS ||
           category == UTF8PROC_CATEGORY_ZL || category == UTF8PROC_CATEGORY_ZP;
}
} // namespace

Outcome<std::vector<std::string>> voxChunks(std::string_view text, std::size_t maxChars,
                                            std::stop_token stop) {
    const auto limit = std::max<std::size_t>(1, maxChars);
    std::vector<std::string> chunks;
    std::string sentence;
    // Each start is a byte offset for one Unicode scalar in this sentence.
    std::vector<std::size_t> starts;
    std::size_t packed = 0;
    bool gap = false;
    auto append = [&](std::string_view scalar) {
        starts.push_back(sentence.size());
        sentence += scalar;
    };
    auto finish = [&] {
        const auto length = starts.size();
        if (!length)
            return;
        if (length <= limit) {
            if (packed && packed + 1 + length <= limit) {
                chunks.back() += ' ';
                chunks.back() += sentence;
                packed += 1 + length;
            } else {
                chunks.push_back(sentence);
                packed = length;
            }
        } else {
            // Overlong sentences stand alone, preferring spaces to hard splits.
            packed = 0;
            starts.push_back(sentence.size());
            for (std::size_t first = 0; first < length;) {
                if (stop.stop_requested())
                    break;
                auto end = std::min(first + limit, length);
                if (end < length) {
                    auto split = end;
                    while (split > first && sentence[starts[split]] != ' ')
                        --split;
                    if (split > first)
                        end = split;
                }
                chunks.emplace_back(sentence, starts[first], starts[end] - starts[first]);
                first = end;
                if (first < length && sentence[starts[first]] == ' ')
                    ++first;
            }
        }
        sentence.clear();
        starts.clear();
    };
    while (!text.empty()) {
        if (stop.stop_requested())
            return std::unexpected(kCancelled);
        utf8proc_int32_t c;
        const auto width = utf8proc_iterate(reinterpret_cast<const utf8proc_uint8_t*>(text.data()),
                                            static_cast<utf8proc_ssize_t>(text.size()), &c);
        if (width <= 0)
            return std::unexpected(Failure{"invalid_input", "Expected UTF-8 text."});
        if (space(c)) {
            gap = !sentence.empty();
        } else {
            if (gap)
                append(" ");
            gap = false;
            append(text.substr(0, width));
            if (c == '.' || c == '!' || c == '?' || c == ';')
                finish();
        }
        text.remove_prefix(width);
    }
    finish();
    if (stop.stop_requested())
        return std::unexpected(kCancelled);
    return chunks;
}
} // namespace paperbridge
