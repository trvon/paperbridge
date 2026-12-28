#include "pages.hpp"
#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <pugixml.hpp>
#include <curl/curl.h>
#include <paperbridge/app/providers.hpp>

namespace paperbridge::pages {
namespace {
using Handle = std::unique_ptr<CURLU, decltype(&curl_url_cleanup)>;

std::string part(CURLU* url, CURLUPart key) {
    char* raw = nullptr;
    if (curl_url_get(url, key, &raw, 0) != CURLUE_OK)
        return {};
    std::unique_ptr<char, decltype(&curl_free)> owned(raw, curl_free);
    return raw;
}

std::string lower(std::string_view text) {
    std::string result(text);
    for (auto& c : result)
        c = static_cast<char>(c >= 'A' && c <= 'Z' ? c | 32 : c);
    return result;
}

bool sameOrUnder(std::string_view host, std::string_view domain) {
    return host == domain || (host.size() > domain.size() && host.ends_with(domain) &&
                              host[host.size() - domain.size() - 1] == '.');
}

std::string unescape(std::string_view text) {
    constexpr std::pair<std::string_view, char> names[] = {
        {"&amp;", '&'}, {"&quot;", '"'}, {"&#39;", '\''}, {"&#x27;", '\''}, {"&lt;", '<'},
        {"&gt;", '>'},  {"&#38;", '&'},  {"&#x2f;", '/'}, {"&#47;", '/'}};
    std::string result;
    while (!text.empty()) {
        const auto* match = std::ranges::find_if(
            names, [&](const auto& name) { return text.starts_with(name.first); });
        result += match == std::end(names) ? text.front() : match->second;
        text.remove_prefix(match == std::end(names) ? 1 : match->first.size());
    }
    return result;
}

struct Tag {
    std::string name;
    std::map<std::string, std::string> fields;
    std::size_t end; // Just after the tag.
};

constexpr std::string_view space = " \t\r\n\f";

// Reads tags in order. Enough for meta, a and input; this is not an HTML parser.
std::vector<Tag> tags(std::string_view html) {
    std::vector<Tag> result;
    std::size_t at = 0;
    while ((at = html.find('<', at)) != html.npos) {
        if (html.substr(at).starts_with("<!--")) {
            at = html.find("-->", at);
            if (at == html.npos)
                break;
            continue;
        }
        auto stop = html.find_first_of(" \t\r\n\f/>", ++at);
        if (stop == html.npos)
            break;
        Tag tag{lower(html.substr(at, stop - at)), {}, 0};
        at = stop;
        while (at < html.size() && html[at] != '>') {
            at = html.find_first_not_of(" \t\r\n\f/", at);
            if (at == html.npos || html[at] == '>')
                break;
            stop = std::min(html.find_first_of(" \t\r\n\f/>=", at + 1), html.size());
            const auto name = lower(html.substr(at, stop - at));
            at = std::min(html.find_first_not_of(space, stop), html.size());
            std::string_view value;
            if (at < html.size() && html[at] == '=') {
                at = std::min(html.find_first_not_of(space, at + 1), html.size());
                const char quote = at < html.size() ? html[at] : '\0';
                if (quote == '"' || quote == '\'') {
                    stop = std::min(html.find(quote, ++at), html.size());
                    value = html.substr(at, stop - at);
                    at = std::min(stop + 1, html.size());
                } else {
                    stop = std::min(html.find_first_of(" \t\r\n\f>", at), html.size());
                    value = html.substr(at, stop - at);
                    at = stop;
                }
            }
            tag.fields.emplace(name, unescape(value));
        }
        if (at == html.npos || at >= html.size())
            break;
        tag.end = ++at;
        const auto name = tag.name;
        result.push_back(std::move(tag));
        if (name == "script" || name == "style") {
            at = html.find("</" + name, at);
            if (at == html.npos)
                break;
        }
    }
    return result;
}

std::string field(const Tag& tag, const char* name) {
    const auto it = tag.fields.find(name);
    return it == tag.fields.end() ? std::string{} : it->second;
}

std::string meta(const std::vector<Tag>& all, std::string_view name) {
    for (const auto& tag : all)
        if (tag.name == "meta" && lower(field(tag, "name")) == name)
            return field(tag, "content");
    return {};
}

bool hasPassword(const Page& page) {
    return std::ranges::any_of(tags(page.html), [](const Tag& tag) {
        return tag.name == "input" && lower(field(tag, "type")) == "password";
    });
}

// The publisher's own host. EZproxy serves dl.acm.org as dl.acm.org.PROXY or dl-acm-org.PROXY,
// and doubles a hyphen that was already in the name.
std::string publisherHost(const std::string& host, const std::vector<std::string>& gateways) {
    for (const auto& gateway : gateways) {
        if (host == gateway || !sameOrUnder(host, gateway))
            continue;
        const auto name = host.substr(0, host.size() - gateway.size() - 1);
        if (name.contains('.') || !name.contains('-'))
            return name;
        std::string plain;
        for (std::size_t i = 0; i < name.size(); ++i) {
            if (name[i] != '-')
                plain += name[i];
            else if (i + 1 < name.size() && name[i + 1] == '-') {
                plain += '-';
                ++i;
            } else
                plain += '.';
        }
        return plain;
    }
    return host;
}

std::string doiPath(const std::string& doi) {
    std::string result;
    for (const char c : doi)
        result += c == '/' ? "/" : encodeComponent(std::string_view(&c, 1));
    return result;
}

std::string digitsAfter(std::string_view text, std::string_view marker) {
    const auto at = text.find(marker);
    if (at == text.npos)
        return {};
    text.remove_prefix(at + marker.size());
    return std::string(text.substr(0, text.find_first_not_of("0123456789")));
}
} // namespace

std::string Url::origin() const {
    return scheme + "://" + host + (port.empty() ? "" : ":" + port);
}

Url parse(const std::string& text) {
    const Handle url(curl_url(), curl_url_cleanup);
    if (!url || curl_url_set(url.get(), CURLUPART_URL, text.c_str(), 0) != CURLUE_OK)
        return {};
    return {part(url.get(), CURLUPART_SCHEME), lower(part(url.get(), CURLUPART_HOST)),
            part(url.get(), CURLUPART_PORT), part(url.get(), CURLUPART_PATH),
            part(url.get(), CURLUPART_QUERY)};
}

std::string resolve(const std::string& base, const std::string& link) {
    const Handle url(curl_url(), curl_url_cleanup);
    if (link.empty() || !url ||
        curl_url_set(url.get(), CURLUPART_URL, base.c_str(), 0) != CURLUE_OK ||
        curl_url_set(url.get(), CURLUPART_URL, link.c_str(), CURLU_URLENCODE) != CURLUE_OK)
        return {};
    const auto scheme = part(url.get(), CURLUPART_SCHEME);
    return scheme == "https" || scheme == "http" ? part(url.get(), CURLUPART_URL) : std::string{};
}

bool underGateway(const std::string& host, const std::vector<std::string>& gateways) {
    return std::ranges::any_of(gateways, [&](const auto& g) { return sameOrUnder(host, g); });
}

std::vector<std::string> gatewayHosts(const std::string& gateway) {
    const auto host = parse(gateway).host;
    if (host.empty())
        return {};
    // login.PROXY serves its publisher pages under PROXY.
    if (host.starts_with("login.") && std::ranges::count(host, '.') > 1)
        return {host, host.substr(6)};
    return {host};
}

Plan pdfLinks(const Page& page, const std::string& doi, const std::vector<std::string>& gateways) {
    const auto url = parse(page.url);
    const auto host = publisherHost(url.host, gateways);
    const auto all = tags(page.html);
    const auto path = doiPath(doi);
    // The page's own link. A link to the publisher's own name keeps the signed-in proxy host.
    auto declared = [&](const char* rule) -> std::vector<Candidate> {
        auto link = resolve(page.url, meta(all, "citation_pdf_url"));
        if (link.empty())
            return {};
        auto target = parse(link);
        if (host != url.host && target.host == host) {
            link = url.origin() + target.path + (target.query.empty() ? "" : "?" + target.query);
            target = parse(link);
        }
        return {{link, rule, target.origin() != url.origin()}};
    };
    if (sameOrUnder(host, "dl.acm.org"))
        return {"acm", {{url.origin() + "/doi/pdf/" + path + "?download=true", "acm_doi_pdf"}}};
    if (sameOrUnder(host, "link.springer.com"))
        return {"springer",
                {{url.origin() + "/content/pdf/" + path + ".pdf", "springer_content_pdf"}}};
    if (sameOrUnder(host, "ieeexplore.ieee.org")) {
        auto number = digitsAfter(url.path, "/document/");
        if (number.empty())
            number = digitsAfter("&" + url.query, "&arnumber=");
        if (number.empty())
            number = digitsAfter(page.html, R"("articleNumber":")");
        if (number.empty())
            return {"ieee", {}};
        return {"ieee",
                {{url.origin() + "/stampPDF/getPDF.jsp?tp=&arnumber=" + number + "&ref=",
                  "ieee_stamp_pdf"}}};
    }
    if (sameOrUnder(host, "sciencedirect.com")) {
        for (const auto& tag : all)
            if (tag.name == "a" && field(tag, "href").contains("/pdfft"))
                if (auto link = resolve(page.url, field(tag, "href")); !link.empty())
                    return {"science_direct", {{link, "sciencedirect_pdfft", true}}};
        auto item = meta(all, "citation_pii");
        if (const auto at = url.path.find("/pii/"); item.empty() && at != url.path.npos)
            item = url.path.substr(at + 5, url.path.find('/', at + 5) - at - 5);
        std::erase_if(item, [](char c) {
            return !((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'));
        });
        if (item.empty())
            return {"science_direct", {}};
        return {"science_direct",
                {{url.origin() + "/science/article/pii/" + item + "/pdfft", "sciencedirect_pdfft",
                  true}}};
    }
    if (sameOrUnder(host, "onlinelibrary.wiley.com")) {
        Plan plan{
            "wiley",
            {{url.origin() + "/doi/pdfdirect/" + path + "?download=true", "wiley_pdfdirect"}}};
        for (auto& link : declared("citation_pdf_url"))
            plan.links.push_back(std::move(link));
        return plan;
    }
    return {"generic", declared("citation_pdf_url")};
}

bool identityPage(const std::string& address) {
    const auto url = parse(address);
    for (const auto* host : {"login.microsoftonline.com", "login.live.com", "accounts.google.com",
                             "okta.com", "login.openathens.net"})
        if (sameOrUnder(url.host, host))
            return true;
    for (const auto* label : {"idp.", "sso.", "cas."})
        if (url.host.starts_with(label))
            return true;
    const auto path = lower(url.path);
    for (const auto* step : {"/saml", "/shibboleth", "/idp/profile/", "/cas/login", "/adfs/"})
        if (path.contains(step))
            return true;
    return false;
}

bool asksForSignIn(const Page& page, const std::vector<std::string>& gateways) {
    if (identityPage(page.url))
        return true;
    const auto url = parse(page.url);
    const auto path = lower(url.path);
    const bool login = path.ends_with("/login") || path.ends_with("/signin") ||
                       path.ends_with("/sign-in") || path.ends_with("/showlogin");
    if (!login)
        return false;
    // A gateway login page still holds the address it was asked for.
    const auto query = "&" + lower(url.query);
    return (underGateway(url.host, gateways) &&
            (query.contains("&url=") || query.contains("&qurl="))) ||
           hasPassword(page);
}

bool refusedByGateway(const Page& page, const std::vector<std::string>& gateways) {
    if (!underGateway(parse(page.url).host, gateways) || hasPassword(page))
        return false;
    // Libraries replace the text of this page but often keep its title.
    const auto text = lower(page.html);
    return lower(page.title).contains("bad hostname") ||
           text.contains("must first authorize the hostname") ||
           text.contains("is not configured to be used through the library");
}

bool databaseMenu(const Page& page, const std::vector<std::string>& gateways) {
    const auto url = parse(page.url);
    return lower(page.title) == "database menu" ||
           (url.path == "/menu" && std::ranges::contains(gateways, url.host));
}

bool journalLevel(const Page& page) {
    const auto path = parse(page.url).path;
    return path.contains("/toc/") || path.contains("/loi/");
}

bool previewOnly(const Page& page) {
    return page.html.contains(R"("Access Type":"no-access")");
}

namespace {
struct MenuLink {
    std::string text, url;
    int rank; // 0 full text, 1 article, 2 journal
};

std::vector<MenuLink> menu(const Page& page) {
    std::vector<MenuLink> result;
    for (const auto& tag : tags(page.html)) {
        if (tag.name != "a")
            continue;
        const auto close = page.html.find("</a", tag.end);
        if (close == page.html.npos)
            continue;
        std::string text;
        bool inside = false;
        for (const char c : page.html.substr(tag.end, close - tag.end)) {
            if (c == '<' || c == '>')
                inside = c == '<';
            else if (!inside)
                text += space.contains(c) ? ' ' : c;
        }
        const auto name = lower(text);
        const int rank = name.contains("full text") || name.contains("full-text") ? 0
                         : name.contains("article")                               ? 1
                         : name.contains("journal")                               ? 2
                                                                                  : -1;
        if (auto link = resolve(page.url, field(tag, "href")); rank >= 0 && !link.empty())
            result.push_back({std::move(text), std::move(link), rank});
    }
    std::ranges::stable_sort(result, {}, &MenuLink::rank);
    return result;
}

// One line of at most 80 characters.
std::string label(const std::string& text) {
    std::string result;
    for (std::size_t at = 0, count = 0; at < text.size(); ++at) {
        const char c = text[at];
        if (c == ' ' && (result.empty() || result.back() == ' '))
            continue;
        if ((static_cast<unsigned char>(c) & 0xc0) != 0x80 && ++count > 80)
            break;
        result += c;
    }
    while (result.ends_with(' '))
        result.pop_back();
    return result;
}

// The XML answers of Alma (context_service) and SFX (target).
void xmlHoldings(const pugi::xml_node& parent, const std::string& base, bool& known,
                 std::vector<Holding>& found, int depth = 0) {
    if (depth >= 64)
        return;
    for (const auto& node : parent.children()) {
        const std::string_view name = node.name();
        const bool alma = name == "context_service", sfx = name == "target";
        known = known || alma || sfx || name == "context_services" || name == "targets";
        if (!alma && !sfx) {
            xmlHoldings(node, base, known, found, depth + 1);
            continue;
        }
        const std::string_view type =
            alma ? node.attribute("service_type").value() : node.child_value("service_type");
        std::string provider = node.child_value("target_public_name");
        bool hidden = false;
        for (const auto& key : node.child("keys").children("key")) {
            const std::string_view id = key.attribute("id").value();
            if (id == "package_public_name" || (id == "interface_name" && provider.empty()))
                provider = key.child_value();
            hidden = hidden || (id == "Filtered" && std::string_view(key.child_value()) == "true");
        }
        auto link = resolve(base, node.child_value(alma ? "resolution_url" : "target_url"));
        if (!hidden && !link.empty() && (type == "getFullTxt" || type == "getOpenAccessFullText"))
            found.push_back({label(provider), std::move(link)});
    }
}
} // namespace

std::vector<std::string> menuLinks(const Page& page) {
    std::vector<std::string> result;
    for (const auto& link : menu(page))
        if (result.size() < 3 && !std::ranges::contains(result, link.url))
            result.push_back(link.url);
    return result;
}

std::optional<std::vector<Holding>> holdings(const Page& page) {
    constexpr std::size_t most = 10;
    std::vector<Holding> all, found;
    bool known = false;
    pugi::xml_document xml;
    if (page.html.find("<uresolver_content") != page.html.npos ||
        page.html.find("<ctx_obj") != page.html.npos) {
        if (!xml.load_buffer(page.html.data(), page.html.size(), pugi::parse_default))
            return std::nullopt;
        xmlHoldings(xml, page.url, known, all);
    } else {
        const auto text = lower(page.html);
        const bool none = std::ranges::any_of(
            std::array{"no full text", "no full-text", "full text is not available",
                       "full text not available", "no online access", "not available online"},
            [&](const char* phrase) { return text.contains(phrase); });
        for (auto& link : menu(page)) {
            const auto name = lower(link.text);
            // A menu also offers to order a copy, to report a problem and to cite.
            const bool service = std::ranges::any_of(
                std::array{"request", "interlibrary", "document delivery", "report a", "cite this",
                           "citation", "search for", "no full", "about "},
                [&](const char* word) { return name.contains(word); });
            if (!service && !(none && link.rank > 0))
                all.push_back({label(link.text), std::move(link.url)});
        }
        known = none;
    }
    for (auto& holding : all)
        if (found.size() < most && !std::ranges::contains(found, holding.url, &Holding::url)) {
            if (holding.provider.empty())
                holding.provider = parse(holding.url).host;
            found.push_back(std::move(holding));
        }
    if (found.empty() && !known)
        return std::nullopt;
    return found;
}

std::string pdfProblem(std::string_view bytes) {
    if (!bytes.starts_with("%PDF-"))
        return "the response does not start with %PDF-";
    if (bytes.size() < 8192)
        return "the PDF is " + std::to_string(bytes.size()) + " bytes, below the 8192-byte floor";
    if (!bytes.substr(bytes.size() - 2048 * (bytes.size() > 2048)).contains("%%EOF"))
        return "the PDF has no %%EOF trailer, so the download is incomplete";
    return {};
}
} // namespace paperbridge::pages
