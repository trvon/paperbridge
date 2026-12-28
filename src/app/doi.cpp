#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <future>
#include <iomanip>
#include <sstream>
#include <paperbridge/app/discovery.hpp>
#include <paperbridge/app/policy.hpp>
#include <paperbridge/app/providers.hpp>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
constexpr Failure malformed{"invalid_response", "Expected a matching Crossref work."};

std::string field(const Json& row, const char* key) {
    auto it = row.find(key);
    if (it == row.end())
        return {};
    const auto& value = it->is_array() && !it->empty() ? it->front() : *it;
    return value.is_string() ? value.get<std::string>() : std::string{};
}
void put(Json& result, const char* key, std::string value) {
    if (!value.empty())
        result[key] = std::move(value);
}
std::string date(const Json& row, const char* key) {
    if (!row.contains(key) || !row.at(key).contains("date-parts"))
        return {};
    const auto& parts = row.at(key).at("date-parts");
    if (!parts.is_array() || parts.empty() || !parts.front().is_array())
        return {};
    std::ostringstream out;
    unsigned index = 0;
    for (const auto& part : parts.front()) {
        if (index == 3 || !part.is_number_unsigned())
            break;
        if (index)
            out << '-';
        out << std::setw(index ? 2 : 4) << std::setfill('0') << part.get<unsigned>();
        ++index;
    }
    return out.str();
}
std::string clipped(std::string value) {
    unsigned count = 0;
    for (size_t i = 0; i < value.size(); ++i) {
        if ((static_cast<unsigned char>(value[i]) & 0xc0) != 0x80 && ++count > 256) {
            value.resize(i);
            break;
        }
    }
    return value;
}
bool retraction(const std::string& type) {
    return type == "retraction" || type == "partial_retraction" || type == "withdrawal" ||
           type == "removal";
}
bool notices(const Json& work, Json& result) {
    if (!work.contains("updated-by"))
        return false;
    const auto& updates = work.at("updated-by");
    if (!updates.is_array())
        throw malformed;
    Json::array_t all;
    bool partitioned = false;
    size_t priority = 0;
    for (const auto& entry : updates) {
        auto type = clipped(field(entry, "type"));
        if (type.empty())
            continue;
        for (auto& c : type)
            c = c == '-' || c == ' '
                    ? '_'
                    : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const bool important = retraction(type);
        if (all.size() == 32 && !partitioned) {
            std::stable_partition(all.begin(), all.end(),
                                  [](const Json& n) { return retraction(field(n, "type")); });
            partitioned = true;
        }
        if (all.size() == 32 && (!important || priority == 32))
            continue;
        Json notice = {{"type", type}};
        put(notice, "source", clipped(field(entry, "source")));
        put(notice, "notice_doi", clipped(field(entry, "DOI")));
        put(notice, "date", date(entry, "updated"));
        if (all.size() == 32) {
            all.pop_back();
            all.insert(all.begin() + static_cast<std::ptrdiff_t>(priority), std::move(notice));
        } else
            all.push_back(std::move(notice));
        if (important)
            ++priority;
    }
    if (!all.empty())
        result["notices"] = std::move(all);
    return priority > 0;
}

Json citation(const Json& work, const std::string& doi) {
    Json result = {{"doi", doi}, {"authors", Json::array()}};
    for (auto key : {"title", "volume", "issue", "page", "publisher"})
        put(result, key, field(work, key));
    for (auto [src, dst] : {std::pair{"URL", "url"}, std::pair{"type", "item_type"},
                            std::pair{"article-number", "article_number"},
                            std::pair{"publisher-location", "publisher_location"}})
        put(result, dst, field(work, src));
    if (work.contains("resource") && work.at("resource").contains("primary"))
        put(result, "resource_url", field(work.at("resource").at("primary"), "URL"));
    const auto venue = field(work, "container-title");
    put(result, "container_title", venue);
    put(result, "journal", venue);
    const auto type = field(work, "type");
    if (type == "proceedings-article" || type == "book-chapter" || type == "book-section" ||
        type == "book-part" || type == "reference-entry" || type == "proceedings" ||
        type == "edited-book")
        put(result, "booktitle", venue);
    for (auto key : {"published-print", "published-online", "issued"}) {
        auto year = date(work, key);
        if (!year.empty()) {
            result["year"] = year.substr(0, 4);
            break;
        }
    }
    if (work.contains("author")) {
        if (!work.at("author").is_array())
            throw malformed;
        for (const auto& author : work.at("author")) {
            auto family = field(author, "family"), given = field(author, "given");
            auto name = family + (family.empty() || given.empty() ? "" : ", ") + given;
            if (name.empty())
                name = field(author, "name");
            if (!name.empty())
                result["authors"].push_back(std::move(name));
        }
    }
    std::string plain;
    bool tag = false;
    for (char c : field(work, "abstract")) {
        if (c == '<')
            tag = true;
        else if (c == '>')
            tag = false;
        else if (!tag)
            plain += c;
    }
    put(result, "abstract_note", std::move(plain));
    return result;
}
} // namespace

