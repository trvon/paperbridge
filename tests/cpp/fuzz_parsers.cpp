#include <paperbridge/app/discovery.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size > 8192)
        size = 8192;

    const std::string_view input(reinterpret_cast<const char*>(data), size);
    const std::string owned(input);

    volatile std::size_t sink = 0;
    sink += paperbridge::normalizedTitle(owned).size();
    sink += paperbridge::normalizedDoi(owned).size();
    sink += paperbridge::foldedTitleWords(input).size();

    if (size >= 4) {
        const std::size_t split = static_cast<std::size_t>(data[0]) % (size + 1);
        const std::size_t split2 = static_cast<std::size_t>(data[1]) % (size + 1);

        paperbridge::SearchRequest req{};
        req.query = owned.substr(0, split);
        req.limit = (static_cast<std::size_t>(data[2]) % 16) + 1;
        req.offset = static_cast<std::size_t>(data[3]) % 4;
        req.snippets = (data[2] & 0x10) != 0;
        if ((data[2] & 0x20) != 0)
            req.authorFilter = owned.substr(split2, std::min<std::size_t>(32, size - split2));
        switch (data[2] & 0x03) {
        case 1:
            req.sortBy = "year-desc";
            break;
        case 2:
            req.sortBy = "year-asc";
            break;
        case 3:
            req.sortBy = "relevance";
            break;
        default:
            break;
        }
        if ((data[3] & 0x40) != 0) {
            req.yearMin = 1990 + static_cast<int>(data[0] % 40);
            req.yearMax = req.yearMin + static_cast<int>(data[1] % 20);
        }

        std::vector<paperbridge::CachedPaper> papers;
        const std::size_t count = (data[3] % 3) + 1;
        papers.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t pos = (split + i * 17) % (size + 1);
            const std::size_t len = std::min<std::size_t>(128, size - pos);
            paperbridge::CachedPaper paper{};
            paper.id = "0123456789ab";
            paper.title = owned.substr(pos, len);
            paper.doi = owned.substr(0, std::min<std::size_t>(64, size));
            paper.fullText = (i & 1) != 0;
            paper.pdf = true;
            paper.hash = std::string(64, 'a');
            paper.bodyMatch = (data[3] & 0x08) != 0;
            paper.bodyScore = static_cast<double>(data[0]) * 0.25;
            paper.authors = {owned.substr(0, std::min<std::size_t>(32, size))};
            paper.year = (i == 0) ? "2024" : owned.substr(0, std::min<std::size_t>(8, size));
            paper.venue = owned.substr(0, std::min<std::size_t>(24, size));
            paper.bodySnippet = owned.substr(pos, std::min<std::size_t>(48, size - pos));
            if ((data[3] & 0x80) != 0)
                paper.titleFolded = paperbridge::foldedTitleWords(paper.title);
            papers.push_back(std::move(paper));
        }

        const auto res = paperbridge::searchCache(req, std::move(papers));
        if (res)
            sink += res->total + res->hits.size();
    }

    (void)sink;
    return 0;
}
