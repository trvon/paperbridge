#include <paperbridge/app/policy.hpp>

#include <toml++/toml.hpp>

#include <charconv>
#include <cstdlib>
#include <string>

namespace paperbridge {
namespace {
namespace fs = std::filesystem;

fs::path environmentPath(const char* name) {
    const auto* value = std::getenv(name);
    return value ? fs::path(value) : fs::path{};
}

fs::path baseDirectory(const char* variable, const char* fallback) {
    auto base = environmentPath(variable);
    if (base.is_absolute()) {
        return base;
    }
    auto home = environmentPath("HOME");
    return home.is_absolute() ? home / fallback : fs::path{};
}
std::expected<toml::table, const char*> readConfig() {
    auto config = environmentPath("PAPERBRIDGE_CONFIG");
    const bool explicitConfig = !config.empty();
    if (!explicitConfig) {
        auto base = baseDirectory("XDG_CONFIG_HOME", ".config");
        if (!base.empty()) {
            config = base / "paperbridge/config.toml";
#ifdef __APPLE__
            // Where earlier versions keep it on macOS.
            const auto home = environmentPath("HOME");
            if (environmentPath("XDG_CONFIG_HOME").empty() && !fs::exists(config))
                config = home / "Library/Application Support/paperbridge/config.toml";
#endif
        }
    }
    try {
        if (explicitConfig || (!config.empty() && fs::exists(config))) {
            if (!fs::is_regular_file(config)) {
                return std::unexpected("Check PAPERBRIDGE_CONFIG. Expected a readable TOML file.");
            }
            return toml::parse_file(config.string());
        }
        return toml::table{};
    } catch (const toml::parse_error&) {
        return std::unexpected("Check config.toml syntax and file permissions.");
    } catch (const fs::filesystem_error&) {
        return std::unexpected("Check config.toml permissions.");
    }
}
} // namespace

std::expected<std::string, const char*> providerCredential(std::string field, bool fixture) {
    std::string env = fixture ? "PAPERBRIDGE_FIXTURE_" : "PAPERBRIDGE_";
    for (char c : field)
        env += c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
    if (const auto* value = std::getenv(env.c_str()))
        return std::string(value);
    if (fixture)
        return std::string{};
    auto settings = readConfig();
    if (!settings)
        return std::unexpected(settings.error());
    return (*settings)[field].value_or(std::string{});
}

bool permitted(Permission permission) {
    struct Rule {
        const char *env, *field;
        bool standard;
    };
    constexpr Rule rules[] = {{"PAPERBRIDGE_ALLOW_PROVIDERS", "allow_providers", true},
                              {"PAPERBRIDGE_ALLOW_ZOTERO", "allow_zotero", true},
                              {"PAPERBRIDGE_ALLOW_WRITES", "allow_writes", false},
                              {"PAPERBRIDGE_ALLOW_BROWSER", "allow_browser", false}};
    const auto& rule = rules[static_cast<std::size_t>(permission)];
    if (const auto* value = std::getenv(rule.env))
        return std::string_view(value) == "1";
    const auto settings = readConfig();
    if (!settings)
        return false;
    const auto value = (*settings)[rule.field];
    return value ? value.value_or(false) : rule.standard;
}

std::string pdfExtractor() {
    std::string path;
    if (const auto* value = std::getenv("PAPERBRIDGE_PDFTOTEXT"))
        path = value;
    else if (const auto settings = readConfig())
        path = (*settings)["pdftotext"].value_or(std::string{});
    return path.starts_with('/') ? path : std::string{};
}

std::expected<LibraryPolicy, const char*> resolveLibraryPolicy() {
    if (!permitted(Permission::Library))
        return std::unexpected("Set allow_zotero = true in config.toml to read the library.");
    auto cfg = readConfig();
    if (!cfg)
        return std::unexpected(cfg.error());
    auto setting = [&](const char* env, const char* field, std::string fallback = "") {
        if (auto* value = std::getenv(env))
            return std::string(value);
        if (!cfg->contains(field))
            return fallback;
        return (*cfg)[field].value_or(std::string{});
    };
    auto mode = setting("PAPERBRIDGE_BACKEND_MODE", "backend_mode", "cloud");
    bool cloud = mode == "cloud";
    auto type = setting("PAPERBRIDGE_LIBRARY_TYPE", "library_type", "user");
    bool group = type == "group";
    if ((!cloud && mode != "local" && mode != "hybrid") || (type != "user" && !(cloud && group)))
        return std::unexpected("Select a user library or a cloud group.");
    const auto* field = group ? "group_id" : "user_id";
    auto id = std::to_string((*cfg)[field].value_or<int64_t>(cloud ? -1 : 0));
    if (auto* overrideId = std::getenv(group ? "PAPERBRIDGE_GROUP_ID" : "PAPERBRIDGE_USER_ID"))
        id = overrideId;
    if (id.empty() || id.size() > 18 || id.find_first_not_of("0123456789") != id.npos ||
        (cloud && id.front() == '0'))
        return std::unexpected("Set a numeric library ID.");
    auto base =
        cloud
            ? setting("PAPERBRIDGE_CLOUD_API_BASE", "cloud_api_base", "https://api.zotero.org")
            : setting("PAPERBRIDGE_LOCAL_API_BASE", "local_api_base", "http://127.0.0.1:23119/api");
    while (base.ends_with('/'))
        base.pop_back();
    constexpr std::string_view prefix = "http://127.0.0.1:";
    const bool loopback = base.starts_with(prefix);
    if (loopback) {
        const auto* begin = base.data() + prefix.size();
        const auto* end = base.data() + base.size();
        unsigned port = 0;
        auto [tail, ec] = std::from_chars(begin, end, port);
        if (ec != std::errc{} || !port || port > 65535 ||
            std::string_view(tail, end) != (cloud ? "" : "/api"))
            return std::unexpected("Check numeric loopback port and path.");
    } else if (!cloud || base != "https://api.zotero.org")
        return std::unexpected("Use the official cloud API or numeric loopback desktop API.");
    std::string key;
    if (cloud) {
        if (loopback) {
            const auto* fixture = std::getenv("PAPERBRIDGE_LOOPBACK_FIXTURE_KEY");
            if (fixture)
                key = fixture;
        } else
            key = setting("PAPERBRIDGE_API_KEY", "api_key");
        if (key.empty() || key.size() > 256 ||
            key.find_first_not_of(
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != key.npos)
            return std::unexpected("Set a valid key for the selected cloud endpoint.");
    }
    return LibraryPolicy{mode, base + (group ? "/groups/" : "/users/") + id, std::move(key), cloud};
}

std::expected<InstitutionPolicy, const char*> resolveInstitutionPolicy() {
    auto settings = readConfig();
    if (!settings)
        return std::unexpected(settings.error());
    auto setting = [&](const char* env, const char* field) {
        if (const auto* value = std::getenv(env))
            return std::string(value);
        return (*settings)[field].value_or(std::string{});
    };
    InstitutionPolicy policy{
        setting("PAPERBRIDGE_INSTITUTION_ACCESS_MODE", "institution_access_mode"), {}, {}, {}};
    if (policy.mode.empty() || policy.mode == "off") {
        policy.mode = "off";
        return policy;
    }
    if (policy.mode != "fallback" && policy.mode != "prefer")
        return std::unexpected("Set institution_access_mode to off, fallback or prefer.");
    auto endpoint = [](std::string_view url) {
        const auto authority = url.substr(0, url.find_first_of("/?#", 8));
        return url.starts_with("https://") && authority.size() > 8 && !authority.contains('@') &&
               url.find_first_of(" \\\r\n\t") == url.npos;
    };
    auto kind = [](std::string_view url) {
        const auto host = url.substr(8, url.find_first_of("/?#", 8) - 8);
        if (host == "go.openathens.net")
            return "open_athens";
        const auto query = url.find('?');
        const bool login = url.substr(0, query).ends_with("/login") ||
                           (query != url.npos && url.substr(query).contains("url="));
        return login ? "ezproxy" : "";
    };
    policy.resolver = setting("PAPERBRIDGE_INSTITUTION_RESOLVER_URL", "institution_resolver_url");
    policy.gateway = setting("PAPERBRIDGE_INSTITUTION_GATEWAY_URL", "institution_gateway_url");
    auto legacy = setting("PAPERBRIDGE_INSTITUTION_ACCESS_URL", "institution_access_url");
    for (const auto* url : {&policy.resolver, &policy.gateway, &legacy})
        if (!url->empty() && !endpoint(*url))
            return std::unexpected(
                "Institution URLs must be absolute HTTPS URLs without credentials.");
    if (!legacy.empty()) {
        auto& target = *kind(legacy) ? policy.gateway : policy.resolver;
        if (target.empty())
            target = std::move(legacy);
    }
    if (!policy.gateway.empty()) {
        policy.gatewayKind = kind(policy.gateway);
        if (policy.gatewayKind.empty())
            return std::unexpected(
                "institution_gateway_url must be an EZproxy login or OpenAthens redirector URL.");
    }
    return policy;
}

std::expected<GrimmoryPolicy, const char*> resolveGrimmoryPolicy() {
    auto settings = readConfig();
    if (!settings) {
        return std::unexpected(settings.error());
    }
    auto root = (*settings)["grimmory_opds_url"].value_or(std::string{});
    while (root.ends_with('/')) {
        root.pop_back();
    }
    auto path = (*settings)["grimmory_snapshot_dir"].value_or(std::string{});
    if (settings->contains("grimmory_snapshot_dir") &&
        (path.contains('\0') || !fs::path(path).is_absolute())) {
        return std::unexpected("Set grimmory_snapshot_dir to an absolute private directory.");
    }
    return GrimmoryPolicy{std::move(root), std::move(path)};
}

std::expected<LocalPolicy, const char*> resolveLocalPolicy(const fs::path& overrideRoot) {
    if (!overrideRoot.empty()) {
        return LocalPolicy{overrideRoot};
    }
    auto root = environmentPath("PAPERBRIDGE_PAPERSEED_CORPUS_ROOT");
    if (!root.empty()) {
        return LocalPolicy{root};
    }
    auto settings = readConfig();
    if (!settings) {
        return std::unexpected(settings.error());
    }
    if (settings->contains("paperseed_corpus_root")) {
        auto path = (*settings)["paperseed_corpus_root"].value<std::string>();
        if (!path || path->empty() || path->contains('\0')) {
            return std::unexpected("Set paperseed_corpus_root to a nonempty path.");
        }
        return LocalPolicy{*path};
    }
    auto base = baseDirectory("XDG_DATA_HOME", ".local/share");
    if (base.empty()) {
        return std::unexpected("Set XDG_DATA_HOME or use --corpus DIR.");
    }
    return LocalPolicy{base / "paperbridge/paperseed"};
}

} // namespace paperbridge
