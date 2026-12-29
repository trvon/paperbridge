#pragma once

#include <paperbridge/app/open.hpp>

#include <filesystem>

namespace paperbridge {

[[nodiscard]] std::expected<std::string, const char*> providerCredential(std::string field,
                                                                         bool fixture);
// Reading public sources and a configured Zotero library is allowed unless a setting turns it off.
// Changing the library and using the browser need a setting that turns them on. An environment
// variable (1 or 0) overrides config.toml.
enum class Permission { Providers, Library, Writes, Browser };
[[nodiscard]] bool offlineMode();
[[nodiscard]] bool permitted(Permission permission);
// The absolute path of a pdftotext to use instead of the built-in reader, or empty.
[[nodiscard]] std::string pdfExtractor();

struct LibraryPolicy {
    std::string mode;
    std::string endpoint;
    std::string key;
    bool cloud;
};
// Mode hybrid reads from Zotero on this computer and changes the cloud library.
enum class LibraryUse { Read, Change };
[[nodiscard]] std::expected<LibraryPolicy, const char*>
resolveLibraryPolicy(LibraryUse use = LibraryUse::Read);

struct InstitutionPolicy {
    std::string mode;
    std::string resolver;
    std::string gateway;
    std::string gatewayKind;
};
[[nodiscard]] std::expected<InstitutionPolicy, const char*> resolveInstitutionPolicy();

struct GrimmoryPolicy {
    std::string root;
    std::filesystem::path snapshots;
};

[[nodiscard]] std::expected<GrimmoryPolicy, const char*> resolveGrimmoryPolicy();

// Where the Chrome for paper fetches keeps its sign-in. Empty without a home directory.
[[nodiscard]] std::filesystem::path browserProfile();

struct LocalPolicy {
    std::filesystem::path corpus;
    static constexpr Capability available[] = {{Source::Paperseed, View::Metadata},
                                               {Source::Paperseed, View::Fulltext}};
};

// Config errors never include TOML input, which can contain provider credentials.
[[nodiscard]] std::expected<LocalPolicy, const char*>
resolveLocalPolicy(const std::filesystem::path& overrideRoot);

} // namespace paperbridge
