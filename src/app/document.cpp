#include <algorithm>
#include <charconv>
#include <map>
#include <optional>
#include <set>
#include <paperbridge/app/document.hpp>

namespace paperbridge {
namespace {
std::optional<Chapter> heading(std::string_view line, std::size_t start, std::size_t end) {
    if (line.size() > 512)
        return {};
    line.remove_prefix(std::min(line.size(), line.find_first_not_of(" \t#")));
    constexpr std::string_view prefix = "chapter";
    if (line.size() <= prefix.size() || !std::string_view(" \t").contains(line[prefix.size()]))
        return {};
    for (size_t i = 0; i < prefix.size(); ++i)
        if ((line[i] | 32) != prefix[i])
            return {};
    line.remove_prefix(prefix.size());
    line.remove_prefix(std::min(line.size(), line.find_first_not_of(" \t")));
    unsigned number = 0;
    const auto [ptr, ec] = std::from_chars(line.data(), line.data() + line.size(), number);
    if (ec != std::errc{} || !number)
        return {};
    line.remove_prefix(ptr - line.data());
    if (!line.empty() && !std::string_view(" \t:.-\r").contains(line.front()))
        return {};
    line.remove_prefix(std::min(line.size(), line.find_first_not_of(" \t:.-")));
    auto title = line.substr(0, line.find_last_not_of(" \t\r") + 1);
    return Chapter{number, title.empty() ? "Chapter " + std::to_string(number) : std::string(title),
                   start, end};
}
} // namespace

Outcome<std::vector<Chapter>> chapters(std::string_view text, std::stop_token stop) {
    std::vector<Chapter> result;
    std::set<unsigned> seen;
    for (size_t start = 0; start < text.size();) {
        if (stop.stop_requested())
            return std::unexpected(kCancelled);
        const auto end = text.find('\n', start);
        if (auto item = heading(text.substr(start, end - start), start, text.size())) {
            if (!seen.insert(item->number).second)
                return std::unexpected(
                    Failure{"invalid_input", "Duplicate chapter number. Read fulltext instead."});
            if (result.size() >= 256)
                return std::unexpected(
                    Failure{"invalid_input", "Too many chapter headings. Read fulltext instead."});
            if (!result.empty())
                result.back().end = start;
            result.push_back(std::move(*item));
        }
        if (end == text.npos)
            break;
        start = end + 1;
    }
    return result;
}
Outcome<Selection> parseSelector(std::string_view path) {
    constexpr Failure invalid{
        "invalid_input", "Use a structure selector such as metadata.title or sections[0].text."};
    if (path.size() > 128)
        return std::unexpected(invalid);
    static const std::map<std::string_view, Field> roots = {{"", Field::Outline},
                                                            {"metadata", Field::Metadata},
                                                            {"metadata.title", Field::Title},
                                                            {"metadata.doi", Field::Doi},
                                                            {"metadata.abstract", Field::Abstract},
                                                            {"metadata.year", Field::Year},
                                                            {"metadata.authors", Field::Authors},
                                                            {"source", Field::Source},
                                                            {"source.kind", Field::Origin},
                                                            {"item_key", Field::Item},
                                                            {"attachment_key", Field::Attachment},
                                                            {"sections", Field::Sections}};
    if (auto it = roots.find(path); it != roots.end())
        return Selection{it->second};
    if (path.starts_with("references") || path.starts_with("figures"))
        return Selection{Field::Detail};
    bool author = path.starts_with("metadata.authors[");
    if (!author && !path.starts_with("sections["))
        return std::unexpected(invalid);
    path.remove_prefix(author ? 17 : 9);
    size_t index{};
    auto [ptr, ec] = std::from_chars(path.data(), path.data() + path.size(), index);
    if (ec != std::errc{} || ptr == path.data() + path.size() || *ptr != ']')
        return std::unexpected(invalid);
    path.remove_prefix(ptr - path.data() + 1);
    if (author) {
        if (!path.empty())
            return std::unexpected(invalid);
        return Selection{Field::Authors, index};
    }
    static const std::map<std::string_view, Field> fields = {
        {"", Field::Section},   {".heading", Field::Heading}, {".id", Field::Id},
        {".kind", Field::Kind}, {".level", Field::Level},     {".text", Field::Text}};
    if (auto it = fields.find(path); it != fields.end())
        return Selection{it->second, index};
    return std::unexpected(invalid);
}

namespace {
std::string_view trim(std::string_view s) {
    constexpr auto spaces = " \t\r\n";
    s.remove_prefix(std::min(s.size(), s.find_first_not_of(spaces)));
    return s.substr(0, s.find_last_not_of(spaces) + 1);
}
} // namespace

std::string_view sectionKind(std::string_view line) {
    if (line.size() > 128)
        return {};
    line = trim(line);
    line.remove_prefix(std::min(line.size(), line.find_first_not_of("#0123456789. \t")));
    if (line.ends_with(':'))
        line.remove_suffix(1);
    std::string name(line);
    for (auto& c : name)
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    static const std::map<std::string_view, std::string_view> known = {
        {"abstract", "abstract"},      {"introduction", "introduction"},
        {"background", "background"},  {"related work", "related_work"},
        {"design", "design"},          {"method", "method"},
        {"methods", "method"},         {"methodology", "method"},
        {"evaluation", "evaluation"},  {"results", "results"},
        {"discussion", "discussion"},  {"conclusion", "conclusion"},
        {"conclusions", "conclusion"}, {"references", "references"},
        {"appendix", "appendix"},      {"implementation", "implementation"},
        {"limitations", "limitations"}};
    auto it = known.find(name);
    return it == known.end() ? std::string_view{} : it->second;
}

Outcome<std::vector<Section>> extractSections(std::string_view text, std::stop_token stop) {
    std::vector<Section> sections;
    std::map<std::string, size_t> counts;
    size_t start = 0;
    std::string kind = "body";
    auto emit = [&](size_t end) {
        auto body = trim(text.substr(start, end - start));
        if (body.empty() && kind == "body")
            return;
        auto title = kind;
        title.front() -= 'a' - 'A';
        std::ranges::replace(title, '_', ' ');
        auto n = ++counts[kind];
        sections.push_back({title, n == 1 ? kind : kind + "-" + std::to_string(n),
                            kind == "body" ? "other" : kind, body, 1});
    };
    for (size_t pos = 0; pos < text.size();) {
        if (stop.stop_requested())
            return std::unexpected(kCancelled);
        const auto end = text.find('\n', pos);
        const auto next = end == text.npos ? text.size() : end + 1;
        if (auto name = sectionKind(text.substr(pos, end - pos)); !name.empty()) {
            emit(pos);
            if (sections.size() >= 256)
                return std::unexpected(
                    Failure{"invalid_input", "Too many sections. Read fulltext instead."});
            start = next;
            kind = name;
        }
        pos = next;
    }
    emit(text.size());
    return sections;
}
} // namespace paperbridge
