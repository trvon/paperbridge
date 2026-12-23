#include <memory>
#include <curl/curl.h>
#include <paperbridge/app/access.hpp>

namespace paperbridge {
namespace {
using Json = nlohmann::json;

Outcome<std::string> webUrl(std::string value) {
    if (!value.contains("://"))
        return std::unexpected(
            Failure{"invalid_input",
                    "source URL must be an absolute HTTP(S) URL: relative URL without a base"});
    constexpr Failure invalid{"invalid_input", "source URL must be an absolute HTTP(S) URL"};
    for (std::size_t at = 0; (at = value.find(' ', at)) != value.npos;)
        value.replace(at, 1, "%20");
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> url(curl_url(), curl_url_cleanup);
    if (!url || curl_url_set(url.get(), CURLUPART_URL, value.c_str(), 0) != CURLUE_OK)
        return std::unexpected(invalid);
    auto part = [&](CURLUPart key) {
        char* raw = nullptr;
        if (curl_url_get(url.get(), key, &raw, CURLU_NO_DEFAULT_PORT) != CURLUE_OK)
            return std::string{};
        std::unique_ptr<char, decltype(&curl_free)> owned(raw, curl_free);
        return std::string(raw);
    };
    const auto scheme = part(CURLUPART_SCHEME);
    auto host = part(CURLUPART_HOST);
    if ((scheme != "https" && scheme != "http") || host.empty())
        return std::unexpected(invalid);
    if (!part(CURLUPART_USER).empty() || !part(CURLUPART_PASSWORD).empty())
        return std::unexpected(
            Failure{"invalid_input", "source URL must not contain credentials."});
    for (auto& c : host)
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    if (curl_url_set(url.get(), CURLUPART_HOST, host.c_str(), 0) != CURLUE_OK)
        return std::unexpected(invalid);
    return part(CURLUPART_URL);
}

std::string withQuery(const std::string& base, const std::string& query) {
    return base + (base.contains('?') ? '&' : '?') + query;
}
} // namespace

std::string throughGateway(const InstitutionPolicy& policy, const std::string& target) {
    const auto& base = policy.gateway;
    if (policy.gatewayKind == "open_athens")
        return base.ends_with("?url=") || base.ends_with("&url=")
                   ? base + encodeComponent(target)
                   : withQuery(base, "url=" + encodeComponent(target));
    // EZproxy takes url= verbatim to the end of the line, and qurl= encoded.
    if (base.ends_with("?qurl=") || base.ends_with("&qurl="))
        return base + encodeComponent(target);
    return base.ends_with("?url=") || base.ends_with("&url=") ? base + target
                                                              : withQuery(base, "url=" + target);
}

Outcome<Json> sourceAccess(const Json& args) {
    if (args.contains("doi") == args.contains("url"))
        return std::unexpected(Failure{"invalid_input", "provide exactly one of url or doi"});
    std::string doi, target;
    if (args.contains("doi")) {
        doi = normalizedDoi(args.at("doi").get<std::string>());
        if (doi.empty())
            return std::unexpected(
                Failure{"invalid_input", "Expected a DOI such as 10.1038/nature12373."});
        target = "https://doi.org/" + doi;
    } else {
        auto url = webUrl(args.at("url").get<std::string>());
        if (!url)
            return std::unexpected(url.error());
        target = std::move(*url);
    }
    const auto policy = resolveInstitutionPolicy();
    if (!policy)
        return std::unexpected(Failure{"invalid_config", policy.error()});
    Json result = {{"mode", policy->mode},
                   {"target_url", target},
                   {"selected_url", target},
                   {"holdings_status", "not_checked"},
                   {"authentication_required", false},
                   {"browser_open_allowed", true}};
    Json options = Json::array();
    auto offer = [&](const char* provider, const std::string& url, bool signIn) {
        options.push_back({{"provider", provider},
                           {"url", url},
                           {"destination_url", target},
                           {"authentication_required", signIn},
                           {"auto_open", true}});
    };
    if (!policy->resolver.empty() && !doi.empty()) {
        offer("OpenURL resolver",
              withQuery(policy->resolver,
                        "url_ver=Z39.88-2004&rft_id=" + encodeComponent("info:doi/" + doi)),
              false);
        result["resolver"] = "open_url";
    }
    if (!policy->gateway.empty()) {
        offer(policy->gatewayKind == "ezproxy" ? "EZproxy" : "OpenAthens",
              throughGateway(*policy, target), true);
        result["gateway"] = policy->gatewayKind;
    }
    if (options.empty())
        return result;
    const auto& best = options.front();
    result["institution_url"] = result["selected_url"] = best.at("url");
    result["authentication_required"] = best.at("authentication_required");
    if (result.contains("resolver"))
        result["access_options"] = std::move(options);
    return result;
}
} // namespace paperbridge
