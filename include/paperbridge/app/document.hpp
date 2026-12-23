#pragma once
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>
#include <paperbridge/app/outcome.hpp>

namespace paperbridge {
struct Chapter {
    unsigned number;
    std::string title;
    std::size_t start, end;
};
[[nodiscard]] Outcome<std::vector<Chapter>> chapters(std::string_view text, std::stop_token stop);
// Text views borrow the caller's UTF-8 document, not the parsed heading buffer.
struct Section {
    std::string heading, id, kind;
    std::string_view text;
};
enum class Field {
    Outline,
    Metadata,
    Title,
    Doi,
    Abstract,
    Authors,
    Year,
    Source,
    Origin,
    Item,
    Attachment,
    Sections,
    Section,
    Heading,
    Id,
    Kind,
    Level,
    Text
};
struct Selection {
    Field field;
    std::optional<std::size_t> index{};
};
[[nodiscard]] Outcome<Selection> parseSelector(std::string_view path);
[[nodiscard]] Outcome<std::vector<Section>> extractSections(std::string_view text,
                                                            std::stop_token stop);
} // namespace paperbridge
