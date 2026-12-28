#include <nlohmann/json.hpp>
#include <algorithm>
#include <ranges>
#include <paperbridge/app/research.hpp>

namespace paperbridge {
namespace {
std::string slug(std::string_view title) {
    std::string result;
    bool separator = false;
    for (char c : title) {
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            if (result.size() + 1 + separator > 64)
                break;
            if (separator)
                result += '-';
            result += c;
            separator = false;
        } else
            separator = !result.empty();
    }
    return result.empty() ? "paper" : result;
}

std::string line(std::string value) {
    for (char& c : value)
        if (static_cast<unsigned char>(c) < 32)
            c = ' ';
    return value;
}
} // namespace

Outcome<nlohmann::json> skillScaffold(const nlohmann::json& tree, std::stop_token stop) {
    using Json = nlohmann::json;
    const auto& meta = tree.at("metadata");
    auto title = line(meta.at("title").get<std::string>());
    auto name = slug(title);
    auto description = line(meta.value("abstract", ""));
    if (description.empty())
        description = "Use when applying the methods or findings of \"" + title + "\".";
    auto summary = readPage(description, 0, 1024, stop);
    if (!summary)
        return std::unexpected(kCancelled);
    description = std::move(summary->content);
    std::string md = "---\nname: " + name + "\ndescription: " + Json(description).dump() +
                     "\n---\n\n# " + title + "\n\n";
    const auto kind = tree.at("source").at("kind").get<std::string>();
    md += "<!-- source: " + kind +
          (kind == "grobid"               ? " — parsed sections and references"
           : kind == "paperseed_fulltext" ? " — cached text with heuristic sectioning"
                                          : " — verify against the original paper") +
          " -->\n";
    auto append = [&](std::string_view heading,
                      std::initializer_list<std::string_view> kinds) -> bool {
        bool started = false;
        for (const auto& section : tree.at("sections")) {
            if (stop.stop_requested())
                return false;
            const auto& type = section.at("kind").get_ref<const std::string&>();
            const auto& text = section.at("text").get_ref<const std::string&>();
            if (text.empty() || std::ranges::find(kinds, std::string_view(type)) == kinds.end())
                continue;
            if (!started)
                md += "\n## " + std::string(heading) + "\n";
            started = true;
            md += "\n" + line(text) + "\n";
        }
        return true;
    };
    const auto& sections = tree.at("sections");
    const auto abstract = meta.value("abstract", "");
    if (!abstract.empty() && !std::ranges::any_of(sections, [](const Json& section) {
            return section.at("kind") == "abstract";
        }))
        md += "\n## When to use\n\n" + line(abstract) + "\n";
    if (!append("When to use", {"abstract"}) ||
        !append("Method", {"method", "design", "implementation"}) ||
        !append("Evaluation", {"evaluation", "results"}) ||
        !append("Limitations", {"limitations"}) || !append("Key references", {"references"}))
        return std::unexpected(kCancelled);
    if (const auto works = tree.value("references", Json::array()); !works.empty()) {
        md += "\n## Key references\n\n";
        for (const auto& work : works | std::views::take(20)) {
            const auto year = work.value("year", ""), doi = work.value("doi", "");
            md += "- " + line(work.value("title", work.value("raw", ""))) +
                  (year.empty() ? "" : " (" + year + ")") +
                  (doi.empty() ? "" : " doi:" + line(doi)) + "\n";
        }
    }
    return Json{{"name", name}, {"description", description}, {"markdown", std::move(md)}};
}
} // namespace paperbridge