Outcome<Json> crossrefCitation(const Json& work) try {
    return citation(work, normalizedDoi(field(work, "DOI")));
} catch (Failure failure) {
    return std::unexpected(failure);
} catch (const Json::exception&) {
    return std::unexpected(malformed);
}

namespace {
std::string webLink(const Json& place, const char* name) {
    auto link = place.is_object() ? field(place, name) : std::string{};
    return link.starts_with("https://") || link.starts_with("http://") ? link : std::string{};
}

OpenCopy unpaywallCopy(const std::string& doi, const ProviderBudget& budget) try {
    const bool fixture = std::getenv("PAPERBRIDGE_PROVIDER_FIXTURE_PORT") != nullptr;
    const auto email = providerCredential("unpaywall_email", fixture);
    if (!email || email->empty())
        return {};
    const auto work =
        providerJson(Provider::Unpaywall,
                     "/" + encodeComponent(doi) + "?email=" + encodeComponent(*email), budget);
    if (!work || normalizedDoi(field(*work, "doi")) != doi)
        return {};
    auto places = work->value("oa_locations", Json::array());
    places.insert(places.begin(), work->value("best_oa_location", Json()));
    for (const auto& place : places)
        if (auto link = webLink(place, "url_for_pdf"); !link.empty())
            return {std::move(link), field(place, "license")};
    return {};
} catch (const Json::exception&) {
    return {};
}
} // namespace

std::string openAccessPdf(const std::string& doi, ProviderBudget budget) {
    return unpaywallCopy(doi, budget).url;
}

OpenCopy openAccessCopy(const std::string& doi, ProviderBudget budget) try {
    if (auto copy = unpaywallCopy(doi, budget); !copy.url.empty())
        return copy;
    const auto work =
        providerJson(Provider::OpenAlex, "/works/https://doi.org/" + encodeComponent(doi), budget);
    if (!work || normalizedDoi(field(*work, "doi")) != doi)
        return {};
    const auto place = work->value("best_oa_location", Json());
    auto link = webLink(place, "pdf_url");
    return link.empty() ? OpenCopy{} : OpenCopy{std::move(link), field(place, "license")};
} catch (const Json::exception&) {
    return {};
}

Outcome<Json> resolveDoi(const std::string& input, ProviderBudget budget,
                         std::string* arxivHint) try {
    auto doi = input.size() <= 2048 ? normalizedDoi(input) : std::string{};
    if (doi.empty() || doi.contains('\0'))
        return std::unexpected(Failure{"invalid_input", "Supply a DOI such as 10.1234/river."});
    auto encoded = encodeComponent(doi);
    auto record = providerJson(Provider::Crossref, "/works/" + encoded, budget);
    if (!record)
        return std::unexpected(record.error());
    const auto& work = record->at("message");
    if (normalizedDoi(field(work, "DOI")) != doi)
        return std::unexpected(malformed);
    auto result = citation(work, doi);
    result["notices_checked"] = {"crossref"};
    const bool retracted = notices(work, result);
    if (budget.stop.stop_requested())
        return std::unexpected(kCancelled);
    if (Clock::now() >= budget.deadline)
        return std::unexpected(kTimeout);
    if (retracted)
        return result;
    budget.deadline = std::min(budget.deadline, Clock::now() + std::chrono::milliseconds(2500));
    auto open = std::async(std::launch::async, [&] { return openAccessPdf(doi, budget); });
    auto check = providerJson(Provider::OpenAlex, "/works/https://doi.org/" + encoded, budget);
    if (budget.stop.stop_requested())
        return std::unexpected(kCancelled);
    if (check && check->contains("is_retracted") && check->at("is_retracted").is_boolean() &&
        (!check->contains("doi") || normalizedDoi(field(*check, "doi")) == doi)) {
        result["notices_checked"].push_back("openalex");
        if (arxivHint && check->contains("doi") && check->contains("best_oa_location")) {
            const auto& location = check->at("best_oa_location");
            if (location.contains("pdf_url") && location.at("pdf_url").is_string()) {
                const auto& link = location.at("pdf_url").get_ref<const std::string&>();
                if (link.starts_with("https://arxiv.org/pdf/"))
                    *arxivHint = arxivId(link);
            }
        }
        if (check->at("is_retracted") == true)
            result["openalex_only_retracted"] = true;
    } else if (check || std::string_view(check.error().code) != "not_found")
        result["notices_failed"] = {"openalex"};
    put(result, "oa_pdf_url", open.get());
    return result;
} catch (const Json::exception&) {
    return std::unexpected(malformed);
} catch (Failure failure) {
    return std::unexpected(failure);
}
} // namespace paperbridge
