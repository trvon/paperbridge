// Optional stdin filter. Built separately, never linked into paperbridge-cpp.
#include <nlohmann/json.hpp>
#include <simeon/bm25.hpp>

#include <algorithm>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

int main() try {
    using Json = nlohmann::json;
    auto page = Json::parse(std::cin);
    auto& hits = page.at("hits");
    if (page.at("ranking") != "rrf_60" || page.at("offset") != 0 || page.at("has_more") != false ||
        !hits.is_array() || hits.size() > 50 || hits.size() != page.at("total_count")) {
        std::cerr << "Pipe a complete mixed search with --per-source 25 --limit 50.\n";
        return 1;
    }
    if (!hits.empty()) {
        simeon::Bm25Index titles;
        for (const auto& hit : hits) {
            titles.add_doc(hit.at("title").get_ref<const std::string&>());
        }
        titles.finalize();
        std::vector<float> scores(hits.size());
        titles.score(page.at("query").get_ref<const std::string&>(), scores);
        for (std::size_t i = 0; i < hits.size(); ++i) {
            hits[i]["bm25_score"] = scores[i];
        }
        std::stable_sort(hits.begin(), hits.end(), [](const Json& a, const Json& b) {
            return a.at("bm25_score") > b.at("bm25_score");
        });
    }
    page["ranking"] = "simeon_title_bm25";
    std::cout << page << '\n';
    return 0;
} catch (const std::exception&) {
    std::cerr << "Cannot rank this window. Supply a mixed search JSON response.\n";
    return 1;
}
