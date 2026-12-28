#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <pugixml.hpp>
#include <sstream>
#include <paperbridge/app/providers.hpp>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
constexpr Failure invalid{"invalid_response", "Expected a scholarly search response."};
bool digits(std::string_view s) {
    return !s.empty() && s.find_first_not_of("0123456789") == s.npos;
}
std::string year(std::string_view date) {
    return date.size() >= 4 && digits(date.substr(0, 4)) ? std::string(date.substr(0, 4)) : "";
}
std::string clean(const char* value) {
    std::istringstream in(value);
    std::string result;
    for (std::string word; in >> word;) {
        if (!result.empty())
            result += ' ';
        result += word;
    }
    return result;
}
std::string_view local(pugi::xml_node node) {
    std::string_view name = node.name();
    return name.substr(name.find(':') + 1);
}
std::string child(pugi::xml_node node, std::string_view name) {
    for (auto part : node.children())
        if (local(part) == name)
            return clean(part.child_value());
    return {};
}

Outcome<ProviderWindow> arxiv(const SearchRequest& request, SearchDetail detail) {
    auto id = arxivId(request.query);
    auto query = request.query;
    bool quoted = query.size() > 1 && query.front() == '"' && query.back() == '"';
    if (!quoted && query.contains(' ') && std::isupper(static_cast<unsigned char>(query.front()))) {
        query = "\"" + query + "\"";
        quoted = true;
    }
    auto selector = id.empty()
                        ? "search_query=" + encodeComponent((quoted ? "ti:" : "all:") + query)
                        : "id_list=" + encodeComponent(id);
    auto body = providerBody(Provider::Arxiv,
                             "/api/query?" + selector +
                                 "&start=0&max_results=" + std::to_string(request.perSource),
                             {request.stop, request.deadline});
    if (!body)
        return std::unexpected(body.error());
    pugi::xml_document doc;
    if (!doc.load_buffer(body->data(), body->size()) || local(doc.document_element()) != "feed")
        return std::unexpected(invalid);
    ProviderWindow hits;
    size_t scanned = 0;
    for (auto entry : doc.document_element().children()) {
        if (local(entry) != "entry")
            continue;
        if (scanned++ >= request.perSource)
            break;
        if (request.stop.stop_requested())
            return std::unexpected(kCancelled);
        if (request.expired())
            return std::unexpected(kTimeout);
        ProviderHit hit;
        hit.url = child(entry, "id");
        hit.arxiv = arxivId(hit.url);
        if (hit.arxiv.empty() || (!id.empty() && hit.arxiv != id))
            return std::unexpected(invalid);
        hit.title = child(entry, "title");
        hit.year = year(child(entry, "published"));
        hit.doi = normalizedDoi(child(entry, "doi"));
        hit.venue = "arXiv";
        if (detail.full)
            hit.abstractText = child(entry, "summary");
        for (auto part : entry.children()) {
            if (local(part) == "author") {
                auto name = child(part, "name");
                if (!name.empty())
                    hit.authors.push_back(std::move(name));
            }
            if (local(part) == "link" &&
                (std::string_view(part.attribute("title").value()) == "pdf" ||
                 std::string_view(part.attribute("type").value()) == "application/pdf"))
                hit.pdf = part.attribute("href").value();
        }
        hit.openPdf = hit.pdf.starts_with("https://arxiv.org/pdf/") ||
                      hit.pdf.starts_with("http://arxiv.org/pdf/");
        hits.push_back(std::move(hit));
    }
    return hits;
}

std::string field(const Json& object, const char* name) {
    auto it = object.find(name);
    if (it == object.end())
        return {};
    const auto& v = it->contains("value") ? it->at("value") : *it;
    return v.is_string() ? v.get<std::string>() : std::string{};
}
void authors(ProviderHit& hit, const Json& list, const char* key) {
    auto add = [&](const Json& author) {
        auto name = author.is_string() ? author.get<std::string>() : field(author, key);
        if (!name.empty())
            hit.authors.push_back(std::move(name));
    };
    if (list.is_array()) {
        for (const auto& a : list)
            add(a);
    } else
        add(list);
}
std::string decodeEntities(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        if (input[i] == '&') {
            const auto tail = input.substr(i);
            if (tail.starts_with("&amp;")) {
                out += '&';
                i += 4;
                continue;
            }
            if (tail.starts_with("&apos;") || tail.starts_with("&#39;")) {
                out += '\'';
                i += tail.starts_with("&apos;") ? 5 : 4;
                continue;
            }
            if (tail.starts_with("&quot;")) {
                out += '"';
                i += 5;
                continue;
            }
            if (tail.starts_with("&lt;")) {
                out += '<';
                i += 3;
                continue;
            }
            if (tail.starts_with("&gt;")) {
                out += '>';
                i += 3;
                continue;
            }
        }
        out += input[i];
    }
    return out;
}

std::string dblpField(const Json& data, const char* key, bool joinAll = false) {
    const auto it = data.find(key);
    if (it == data.end() || it->is_null())
        return {};
    if (it->is_string())
        return decodeEntities(it->get_ref<const std::string&>());
    if (it->is_number_integer())
        return std::to_string(it->get<std::int64_t>());
    if (it->is_number_unsigned())
        return std::to_string(it->get<std::uint64_t>());
    if (it->is_array()) {
        std::string out;
        for (const auto& item : *it) {
            if (!item.is_string())
                continue;
            const auto part = decodeEntities(item.get_ref<const std::string&>());
            if (part.empty())
                continue;
            if (!joinAll)
                return part;
            if (!out.empty())
                out += ", ";
            out += part;
        }
        return out;
    }
    return {};
}

