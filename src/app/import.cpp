#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdlib>
#include <optional>
#include <thread>
#include <utility>
#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/discovery.hpp>
#include <paperbridge/app/import.hpp>
#include <paperbridge/app/open.hpp>
#include <paperbridge/app/pdf.hpp>
#include <paperbridge/app/platform.hpp>

namespace paperbridge {
namespace {
namespace fs = std::filesystem;
// Existing records keep their field order.
using Json = nlohmann::ordered_json;
using Clock = std::chrono::steady_clock;
using platform::DirectoryLock;
using platform::StagedFile;
using platform::syncDirectory;

constexpr std::size_t maxBytes = 64 * 1024 * 1024;
constexpr Failure unwritable{"corpus_unwritable", "Could not save to the corpus. Check its "
                                                  "permissions and free space, then import again."};
constexpr Failure damaged{"invalid_corpus", "A stored file does not match its hash. Restore or "
                                            "remove that file, then import again."};
constexpr Failure notPdf{"invalid_input",
                         "The file is not a PDF: it has no %PDF- header. Check the download."};
constexpr Failure notText{"invalid_input", "The file is not UTF-8 text. Convert it, or store it "
                                           "without text using --no-fulltext."};
constexpr Failure noExtractor{"pdf_extractor_unavailable",
                              "The PDF reader did not start. Check pdftotext in "
                              "config.toml, or import with --no-fulltext."};
constexpr Failure noPdfText{"pdf_extraction_failed",
                            "No readable PDF text. An encrypted PDF needs pdftotext in "
                            "config.toml. Use --no-fulltext to store the file without text."};

struct FileType {
    std::string extension;
    const char* mime;
    bool text;
};

FileType fileType(const fs::path& name) {
    auto extension = name.extension().string();
    auto lower = extension;
    std::ranges::transform(lower, lower.begin(),
                           [](char c) { return c >= 'A' && c <= 'Z' ? c | 32 : c; });
    if (extension == ".")
        extension.clear();
    // PDF readers look for the lowercase name.
    if (lower == ".pdf")
        return {lower, "application/pdf", true};
    if (lower == ".txt")
        return {extension, "text/plain", true};
    if (lower == ".md")
        return {extension, "text/markdown", true};
    return {std::move(extension), "application/octet-stream", false};
}

Json* findRecord(Json& manifest, const std::string& id) {
    for (auto& row : manifest.at("papers"))
        if (usableRecord(row) && row.at("paper").at("metadata").at("id") == id)
            return &row;
    return nullptr;
}

Outcome<std::string> readManifest(const fs::path& root) {
    const auto file = root / "corpus.json";
    if (fs::symlink_status(file).type() == fs::file_type::not_found)
        return std::string(R"({"papers":[]})");
    if (!fs::is_regular_file(fs::symlink_status(file)))
        return std::unexpected(kInvalidCorpus);
    return loadFile(file);
}

Outcome<Json> parseManifest(const std::string& raw) {
    auto manifest = Json::parse(raw, nullptr, false);
    if (!manifest.is_object() || !manifest.contains("papers") || !manifest.at("papers").is_array())
        return std::unexpected(kInvalidCorpus);
    return manifest;
}

// Where files are written before they get their name. Not a link to elsewhere.
Outcome<fs::path> staging(const fs::path& root) {
    auto dir = root / ".staging";
    fs::create_directory(dir);
    if (platform::isLink(dir))
        return std::unexpected(unwritable);
    return dir;
}

// Content-addressed files never change. Reuse a matching copy and refuse a
// different one.
Outcome<void> storeBlob(const fs::path& root, const fs::path& file, const std::string& data) {
    const auto shard = file.parent_path(), kind = shard.parent_path();
    for (const auto& dir : {kind, shard}) {
        fs::create_directory(dir);
        if (platform::isLink(dir))
            return std::unexpected(kInvalidCorpus);
    }
    if (fs::symlink_status(file).type() == fs::file_type::not_found) {
        const auto dir = staging(root);
        if (!dir || StagedFile(*dir, "import-", data).create(file) == StagedFile::Created::No)
            return std::unexpected(unwritable);
        if (!syncDirectory(shard) || !syncDirectory(kind) || !syncDirectory(root))
            return std::unexpected(unwritable);
    }
    auto stored = loadFile(file);
    if (!stored || *stored != data)
        return std::unexpected(damaged);
    return {};
}

Outcome<void> publishManifest(const fs::path& root, const std::string& data) {
    const auto file = root / "corpus.json";
    const auto dir = staging(root);
    if (!dir || !StagedFile(*dir, "import-", data, file).replace(file) || !syncDirectory(root))
        return std::unexpected(unwritable);
    return {};
}

// Excludes other C++ imports. The Rust release takes no lock.
Outcome<void> lockCorpus(DirectoryLock& lock, const std::stop_token& stop,
                         Clock::time_point deadline) {
    for (auto state = lock.acquire(); state != DirectoryLock::State::Held; state = lock.acquire()) {
        if (state == DirectoryLock::State::Failed)
            return std::unexpected(unwritable);
        if (stop.stop_requested())
            return std::unexpected(kCancelled);
        if (Clock::now() >= deadline)
            return std::unexpected(
                Failure{"corpus_busy", "Another command is changing this corpus. Try again."});
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return {};
}

Outcome<std::string> readText(const ImportRequest& request, const FileType& type) {
    if (type.extension == ".pdf") {
        auto text = extractPdf(request.bytes, request.stop, request.deadline);
        if (!text) {
            const std::string_view code = text.error().code;
            if (code == "pdf_extractor_unavailable")
                return std::unexpected(noExtractor);
            if (code == "pdf_extraction_failed")
                return std::unexpected(noPdfText);
        }
        return text;
    }
    if (!request.bytes.empty() && !readPage(request.bytes, 0, 1, request.stop))
        return std::unexpected(request.stop.stop_requested() ? kCancelled : notText);
    return request.bytes;
}

struct Record {
    std::string hash;
    fs::path file, text;
    FileType type;
    bool hasText;
};

// The stored files of a removed record. The manifest's own paths are never
// used: an edited or moved manifest could name files outside the corpus.
std::vector<fs::path> ownFiles(const fs::path& root, const Json& row) {
    const auto& paper = row.at("paper");
    if (!paper.contains("file"))
        return {};
    const auto& file = paper.at("file");
    const auto hash = file.value("hash", "");
    if (hash.size() != 64 || hash.find_first_not_of("0123456789abcdef") != hash.npos)
        return {};
    const auto shard = hash.substr(0, 2);
    const auto name = hash + fs::path(file.value("path", "")).extension().string();
    return {root / "files" / shard / name, root / "text" / shard / (hash + ".txt")};
}

// Where the share manifest of a paper is, unless seeds is a link.
std::optional<fs::path> sharePath(const fs::path& root, const std::string& id) {
    if (id.size() != 12 || id.find_first_not_of("0123456789abcdef") != id.npos ||
        platform::isLink(root / "seeds"))
        return std::nullopt;
    return root / "seeds" / (id + ".json");
}

struct Merged {
    std::string manifest;
    Imported result;
    std::vector<fs::path> unused;
};

// Take out the matching records and list the files that no other record uses.
void dropRecords(Json& manifest, const fs::path& root, auto matches, Merged& merged) {
    Json kept = Json::array(), dropped = Json::array();
    for (auto& row : manifest.at("papers"))
        (usableRecord(row) && matches(row.at("paper").at("metadata")) ? dropped : kept)
            .push_back(std::move(row));
    for (const auto& row : dropped) {
        merged.result.replaced.push_back(row.at("paper").at("metadata").at("id"));
        const auto files = ownFiles(root, row);
        const bool shared = !files.empty() && std::ranges::any_of(kept, [&](const Json& other) {
            // A damaged row may still name these files.
            if (!usableRecord(other))
                return other.dump(-1, ' ', false, Json::error_handler_t::replace)
                    .contains(files.front().stem().string());
            const auto theirs = ownFiles(root, other);
            return !theirs.empty() && theirs.back() == files.back();
        });
        if (!shared)
            merged.unused.insert(merged.unused.end(), files.begin(), files.end());
    }
    manifest["papers"] = std::move(kept);
}

// The paper is already saved, so a file that cannot be removed is only left
// unused.
void removeFiles(const std::vector<fs::path>& files) {
    std::error_code ignored;
    for (const auto& file : files) {
        const auto shard = file.parent_path(), kind = shard.parent_path();
        if (platform::isLink(kind) || platform::isLink(shard) ||
            fs::symlink_status(file, ignored).type() != fs::file_type::regular)
            continue;
        fs::remove(file, ignored);
    }
}

bool isEmptyValue(const Json& value) {
    return value.is_null() ||
           (value.is_string() && value.get_ref<const std::string&>().empty()) ||
           (value.is_array() && value.empty()) ||
           (value.is_object() && value.empty());
}

// Reads no files, so equal manifests give equal results.
Outcome<Merged> mergeRecord(Json manifest, const fs::path& root, const Record& record,
                            const ImportRequest& request) {
    const auto id = record.hash.substr(0, 12);
    auto* row = findRecord(manifest, id);
    if (row) {
        const auto file = row->at("paper").find("file");
        if (file != row->at("paper").end() && file->value("hash", record.hash) != record.hash)
            return std::unexpected(Failure{
                "id_conflict", "A different stored file already uses this paper ID. Use another "
                               "corpus with --corpus DIR."});
        auto& existing = row->at("paper").at("metadata");
        for (const auto& [key, value] : request.metadata.items()) {
            if (key == "id")
                continue;
            const auto current = existing.find(key);
            const bool hasExisting = current != existing.end() && !isEmptyValue(*current);
            if (isEmptyValue(value) && hasExisting)
                continue;
            if (key == "license" && hasExisting && value.is_string() &&
                (value == "unknown" || value == "user-owned-private") &&
                current->is_string() && *current != "unknown" && *current != "user-owned-private")
                continue;
            existing[key] = value;
        }
    } else {
        Json metadata = {{"id", id}};
        for (const auto* key : {"title",      "doi",            "arxiv_id",  "isbn",
                                "work_type",  "item_type",      "authors",   "year",
                                "venue",      "volume",         "issue",     "number",
                                "pages",      "publisher",      "address",   "article_number",
                                "pmid",       "pmcid",          "abstract_note", "license",
                                "source_url"}) {
            const std::string_view field = key;
            if (request.metadata.contains(key))
                metadata[key] = request.metadata.at(key);
            else if (field == "title")
                metadata[key] = request.name.stem().string();
            else if (field == "license")
                metadata[key] = "user-owned-private";
            else if (field == "authors")
                metadata[key] = Json::array();
            else if (field == "doi" || field == "year" || field == "venue" || field == "source_url")
                metadata[key] = nullptr;
        }
        auto& papers = manifest.at("papers");
        papers.push_back({{"paper", {{"metadata", std::move(metadata)}}}});
        row = &papers.back();
    }
    auto& file = row->at("paper")["file"];
    file["hash"] = record.hash;
    file["path"] = record.file.string();
    file["size_bytes"] = request.bytes.size();
    file["mime"] = record.type.mime;
    if (record.hasText)
        (*row)["full_text_path"] = record.text.string();
    Merged merged;
    merged.result.paper = row->at("paper");
    if (request.replaceCopies) {
        const auto doi = normalizedDoi(request.metadata.value("doi", ""));
        // Titles are not compared: different papers share them.
        if (!doi.empty())
            dropRecords(
                manifest, root,
                [&](const Json& metadata) {
                    const auto known = metadata.find("doi");
                    return metadata.at("id") != id && known != metadata.end() &&
                           known->is_string() && normalizedDoi(known->get<std::string>()) == doi;
                },
                merged);
    }
    merged.manifest = manifest.dump(2) + '\n';
    if (merged.manifest.size() > maxBytes)
        return std::unexpected(
            Failure{"corpus_full", "corpus.json is at its 64 MiB limit. Use another corpus."});
    return merged;
}
} // namespace

namespace {
bool usable(const auto& row) {
    auto textOrAbsent = [](const auto& object, const char* key) {
        const auto it = object.find(key);
        return it == object.end() || it->is_string();
    };
    if (!row.is_object() || !row.contains("paper") || !row.at("paper").is_object())
        return false;
    const auto& paper = row.at("paper");
    const auto metadata = paper.find("metadata"), file = paper.find("file");
    if (metadata == paper.end() || !metadata->is_object())
        return false;
    const auto id = metadata->find("id"), title = metadata->find("title"),
               doi = metadata->find("doi");
    if (id == metadata->end() || !id->is_string() || title == metadata->end() ||
        !title->is_string() || (doi != metadata->end() && !doi->is_null() && !doi->is_string()))
        return false;
    const auto& key = id->template get_ref<const std::string&>();
    return key.size() == 12 && key.find_first_not_of("0123456789abcdef") == key.npos &&
           (file == paper.end() || (file->is_object() && textOrAbsent(*file, "hash") &&
                                    textOrAbsent(*file, "mime") && textOrAbsent(*file, "path")));
}
} // namespace

bool usableRecord(const nlohmann::json& row) {
    return usable(row);
}
bool usableRecord(const nlohmann::ordered_json& row) {
    return usable(row);
}

std::string licenseName(std::string_view value) {
    std::string name;
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first != value.npos)
        name = value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
    for (auto& c : name)
        c = static_cast<char>(c >= 'A' && c <= 'Z' ? c | 32 : c);
    // Only these spellings are recognized. Anything else must not imply a
    // license.
    constexpr std::pair<std::string_view, const char*> known[] = {
        {"cc0", "cc0"},
        {"cc-zero", "cc0"},
        {"cc-by", "cc-by"},
        {"cc by", "cc-by"},
        {"cc-by-sa", "cc-by-sa"},
        {"cc by sa", "cc-by-sa"},
        {"public-domain", "public-domain"},
        {"public domain", "public-domain"},
        {"user-owned-private", "user-owned-private"},
        {"user-owned", "user-owned-private"},
        {"private", "user-owned-private"}};
    for (const auto& [spelling, license] : known)
        if (name == spelling)
            return license;
    return "unknown";
}

Outcome<Imported> importPaper(const fs::path& directory, const ImportRequest& request) try {
    if (request.bytes.size() > maxBytes)
        return std::unexpected(Failure{"invalid_input", "Import a file up to 64 MiB."});
    try {
        (void)Json{request.metadata, request.name.string()}.dump();
    } catch (const Json::exception&) {
        return std::unexpected(Failure{"invalid_input", "Use UTF-8 for the title and filename."});
    }
    const auto root = fs::absolute(directory).lexically_normal();
    Record record{contentHash(request.bytes), {}, {}, fileType(request.name), false};
    const auto id = record.hash.substr(0, 12);

    // Refuse bad input and an unreadable manifest before writing anything.
    auto raw = readManifest(root);
    if (!raw)
        return std::unexpected(raw.error());
    auto manifest = parseManifest(*raw);
    if (!manifest)
        return std::unexpected(manifest.error());
    if (auto* row = findRecord(*manifest, id); row && !record.type.text) {
        // Do not lose a known type because this copy has a different name.
        const auto file = row->at("paper").find("file");
        if (file != row->at("paper").end())
            record.type = fileType(file->value("path", request.name.string()));
    }
    if (record.type.extension == ".pdf" && !request.bytes.starts_with("%PDF-"))
        return std::unexpected(notPdf);
    const auto shard = record.hash.substr(0, 2);
    record.file = root / "files" / shard / (record.hash + record.type.extension);
    record.text = root / "text" / shard / (record.hash + ".txt");
    std::optional<std::string> text;
    bool extracted = false;
    if (fs::symlink_status(record.text).type() != fs::file_type::not_found) {
        auto stored = loadText(root, id, record.hash);
        if (!stored)
            return std::unexpected(stored.error());
        text = std::move(*stored);
    } else if (request.fulltext && record.type.text) {
        auto read = readText(request, record.type);
        if (!read)
            return std::unexpected(read.error());
        text = std::move(*read);
        extracted = true;
    }
    record.hasText = text.has_value();
    auto merged = mergeRecord(std::move(*manifest), root, record, request);
    if (!merged)
        return std::unexpected(merged.error());

    fs::create_directories(root);
    DirectoryLock lock(root);
    if (auto locked = lockCorpus(lock, request.stop, request.deadline); !locked)
        return std::unexpected(locked.error());
    if (auto stored = storeBlob(root, record.file, request.bytes); !stored)
        return std::unexpected(stored.error());
    if (text)
        if (auto stored = storeBlob(root, record.text, *text); !stored)
            return std::unexpected(stored.error());
    // Read again under the lock, after the slow writes, so other imports are
    // kept. The record appears only once its files are on disk.
    auto latest = readManifest(root);
    if (!latest)
        return std::unexpected(latest.error());
    if (*latest != *raw) {
        manifest = parseManifest(*latest);
        if (!manifest)
            return std::unexpected(manifest.error());
        merged = mergeRecord(std::move(*manifest), root, record, request);
        if (!merged)
            return std::unexpected(merged.error());
    }
    if (auto published = publishManifest(root, merged->manifest); !published)
        return std::unexpected(published.error());
    // Still under the lock, or another import could be storing the same file
    // again.
    removeFiles(merged->unused);
    merged->result.extracted = extracted;
    return std::move(merged->result);
} catch (const Json::exception&) {
    return std::unexpected(kInvalidCorpus);
} catch (const fs::filesystem_error&) {
    return std::unexpected(unwritable);
}

Outcome<Json> removePaper(const fs::path& directory, const std::string& id) try {
    const auto root = fs::absolute(directory).lexically_normal();
    DirectoryLock lock(root);
    if (auto locked = lockCorpus(lock, {}, Clock::now() + std::chrono::seconds(60)); !locked)
        return std::unexpected(locked.error());
    auto raw = readManifest(root);
    if (!raw)
        return std::unexpected(raw.error());
    auto manifest = parseManifest(*raw);
    if (!manifest)
        return std::unexpected(manifest.error());
    const auto* row = findRecord(*manifest, id);
    if (!row)
        return std::unexpected(Failure{"not_found", "The corpus has no such paper."});
    auto paper = row->at("paper");
    Merged merged;
    dropRecords(
        *manifest, root, [&](const Json& metadata) { return metadata.at("id") == id; }, merged);
    if (auto published = publishManifest(root, manifest->dump(2) + '\n'); !published)
        return std::unexpected(published.error());
    removeFiles(merged.unused);
    if (paper.contains("file") && paper.at("file").is_object()) {
        if (const auto hash = paper.at("file").find("hash");
            hash != paper.at("file").end() && hash->is_string())
            static_cast<void>(removeFromIndex(root, hash->get_ref<const std::string&>()));
    }
    std::error_code ignored;
    if (const auto share = sharePath(root, id); share)
        fs::remove(*share, ignored);
    return paper;
} catch (const Json::exception&) {
    return std::unexpected(kInvalidCorpus);
} catch (const fs::filesystem_error&) {
    return std::unexpected(unwritable);
}

Outcome<void> noteYamsHash(const fs::path& directory, const std::string& id,
                           const std::string& hash, const std::stop_token& stop) try {
    const auto root = fs::absolute(directory).lexically_normal();
    DirectoryLock lock(root);
    if (auto locked = lockCorpus(lock, stop, Clock::now() + std::chrono::seconds(30)); !locked)
        return locked;
    auto raw = readManifest(root);
    if (!raw)
        return std::unexpected(raw.error());
    auto manifest = parseManifest(*raw);
    if (!manifest)
        return std::unexpected(manifest.error());
    auto* row = findRecord(*manifest, id);
    if (!row)
        return std::unexpected(Failure{"not_found", "The corpus has no such paper."});
    (*row)["yams_hash"] = hash;
    return publishManifest(root, manifest->dump(2) + '\n');
} catch (const Json::exception&) {
    return std::unexpected(kInvalidCorpus);
} catch (const fs::filesystem_error&) {
    return std::unexpected(unwritable);
}

Outcome<Json> sharePaper(const fs::path& directory, const std::string& id, bool save) try {
    const auto root = fs::absolute(directory).lexically_normal();
    std::optional<DirectoryLock> held;
    if (save) {
        held.emplace(root);
        auto locked = lockCorpus(*held, {}, Clock::now() + std::chrono::seconds(60));
        if (!locked)
            return std::unexpected(locked.error());
    }
    auto raw = readManifest(root);
    if (!raw)
        return std::unexpected(raw.error());
    auto manifest = parseManifest(*raw);
    if (!manifest)
        return std::unexpected(manifest.error());
    const auto* row = findRecord(*manifest, id);
    if (!row)
        return std::unexpected(Failure{"not_found", "The corpus has no such paper."});
    const auto& metadata = row->at("paper").at("metadata");
    const auto license = metadata.value("license", "");
    if (license != "cc0" && license != "cc-by" && license != "cc-by-sa" &&
        license != "public-domain")
        return std::unexpected(Failure{"not_shareable",
                                       "This paper's license does not allow sharing. If it does, "
                                       "add the file again with --license."});
    const auto& file = row->at("paper").at("file");
    const auto files = ownFiles(root, *row);
    if (files.empty())
        return std::unexpected(kInvalidCorpus);
    auto stored = loadFile(files.front());
    if (!stored || contentHash(*stored) != file.at("hash").get<std::string>())
        return std::unexpected(damaged);
    Json result = {{"paper_id", id},
                   {"title", metadata.at("title")},
                   {"hash", file.at("hash")},
                   {"path", files.front().string()},
                   {"size_bytes", stored->size()},
                   {"license", license},
                   {"reason", "license permits redistribution/seeding"}};
    if (save) {
        fs::create_directory(root / "seeds");
        const auto target = sharePath(root, id);
        const auto dir = staging(root);
        if (!target || !dir || !StagedFile(*dir, "import-", result.dump(2) + '\n').replace(*target))
            return std::unexpected(unwritable);
    }
    return result;
} catch (const Json::exception&) {
    return std::unexpected(kInvalidCorpus);
} catch (const fs::filesystem_error&) {
    return std::unexpected(unwritable);
}

} // namespace paperbridge
