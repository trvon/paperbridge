#include <nlohmann/json.hpp>
#include <paperbridge/app/records.hpp>
#include <paperbridge/app/yams.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace paperbridge {
// Minimal stub for unit-testing copyToYams() directly against test corpus.json fixtures.
Outcome<Json> findPaper(const fs::path& root, std::string_view id) {
    std::ifstream in(root / "corpus.json", std::ios::binary);
    if (!in)
        return std::unexpected(Failure{"not_found", "missing corpus.json"});
    const auto manifest = Json::parse(in, nullptr, false);
    if (!manifest.is_object() || !manifest.contains("papers") || !manifest.at("papers").is_array())
        return std::unexpected(Failure{"invalid_corpus", "bad corpus.json"});
    for (const auto& row : manifest.at("papers")) {
        if (row.is_object() && row.contains("paper") &&
            row.at("paper").at("metadata").at("id") == id)
            return row;
    }
    return std::unexpected(Failure{"not_found", "not found"});
}
} // namespace paperbridge

#ifndef _WIN32
namespace {
struct TempDir {
    fs::path path = fs::canonical(fs::temp_directory_path()) /
                    ("paperbridge-yams-test-" + std::to_string(std::random_device{}()));
    TempDir() { fs::create_directories(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void writeText(const fs::path& file, std::string_view content) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << content;
}

void writeCorpus(const fs::path& root, const std::string& id, const std::string& hash,
                 const std::string& filePathField, const std::string& title) {
    const Json manifest = {
        {"papers",
         Json::array({{
             {"paper",
              {
                  {"metadata", {{"id", id}, {"title", title}}},
                  {"file", {{"hash", hash}, {"path", filePathField}, {"mime", "application/pdf"}}},
              }},
         }})}};
    writeText(root / "corpus.json", manifest.dump(2) + '\n');
}
} // namespace

TEST_CASE("copyToYams rejects invalid hash, unsafe extension, and symlinked file without running yams") {
    const TempDir dir;
    const auto root = dir.path / "corpus";
    fs::create_directories(root);

    // Fake yams binary that records invocations via a marker file.
    const auto fakeBin = dir.path / "bin";
    const auto marker = dir.path / "yams-invoked";
    const auto fakeYams = fakeBin / "yams";
    writeText(fakeYams, "#!/bin/sh\necho invoked > \"" + marker.string() +
                            "\"\nprintf '{\"hash\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}\\n'\n");
    REQUIRE(chmod(fakeYams.c_str(), 0700) == 0);

    const std::string oldPath = std::getenv("PATH") ? std::getenv("PATH") : "";
    const std::string oldHome = std::getenv("HOME") ? std::getenv("HOME") : "";
    const std::string oldXdg = std::getenv("XDG_CONFIG_HOME") ? std::getenv("XDG_CONFIG_HOME") : "";
    const bool hadXdg = std::getenv("XDG_CONFIG_HOME") != nullptr;

    setenv("HOME", dir.path.c_str(), 1);
    setenv("XDG_CONFIG_HOME", (dir.path / "config").c_str(), 1);
    setenv("PATH", (fakeBin.string() + ":/usr/bin:/bin").c_str(), 1);
    writeText(dir.path / "config" / "paperbridge" / "config.toml",
              "paperseed_yams_enabled = true\n");

    struct EnvRestore {
        std::string path, home, xdg;
        bool hadXdg;
        ~EnvRestore() {
            setenv("PATH", path.c_str(), 1);
            setenv("HOME", home.c_str(), 1);
            if (hadXdg)
                setenv("XDG_CONFIG_HOME", xdg.c_str(), 1);
            else
                unsetenv("XDG_CONFIG_HOME");
        }
    } restore{oldPath, oldHome, oldXdg, hadXdg};

    const std::string id = "0123456789ab";
    const std::string validHash = "0123456789abcdef" + std::string(48, '0');

    SECTION("invalid hash (traversal / short / uppercase)") {
        for (const std::string& badHash :
             {std::string("../etc/passwd"), std::string("short"),
              "0123456789ABCDEF" + std::string(48, '0')}) {
            writeCorpus(root, id, badHash, "paper.pdf", "Valid Title");
            Json result = Json::object();
            paperbridge::copyToYams(root, id, {}, result);
            CHECK(result.value("yams_indexed", true) == false);
            CHECK_FALSE(fs::exists(marker));
        }
    }

    SECTION("unsafe extension") {
        for (const std::string badPath : {"paper.pdf;evil", "paper..pdf", "paper.p$df"}) {
            writeCorpus(root, id, validHash, badPath, "Valid Title");
            Json result = Json::object();
            paperbridge::copyToYams(root, id, {}, result);
            CHECK(result.value("yams_indexed", true) == false);
            CHECK_FALSE(fs::exists(marker));
        }
    }

    SECTION("symlinked file leaf") {
        const auto outside = dir.path / "outside.pdf";
        writeText(outside, "%PDF-1.4\n%%EOF\n");
        const auto shard = root / "files" / validHash.substr(0, 2);
        fs::create_directories(shard);
        const auto symLeaf = shard / (validHash + ".pdf");
        fs::create_symlink(outside, symLeaf);

        writeCorpus(root, id, validHash, symLeaf.string(), "Valid Title");
        Json result = Json::object();
        paperbridge::copyToYams(root, id, {}, result);
        CHECK(result.contains("yams_indexed"));
        CHECK(result.at("yams_indexed") == false);
        CHECK_FALSE(fs::exists(marker));
    }

    SECTION("valid regular file invokes yams (positive control)") {
        const auto shard = root / "files" / validHash.substr(0, 2);
        fs::create_directories(shard);
        const auto realFile = shard / (validHash + ".pdf");
        writeText(realFile, "%PDF-1.4\n%%EOF\n");

        writeCorpus(root, id, validHash, realFile.string(), "Valid Title");
        Json result = Json::object();
        paperbridge::copyToYams(root, id, {}, result);
        CHECK(fs::exists(marker));
        CHECK(result.contains("yams_indexed"));
    }
}
#endif