ProviderHit dblp(const Json& row) {
    const auto& data = row.at("info");
    ProviderHit hit;
    hit.title = dblpField(data, "title");
    hit.venue = dblpField(data, "venue", true);
    hit.year = year(dblpField(data, "year"));
    hit.doi = normalizedDoi(dblpField(data, "doi"));
    hit.url = dblpField(data, "url");
    if (hit.url.empty() && !dblpField(data, "key").empty())
        hit.url = "https://dblp.org/rec/" + dblpField(data, "key");
    if (data.contains("authors") && data.at("authors").contains("author")) {
        authors(hit, data.at("authors").at("author"), "text");
        for (auto& a : hit.authors)
            a = decodeEntities(a);
    }
    return hit;
}
ProviderHit review(const Json& note, SearchDetail detail) {
    const auto& data = note.at("content");
    ProviderHit hit;
    hit.title = field(data, "title");
    hit.venue = field(data, "venue");
    hit.doi = normalizedDoi(field(data, "doi"));
    if (detail.full)
        hit.abstractText = field(data, "abstract");
    if (data.contains("authors")) {
        const auto& list = data.at("authors");
        authors(hit, list.contains("value") ? list.at("value") : list, "name");
    }
    auto id = field(note, "forum");
    if (id.empty())
        id = field(note, "id");
    if (!id.empty())
        hit.url = "https://openreview.net/forum?id=" + encodeComponent(id);
    hit.pdf = field(data, "pdf");
    if (hit.pdf.starts_with("/pdf?"))
        hit.pdf = "https://openreview.net" + hit.pdf;
    hit.openPdf = hit.pdf.starts_with("https://openreview.net/pdf?");
    return hit;
}
ProviderHit hugging(const Json& row, SearchDetail detail) {
    const auto& data = row.contains("paper") ? row.at("paper") : row;
    ProviderHit hit;
    hit.arxiv = arxivId(field(data, "id"));
    if (hit.arxiv.empty())
        return hit;
    hit.title = field(data, "title");
    hit.venue = "HuggingFace Papers";
    hit.url = "https://huggingface.co/papers/" + hit.arxiv;
    hit.pdf = "https://arxiv.org/pdf/" + hit.arxiv;
    hit.year = year(field(data, "publishedAt"));
    if (detail.full)
        hit.abstractText = field(data, "summary");
    if (data.contains("authors"))
        authors(hit, data.at("authors"), "name");
    return hit;
}
} // namespace

std::string arxivId(std::string_view input) {
    for (std::string_view prefix : {"arxiv:", "arXiv:", "https://arxiv.org/abs/",
                                    "http://arxiv.org/abs/", "https://arxiv.org/pdf/"}) {
        if (input.starts_with(prefix)) {
            input.remove_prefix(prefix.size());
            break;
        }
    }
    if (input.ends_with(".pdf"))
        input.remove_suffix(4);
    auto v = input.rfind('v');
    if (v != input.npos && digits(input.substr(v + 1)))
        input = input.substr(0, v);
    auto slash = input.find('/');
    if (slash != input.npos) {
        if (!slash || slash > 32 || input.size() != slash + 8 || !digits(input.substr(slash + 1)) ||
            !std::isalpha(static_cast<unsigned char>(input[0])) ||
            input.substr(0, slash).find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-") != input.npos)
            return {};
    } else if ((input.size() != 9 && input.size() != 10) || input[4] != '.' ||
               !digits(input.substr(0, 4)) || !digits(input.substr(5)))
        return {};
    return std::string(input);
}

Outcome<ProviderWindow> scholarlyWindow(Provider source, const SearchRequest& request,
                                        SearchDetail detail) try {
    if (source == Provider::Arxiv)
        return arxiv(request, detail);
    auto term = encodeComponent(request.query), limit = std::to_string(request.perSource);
    std::string path;
    if (source == Provider::Dblp)
        path = "/search/publ/api?q=" + term + "&format=json&h=" + limit;
    else if (source == Provider::OpenReview)
        path = "/notes/search?term=" + term + "&limit=" + limit + "&content=all";
    else if (source == Provider::HuggingFace)
        path = "/papers/search?q=" + term;
    else
        return std::unexpected(invalid);
    auto data = providerJson(source, path, {request.stop, request.deadline});
    if (!data)
        return std::unexpected(data.error());
    const Json* rows = &*data;
    if (source == Provider::Dblp) {
        const auto& hits = data->at("result").at("hits");
        if (!hits.contains("hit")) {
            const auto total = dblpField(hits, "@total");
            if (total == "0" || total.empty())
                return ProviderWindow{};
            return std::unexpected(invalid);
        }
        const auto& hitNode = hits.at("hit");
        if (hitNode.is_object()) {
            ProviderWindow window;
            window.push_back(dblp(hitNode));
            return window;
        }
        rows = &hitNode;
    } else if (source == Provider::OpenReview)
        rows = &data->at("notes");
    if (!rows->is_array())
        return std::unexpected(invalid);
    ProviderWindow window;
    for (const auto& row : *rows) {
        if (window.size() >= request.perSource)
            break;
        if (request.stop.stop_requested())
            return std::unexpected(kCancelled);
        if (request.expired())
            return std::unexpected(kTimeout);
        if (source == Provider::Dblp)
            window.push_back(dblp(row));
        else if (source == Provider::OpenReview)
            window.push_back(review(row, detail));
        else
            window.push_back(hugging(row, detail));
    }
    return window;
} catch (const Json::exception&) {
    return std::unexpected(invalid);
}
} // namespace paperbridge
