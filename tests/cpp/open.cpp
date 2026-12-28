#include <paperbridge/app/address.hpp>
#include <paperbridge/app/discovery.hpp>
#include <paperbridge/app/document.hpp>
#include <paperbridge/app/open.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace paperbridge;

constexpr Capability kCache[] = {{Source::Paperseed, View::Metadata},
                                 {Source::Paperseed, View::Fulltext}};
constexpr std::string_view kId = "64cb51ec4e8d";

TEST_CASE("Only public addresses may serve a PDF") {
    using Bytes = std::vector<unsigned char>;
    for (const auto& v4 : {Bytes{8, 8, 8, 8}, Bytes{100, 63, 0, 1}, Bytes{172, 32, 0, 1},
                           Bytes{192, 0, 66, 1}, Bytes{223, 255, 255, 1}})
        CHECK(publicAddress(v4));
    for (const auto& v4 :
         {Bytes{0, 0, 0, 0}, Bytes{10, 1, 1, 1}, Bytes{127, 0, 0, 1}, Bytes{100, 64, 0, 1},
          Bytes{169, 254, 169, 254}, Bytes{172, 16, 0, 1}, Bytes{172, 31, 0, 1},
          Bytes{192, 168, 1, 1}, Bytes{192, 0, 0, 1}, Bytes{198, 19, 0, 1}, Bytes{224, 0, 0, 1},
          Bytes{255, 255, 255, 255}, Bytes{8, 8, 8}, Bytes{}})
        CHECK_FALSE(publicAddress(v4));
    auto v6 = [](std::initializer_list<unsigned char> start) {
        Bytes bytes(start);
        bytes.resize(16);
        return bytes;
    };
    CHECK(publicAddress(v6({0x26, 0x06, 0x47, 0x00})));
    CHECK(publicAddress(v6({0x20, 0x01, 0x48, 0x60})));
    // Loopback, mapped, private, link-local, 6to4, Teredo and multicast.
    auto loopback = v6({});
    loopback.back() = 1;
    CHECK_FALSE(publicAddress(loopback));
    auto mapped = v6({});
    mapped[10] = mapped[11] = 0xff, mapped[12] = 8;
    CHECK_FALSE(publicAddress(mapped));
    for (const auto& start : {v6({0xfd}), v6({0xfe, 0x80}), v6({0x20, 0x02, 10, 0}),
                              v6({0x20, 0x01, 0, 0}), v6({0xff, 0x02})})
        CHECK_FALSE(publicAddress(start));
}

TEST_CASE("Structure selectors and section extraction are bounded") {
    auto selection = parseSelector("sections[12].text");
    REQUIRE(selection);
    CHECK(selection->field == Field::Text);
    CHECK(selection->index == 12);
    CHECK_FALSE(parseSelector("sections[1].text.more"));
    CHECK_FALSE(parseSelector("sections[1x]"));
    std::stop_source stop;
    stop.request_stop();
    auto cancelled = extractSections("Abstract\nStudy", stop.get_token());
    REQUIRE_FALSE(cancelled);
    CHECK(std::string_view(cancelled.error().code) == "cancelled");
    std::string text;
    for (size_t i = 0; i < 257; ++i)
        text += "Results\nTest.\n";
    CHECK_FALSE(extractSections(text, {}));
}

TEST_CASE("Chapter detection bounds and cancellation") {
    std::stop_source stop;
    stop.request_stop();
    auto cancelled = chapters("Chapter 1: Water", stop.get_token());
    REQUIRE_FALSE(cancelled);
    CHECK(std::string_view(cancelled.error().code) == "cancelled");
    CHECK_FALSE(chapters("Chapter 1: Intro\nChapter 1: Duplicate", {}));
    std::string book;
    for (unsigned i = 1; i <= 256; ++i)
        book += "Chapter " + std::to_string(i) + ": Water\r\n";
    auto index = chapters(book, {});
    REQUIRE(index);
    CHECK(index->size() == 256);
    CHECK(index->back().end == book.size());
    CHECK_FALSE(chapters(book + "Chapter 257: Overflow", {}));
}

TEST_CASE("Cancelled local operations discard partial work") {
    std::stop_source source;
    source.request_stop();
    SearchRequest request{.query = "ecology", .stop = source.get_token()};
    auto hits = searchCache(request, {{std::string(kId), "Ecology", "", false, false, ""}});
    REQUIRE_FALSE(hits);
    CHECK(hits.error() == SearchError::Cancelled);
    auto plan = planOpen({.hitId = {}, .paperId = kId, .view = View::Fulltext}, kCache);
    REQUIRE(plan);
    auto page = readPage("Café", *plan, source.get_token());
    REQUIRE_FALSE(page);
    CHECK(page.error() == OpenError::Cancelled);
}

TEST_CASE("Open owns the resolved ID after transport input expires") {
    auto plan = [] {
        std::string hit = "paperseed:64cb51ec4e8d";
        return planOpen({.hitId = hit, .paperId = {}}, kCache);
    }();
    REQUIRE(plan);
    CHECK(plan->source == Source::Paperseed);
    CHECK(plan->id == kId);
    CHECK(plan->view == View::Metadata);
    CHECK(plan->maxChars == 8000);
    CHECK(plan->offset == 0);
}

