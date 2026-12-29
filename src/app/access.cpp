#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdlib>
#include <memory>
#include "pages.hpp"
#include "transfer.hpp"
#include <curl/curl.h>
#include <paperbridge/app/access.hpp>
#include <paperbridge/app/policy.hpp>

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

namespace {
constexpr Failure noAnswer{"resolver_unavailable", "The link resolver did not answer."};

struct Answer {
    std::string body;
    bool overflow = false;
};
size_t receive(char* bytes, size_t size, size_t count, void* context) noexcept {
    auto& answer = *static_cast<Answer*>(context);
    if (size != 1 || answer.body.size() + count > 2uz * 1024 * 1024) {
        answer.overflow = true;
        return 0;
    }
    try {
        answer.body.append(bytes, count);
        return count;
    } catch (...) {
        return 0;
    }
}

// The resolver's page. A redirect to another host is not followed: it is where the text is, and
// comes back as the address of a page without content.
Outcome<pages::Page> ask(std::string url, ProviderBudget budget) {
    const auto host = pages::parse(url).host;
    const auto* fixture = std::getenv("PAPERBRIDGE_PROVIDER_FIXTURE_PORT");
    const auto proxy = configuredProxy();
    for (int step = 0; step < 5; ++step) {
        if (pages::parse(url).host != host)
            return pages::Page{url, {}, {}, {}};
        // The resolver was set as https and stays so.
        if (!url.starts_with("https://"))
            return std::unexpected(noAnswer);
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(
                              budget.deadline - std::chrono::steady_clock::now())
                              .count();
        if (left <= 0)
            return std::unexpected(kTimeout);
        const long connectMs = static_cast<long>(std::min<long long>(left, 2000LL));
        const auto query = url.find('?');
        const auto address = fixture ? "http://127.0.0.1:" + std::string(fixture) + "/resolver" +
                                           url.substr(std::min(query, url.size()))
                                     : url;
        const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> client(curl_easy_init(),
                                                                         curl_easy_cleanup);
        auto* handle = client.get();
        Answer answer;
        if (!handle || curl_easy_setopt(handle, CURLOPT_URL, address.c_str()) != CURLE_OK ||
            curl_easy_setopt(handle, CURLOPT_PROXY, proxy.c_str()) != CURLE_OK ||
            curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 0L) != CURLE_OK ||
            curl_easy_setopt(handle, CURLOPT_USERAGENT, "paperbridge-cpp/0.1") != CURLE_OK ||
            curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT_MS, connectMs) != CURLE_OK ||
            curl_easy_setopt(handle, CURLOPT_TIMEOUT_MS, static_cast<long>(left)) != CURLE_OK ||
            curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, receive) != CURLE_OK ||
            curl_easy_setopt(handle, CURLOPT_WRITEDATA, &answer) != CURLE_OK)
            return std::unexpected(noAnswer);
        const auto sent = RoutedRequest("resolver").send(handle, budget.stop, budget.deadline, {},
                                                         address);
        if (budget.stop.stop_requested())
            return std::unexpected(kCancelled);
        if (sent == CURLE_OPERATION_TIMEDOUT)
            return std::unexpected(kTimeout);
        long status = 0;
        char* next = nullptr;
        if (answer.overflow)
            return std::unexpected(
                Failure{"resolver_unavailable", "The link resolver's answer is too large."});
        if (sent != CURLE_OK ||
            curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status) != CURLE_OK)
            return std::unexpected(noAnswer);
        if (status >= 300 && status < 400 &&
            curl_easy_getinfo(handle, CURLINFO_REDIRECT_URL, &next) == CURLE_OK && next) {
            url = pages::resolve(url, next);
            continue;
        }
        if (status != 200)
            return std::unexpected(
                Failure{"resolver_unavailable", "The link resolver answered with an error page."});
        return pages::Page{std::move(url), {}, {}, std::move(answer.body)};
    }
    return std::unexpected(
        Failure{"resolver_unavailable", "The link resolver redirected too often."});
}
} // namespace

Outcome<Json> checkedAccess(const Json& args, ProviderBudget budget) {
    auto result = sourceAccess(args);
    if (!result || !args.contains("doi") || result->at("mode") == "off" ||
        !permitted(Permission::Providers))
        return result;
    const auto policy = resolveInstitutionPolicy();
    if (!policy)
        return std::unexpected(Failure{"invalid_config", policy.error()});
    const auto& target = result->at("target_url").get_ref<const std::string&>();
    if (policy->mode == "fallback") {
        auto first = budget;
        first.deadline =
            std::min(budget.deadline, std::chrono::steady_clock::now() + std::chrono::seconds(3));
        auto open = openAccessPdf(normalizedDoi(target), first);
        if (budget.stop.stop_requested())
            return std::unexpected(kCancelled);
        if (!open.empty()) {
            (*result)["selected_url"] = std::move(open);
            (*result)["authentication_required"] = false;
            return result;
        }
    }
    if (policy->resolver.empty())
        return result;
    // sourceAccess puts the resolver first and the gateway, if any, second.
    auto routes = result->at("access_options");
    const auto page = ask(routes.front().at("url"), budget);
    if (budget.stop.stop_requested())
        return std::unexpected(kCancelled);
    if (!page) {
        (*result)["holdings_status"] = "error";
        (*result)["resolver_error"] = page.error().reason;
        (*result)["browser_open_allowed"] = false;
        return result;
    }
    const auto resolverHost = pages::parse(policy->resolver).host;
    std::optional<std::vector<pages::Holding>> held;
    if (const auto host = pages::parse(page->url).host; host == resolverHost)
        held = pages::holdings(*page);
    else if (!host.empty() && !pages::identityPage(page->url))
        held = {{host, page->url}};
    if (!held) {
        (*result)["holdings_status"] = "unparsed";
        return result;
    }
    (*result)["holdings_status"] = held->empty() ? "unavailable" : "available";
    Json options = Json::array();
    for (const auto& [provider, link] : *held) {
        const bool own = pages::parse(link).host == resolverHost;
        const bool signIn = !own && !policy->gateway.empty();
        options.push_back({{"provider", provider},
                           {"url", signIn ? throughGateway(*policy, link) : link},
                           {"destination_url", link},
                           {"authentication_required", signIn},
                           {"auto_open", own || signIn}});
    }
    for (std::size_t i = 1; i < routes.size(); ++i)
        options.push_back(std::move(routes[i]));
    const auto best = std::ranges::find_if(
        options, [](const Json& option) { return option.at("auto_open") == true; });
    // Links to other hosts are shown, but a person has to choose one.
    (*result)["browser_open_allowed"] = options.empty() || best != options.end();
    if (options.empty()) {
        result->erase("institution_url");
        (*result)["selected_url"] = target;
        (*result)["authentication_required"] = false;
    } else {
        const auto& chosen = best == options.end() ? options.front() : *best;
        (*result)["institution_url"] = (*result)["selected_url"] = chosen.at("url");
        (*result)["authentication_required"] = chosen.at("authentication_required");
    }
    (*result)["access_options"] = std::move(options);
    return result;
}
} // namespace paperbridge
