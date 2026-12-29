#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Decisions about publisher pages. Nothing here opens a page or a connection.
namespace paperbridge::pages {

struct Page {
    std::string url, type, title, html;
};
struct Url {
    std::string scheme, host, port, path, query;
    [[nodiscard]] std::string origin() const;
};
[[nodiscard]] Url parse(const std::string& url);
// An http(s) URL, or empty.
[[nodiscard]] std::string resolve(const std::string& base, const std::string& link);

// Hosts under which the sign-in gateway serves publisher pages.
[[nodiscard]] std::vector<std::string> gatewayHosts(const std::string& gateway);

struct Candidate {
    std::string url;
    const char* rule;
    bool open = false; // Open the link in the tab instead of fetching it from the page.
};
struct Plan {
    const char* provider;
    std::vector<Candidate> links;
};
[[nodiscard]] Plan pdfLinks(const Page& page, const std::string& doi,
                            const std::vector<std::string>& gateways);
// An identity provider, by address alone.
[[nodiscard]] bool identityPage(const std::string& address);
[[nodiscard]] bool asksForSignIn(const Page& page, const std::vector<std::string>& gateways);
[[nodiscard]] bool databaseMenu(const Page& page, const std::vector<std::string>& gateways);
[[nodiscard]] bool journalLevel(const Page& page);
[[nodiscard]] bool previewOnly(const Page& page);
[[nodiscard]] bool underGateway(const std::string& host, const std::vector<std::string>& gateways);
// EZproxy's answer for a host that the library did not configure, at its login address.
[[nodiscard]] bool refusedByGateway(const Page& page, const std::vector<std::string>& gateways);
[[nodiscard]] std::vector<std::string> menuLinks(const Page& page);
struct Holding {
    std::string provider, url;
};
// Where a link resolver's answer offers the full text, best first. Empty if it says that there is
// none, nothing if the answer is not understood.
[[nodiscard]] std::optional<std::vector<Holding>> holdings(const Page& page);
// Empty for a complete PDF, else what is wrong with it.
[[nodiscard]] std::string pdfProblem(std::string_view bytes);

} // namespace paperbridge::pages