TEST_CASE("Missing, malformed and conflicting identifiers are rejected before routing") {
    for (auto hit : {"", "paperseed:", "paperseed:../file", "paperseed:abc def", "unknown:64"}) {
        CHECK(planOpen({.hitId = hit, .paperId = {}}, {}) == std::unexpected(OpenError::InvalidId));
    }
    CHECK(planOpen({.hitId = "paperseed:64cb51ec4e8d", .paperId = kId}, kCache) ==
          std::unexpected(OpenError::InvalidId));
}

TEST_CASE("A provider may expose metadata without acquisition") {
    constexpr Capability catalog[] = {{Source::Paperseed, View::Metadata}};
    OpenRequest request{.hitId = {}, .paperId = kId, .view = View::Fulltext};
    CHECK(planOpen(request, catalog) == std::unexpected(OpenError::ViewUnavailable));
    CHECK(planOpen(request, {}) == std::unexpected(OpenError::SourceUnavailable));
    auto plan = planOpen(request, kCache);
    REQUIRE(plan);
    CHECK(plan->id == kId);
    CHECK(plan->view == View::Fulltext);
}

TEST_CASE("A research hash cannot fall back to a cache entry") {
    const std::string hit = "research:" + std::string(64, 'a');
    OpenRequest request{.hitId = hit, .paperId = {}};
    CHECK(planOpen(request, kCache) == std::unexpected(OpenError::SourceUnavailable));
    constexpr Capability workspace[] = {{Source::Research, View::Metadata}};
    auto plan = planOpen(request, workspace);
    REQUIRE(plan);
    CHECK(plan->source == Source::Research);
}

TEST_CASE("Content budgets are bounded without silently clamping") {
    OpenRequest request{.hitId = {}, .paperId = kId, .view = View::Fulltext};
    for (auto limit : {0U, 32001U}) {
        request.maxChars = limit;
        CHECK(planOpen(request, kCache) == std::unexpected(OpenError::InvalidBudget));
    }
    for (auto limit : {1U, 32000U}) {
        request.maxChars = limit;
        auto plan = planOpen(request, kCache);
        REQUIRE(plan);
        CHECK(plan->maxChars == limit);
    }
}

TEST_CASE("Rust fixture continuation counts characters but resumes at a byte boundary") {
    constexpr std::string_view text = "Café ecology research. River ecology study.\n";
    OpenPlan plan{Source::Paperseed, std::string(kId), View::Fulltext, 4, 0};
    auto first = readPage(text, plan);
    REQUIRE(first);
    CHECK(first->content == "Café");
    CHECK(first->totalChars == 44);
    REQUIRE(first->nextOffset == 5);
    plan.offset = *first->nextOffset;
    plan.maxChars = 8000;
    auto rest = readPage(text, plan);
    REQUIRE(rest);
    CHECK(first->content + rest->content == text);
    CHECK_FALSE(rest->nextOffset);
    for (auto offset : {4U, 46U}) {
        plan.offset = offset;
        CHECK(readPage(text, plan) == std::unexpected(OpenError::InvalidOffset));
    }
}

TEST_CASE("Paging validates the entire UTF-8 input and never splits a scalar") {
    OpenPlan plan{Source::Paperseed, std::string(kId), View::Fulltext, 1, 0};
    auto page = readPage("🌊a", plan);
    REQUIRE(page);
    CHECK(page->returnedChars == 1);
    CHECK(page->nextOffset == 4);
    CHECK(readPage("a\xff", plan) == std::unexpected(OpenError::InvalidText));
    auto empty = readPage("", plan);
    REQUIRE(empty);
    CHECK(empty->content.empty());
    CHECK_FALSE(empty->nextOffset);
}

TEST_CASE("Block counting agrees with a character-by-character count at every offset") {
    // Runs of 0 to 17 ASCII bytes put each wide character at every word position.
    std::string text;
    for (std::size_t run = 0; run < 18; ++run)
        text += std::string(run, 'a') + (run % 3 == 0 ? "é" : run % 3 == 1 ? "漢" : "🌊");
    text += std::string(40, 'z');
    auto starts = [](char c) { return (static_cast<unsigned char>(c) & 0xc0) != 0x80; };
    const auto total = static_cast<std::size_t>(std::ranges::count_if(text, starts));
    for (std::size_t offset = 0; offset <= text.size(); ++offset)
        for (std::size_t limit : {1UZ, 7UZ, 8UZ, 9UZ, 64UZ, 32000UZ}) {
            const auto page = readPage(text, offset, limit, {});
            if (offset < text.size() && !starts(text[offset])) {
                REQUIRE(page == std::unexpected(OpenError::InvalidOffset));
                continue;
            }
            auto end = offset;
            std::size_t returned = 0;
            while (end < text.size() && returned < limit) {
                ++returned;
                while (++end < text.size() && !starts(text[end])) {
                }
            }
            REQUIRE(page);
            REQUIRE(page->totalChars == total);
            REQUIRE(page->returnedChars == returned);
            REQUIRE(page->content == std::string_view(text).substr(offset, end - offset));
            REQUIRE(page->nextOffset.has_value() == (end < text.size()));
        }
    // Damage after the page, and past the first cancellation interval, still counts.
    std::string damaged(200000, 'a');
    for (std::size_t at : {9UZ, 65535UZ, 65536UZ, 199999UZ}) {
        auto copy = damaged;
        copy[at] = '\xff';
        CHECK(readPage(copy, 0, 4, {}) == std::unexpected(OpenError::InvalidText));
    }
}

} // namespace
