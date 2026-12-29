#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/platform.hpp>

#include <sqlite3.h>
#include <blake3.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <memory>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace paperbridge {
namespace fs = std::filesystem;

Outcome<std::string> loadFile(const fs::path& file) {
    constexpr auto kMaxBytes = 64 * 1024 * 1024;
    std::error_code ec;
    const auto status = fs::symlink_status(file, ec);
    if (ec || !fs::is_regular_file(status)) {
        return std::unexpected(
            Failure{"not_found", "Missing local file. Check --corpus and the requested view."});
    }
    std::ifstream input(file, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size < 0 || size > kMaxBytes) {
        return std::unexpected(
            Failure{"unreadable", "Check file permissions and the 64 MiB input limit."});
    }
    std::string contents(static_cast<std::size_t>(size), '\0');
    if (!input.seekg(0).read(contents.data(), size)) {
        return std::unexpected(Failure{"unreadable", "Could not read the complete local file."});
    }
    return contents;
}

std::string contentHash(std::string_view bytes) {
    blake3_hasher state;
    blake3_hasher_init(&state);
    blake3_hasher_update(&state, bytes.data(), bytes.size());
    unsigned char digest[BLAKE3_OUT_LEN];
    blake3_hasher_finalize(&state, digest, sizeof(digest));
    constexpr auto hex = "0123456789abcdef";
    std::string result;
    result.reserve(BLAKE3_OUT_LEN * 2);
    for (auto b : digest) {
        result += hex[b >> 4];
        result += hex[b & 15];
    }
    return result;
}

namespace {
Outcome<std::string> loadBlob(const fs::path& root, std::string_view id, const std::string& hash,
                              bool pdf) {
    // A moved corpus may still contain absolute paths to its original location.
    // Derive the text location from the content hash, never from a stored path.
    if (hash.size() != 64 || id.size() != 12 || !hash.starts_with(id) ||
        hash.find_first_not_of("0123456789abcdef") != std::string::npos) {
        return std::unexpected(kInvalidCorpus);
    }
    const auto dir = root / (pdf ? "files" : "text");
    auto shard = dir / hash.substr(0, 2);
    if (platform::isLink(dir) || platform::isLink(shard)) {
        return std::unexpected(kInvalidCorpus);
    }
    const auto file = shard / (hash + (pdf ? ".pdf" : ".txt"));
    if (platform::isLink(file))
        return std::unexpected(kInvalidCorpus);
    return loadFile(file);
}

} // namespace
Outcome<std::string> loadText(const fs::path& root, std::string_view id, const std::string& hash) {
    return loadBlob(root, id, hash, false);
}
Outcome<std::string> loadPdf(const fs::path& root, std::string_view id, const std::string& hash) {
    auto bytes = loadBlob(root, id, hash, true);
    if (!bytes)
        return bytes;
    if (contentHash(*bytes) != hash)
        return std::unexpected(kInvalidCorpus);
    return bytes;
}

namespace {
using Database = std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)>;
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
constexpr auto kIndexName = "paperbridge-fts.sqlite3";
constexpr Failure kIndexError{
    "index_error",
    "Check corpus permissions and SQLite FTS5 support, then rebuild the index with reindex."};

// Ends inside a write transaction. Stays in rollback-journal mode so no -wal/-shm sidecars
// appear in a corpus shared with Rust rollback checks.
constexpr auto kIndexSchema = R"sql(
    BEGIN IMMEDIATE;
    CREATE TABLE IF NOT EXISTS manifest (hash TEXT NOT NULL UNIQUE);
    CREATE VIRTUAL TABLE IF NOT EXISTS bodies USING fts5(body, content='');
    COMMIT;
    BEGIN IMMEDIATE;
)sql";
constexpr auto kInsertKey = "INSERT INTO manifest(hash,rowid) VALUES(?,?)";
constexpr auto kInsertBody = "INSERT INTO bodies(body,rowid) VALUES(?,?)";

Outcome<Database> openIndex(const fs::path& path, int flags) {
    // Resolve the selected root (e.g. macOS /var -> /private/var), not the index itself.
    std::error_code ec;
    const auto parent = fs::canonical(path.parent_path(), ec);
    if (ec) {
        return std::unexpected(kIndexError);
    }
    const auto file = parent / path.filename();
    sqlite3* raw = nullptr;
    const auto rc =
        sqlite3_open_v2(file.string().c_str(), &raw, flags | SQLITE_OPEN_NOFOLLOW, nullptr);
    Database db(raw, sqlite3_close_v2);
    if (rc != SQLITE_OK) {
        return std::unexpected(kIndexError);
    }
    sqlite3_busy_timeout(raw, 5000); // Another import can be writing.
    return db;
}

Statement prepare(sqlite3* db, const char* sql) {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);
    return Statement(stmt, sqlite3_finalize);
}

bool bindText(sqlite3_stmt* stmt, std::string_view value) {
    return sqlite3_bind_text64(stmt, 1, value.data(), value.size(), SQLITE_TRANSIENT,
                               SQLITE_UTF8) == SQLITE_OK;
}

bool insertRow(sqlite3_stmt* stmt, const std::string& value, sqlite3_int64 row) {
    return sqlite3_reset(stmt) == SQLITE_OK && bindText(stmt, value) &&
           sqlite3_bind_int64(stmt, 2, row) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_DONE;
}

std::string quoteFtsPhrase(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 2);
    out += '"';
    for (char c : text) {
        if (c == '"') {
            out += '"';
        }
        out += c;
    }
    out += '"';
    return out;
}

std::string buildFtsQuery(std::string_view query) {
    auto isAsciiSpace = [](char c) {
        return std::isspace(static_cast<unsigned char>(c)) != 0;
    };
    while (!query.empty() && isAsciiSpace(query.front())) {
        query.remove_prefix(1);
    }
    while (!query.empty() && isAsciiSpace(query.back())) {
        query.remove_suffix(1);
    }
    if (query.empty()) {
        return {};
    }
    // Preserve explicit exact-phrase queries wrapped in a single pair of double quotes.
    if (query.size() >= 2 && query.front() == '"' && query.back() == '"') {
        auto inner = query.substr(1, query.size() - 2);
        if (inner.find('"') == std::string_view::npos) {
            while (!inner.empty() && isAsciiSpace(inner.front())) {
                inner.remove_prefix(1);
            }
            while (!inner.empty() && isAsciiSpace(inner.back())) {
                inner.remove_suffix(1);
            }
            return inner.empty() ? std::string{} : quoteFtsPhrase(inner);
        }
    }
    // Split on ASCII whitespace and punctuation while keeping ASCII alphanumerics and
    // non-ASCII UTF-8 bytes intact; quote every token so FTS5 operators (AND/OR/NOT/NEAR/:/^*)
    // are always treated as literal terms.
    constexpr std::size_t kMaxTerms = 64;
    std::vector<std::string_view> terms;
    std::unordered_set<std::string_view> seen;
    std::size_t pos = 0;
    while (pos < query.size() && terms.size() < kMaxTerms) {
        auto isTermByte = [](unsigned char uc) {
            return uc >= 0x80U || std::isalnum(uc) != 0;
        };
        while (pos < query.size() && !isTermByte(static_cast<unsigned char>(query[pos]))) {
            ++pos;
        }
        const std::size_t start = pos;
        while (pos < query.size() && isTermByte(static_cast<unsigned char>(query[pos]))) {
            ++pos;
        }
        if (pos > start) {
            const auto term = query.substr(start, pos - start);
            if (seen.insert(term).second) {
                terms.push_back(term);
            }
        }
    }
    if (terms.empty()) {
        return quoteFtsPhrase(query);
    }
    std::string ftsQuery;
    for (std::size_t i = 0; i < terms.size(); ++i) {
        if (i > 0) {
            ftsQuery += " AND ";
        }
        ftsQuery += quoteFtsPhrase(terms[i]);
        std::size_t codePoints = 0;
        for (char c : terms[i]) {
            if ((static_cast<unsigned char>(c) & 0xc0U) != 0x80U) {
                ++codePoints;
            }
        }
        if (codePoints >= 4) {
            ftsQuery += '*';
        }
    }
    return ftsQuery;
}

Outcome<sqlite3_int64> maxBodiesRowid(sqlite3* db) {
    auto stmt = prepare(db, "SELECT COALESCE(MAX(rowid), 0) FROM bodies");
    if (!stmt || sqlite3_step(stmt.get()) != SQLITE_ROW) {
        return std::unexpected(kIndexError);
    }
    return sqlite3_column_int64(stmt.get(), 0);
}
} // namespace

Outcome<std::size_t> rebuildIndex(const fs::path& root, std::span<const CachedPaper> papers) {
    auto connection = openIndex(root / kIndexName, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    if (!connection) {
        return std::unexpected(connection.error());
    }
    auto* db = connection->get();
    // A first failed import leaves a usable empty schema. On any early return
    // statements finalize before close rolls back the uncommitted generation.
    constexpr auto clear = R"sql(
        DELETE FROM manifest;
        INSERT INTO bodies(bodies) VALUES('delete-all');
    )sql";
    if (sqlite3_exec(db, kIndexSchema, nullptr, nullptr, nullptr) != SQLITE_OK ||
        sqlite3_exec(db, clear, nullptr, nullptr, nullptr) != SQLITE_OK) {
        return std::unexpected(kIndexError);
    }
    auto keys = prepare(db, kInsertKey);
    auto bodies = prepare(db, kInsertBody);
    if (!keys || !bodies) {
        return std::unexpected(kIndexError);
    }
    std::set<std::string_view> ids;
    sqlite3_int64 count = 0;
    for (const auto& paper : papers) {
        if (!ids.insert(paper.id).second) {
            return std::unexpected(kInvalidCorpus);
        }
        if (!paper.fullText) {
            continue;
        }
        auto body = loadText(root, paper.id, paper.hash);
        if (!body) {
            return std::unexpected(body.error());
        }
        ++count;
        if (!insertRow(keys.get(), paper.hash, count) || !insertRow(bodies.get(), *body, count)) {
            return std::unexpected(kIndexError);
        }
    }
    if (sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
        return std::unexpected(kIndexError);
    }
    return static_cast<std::size_t>(count);
}

Outcome<void> updateIndex(const fs::path& root, std::span<const CachedPaper> papers) {
    auto connection = openIndex(root / kIndexName, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    if (!connection)
        return std::unexpected(connection.error());
    auto* db = connection->get();
    if (sqlite3_exec(db, kIndexSchema, nullptr, nullptr, nullptr) != SQLITE_OK)
        return std::unexpected(kIndexError);
    std::unordered_set<std::string> known;
    sqlite3_int64 last = 0;
    {
        auto rows = prepare(db, "SELECT hash, rowid FROM manifest");
        int rc = SQLITE_ERROR;
        while (rows && (rc = sqlite3_step(rows.get())) == SQLITE_ROW) {
            const auto* text = sqlite3_column_text(rows.get(), 0);
            if (!text)
                return std::unexpected(kIndexError);
            known.emplace(reinterpret_cast<const char*>(text));
            last = std::max(last, sqlite3_column_int64(rows.get(), 1));
        }
        if (rc != SQLITE_DONE)
            return std::unexpected(kIndexError);
    }
    if (const auto bodiesMax = maxBodiesRowid(db); !bodiesMax) {
        return std::unexpected(bodiesMax.error());
    } else {
        last = std::max(last, *bodiesMax);
    }
    auto keys = prepare(db, kInsertKey);
    auto bodies = prepare(db, kInsertBody);
    if (!keys || !bodies)
        return std::unexpected(kIndexError);
    for (const auto& paper : papers) {
        if (!paper.fullText || known.contains(paper.hash))
            continue;
        // One damaged record must not stop the others from being searchable.
        const auto body = loadText(root, paper.id, paper.hash);
        if (!body)
            continue;
        ++last;
        if (!insertRow(keys.get(), paper.hash, last) || !insertRow(bodies.get(), *body, last))
            return std::unexpected(kIndexError);
        known.insert(paper.hash);
    }
    if (sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK)
        return std::unexpected(kIndexError);
    return {};
}

Outcome<void> indexPaper(const fs::path& root, const CachedPaper& paper) {
    auto connection = openIndex(root / kIndexName, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    if (!connection)
        return std::unexpected(connection.error());
    auto* db = connection->get();
    if (sqlite3_exec(db, kIndexSchema, nullptr, nullptr, nullptr) != SQLITE_OK)
        return std::unexpected(kIndexError);
    if (!paper.fullText) {
        if (sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK)
            return std::unexpected(kIndexError);
        return {};
    }
    {
        auto exists = prepare(db, "SELECT 1 FROM manifest WHERE hash = ?");
        if (!exists || !bindText(exists.get(), paper.hash))
            return std::unexpected(kIndexError);
        const int rc = sqlite3_step(exists.get());
        if (rc == SQLITE_ROW) {
            if (sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK)
                return std::unexpected(kIndexError);
            return {};
        }
        if (rc != SQLITE_DONE)
            return std::unexpected(kIndexError);
    }
    const auto body = loadText(root, paper.id, paper.hash);
    if (!body) {
        static_cast<void>(sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr));
        return {};
    }
    sqlite3_int64 nextRow = 1;
    {
        auto maxStmt = prepare(db, "SELECT COALESCE(MAX(rowid), 0) FROM manifest");
        if (!maxStmt || sqlite3_step(maxStmt.get()) != SQLITE_ROW)
            return std::unexpected(kIndexError);
        const auto bodiesMax = maxBodiesRowid(db);
        if (!bodiesMax)
            return std::unexpected(bodiesMax.error());
        nextRow = std::max(sqlite3_column_int64(maxStmt.get(), 0), *bodiesMax) + 1;
    }
    auto keys = prepare(db, kInsertKey);
    auto bodies = prepare(db, kInsertBody);
    if (!keys || !bodies || !insertRow(keys.get(), paper.hash, nextRow) ||
        !insertRow(bodies.get(), *body, nextRow))
        return std::unexpected(kIndexError);
    if (sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK)
        return std::unexpected(kIndexError);
    return {};
}

Outcome<void> removeFromIndex(const fs::path& root, std::string_view hash) {
    if (hash.empty()) {
        return {};
    }
    const auto path = root / kIndexName;
    std::error_code ec;
    if (!fs::exists(path, ec) || ec) {
        return {};
    }
    auto connection = openIndex(path, SQLITE_OPEN_READWRITE);
    if (!connection) {
        return std::unexpected(connection.error());
    }
    auto* db = connection->get();
    if (sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) {
        return std::unexpected(kIndexError);
    }
    {
        auto table = prepare(db, "SELECT 1 FROM sqlite_schema WHERE name='manifest'");
        if (!table) {
            return std::unexpected(kIndexError);
        }
        const int probe = sqlite3_step(table.get());
        if (probe == SQLITE_DONE) {
            if (sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
                return std::unexpected(kIndexError);
            }
            return {};
        }
        if (probe != SQLITE_ROW) {
            return std::unexpected(kIndexError);
        }
    }
    auto stmt = prepare(db, "DELETE FROM manifest WHERE hash = ?");
    if (!stmt || !bindText(stmt.get(), hash) || sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return std::unexpected(kIndexError);
    }
    if (sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
        return std::unexpected(kIndexError);
    }
    return {};
}

Outcome<void> matchBodies(const fs::path& root, const SearchRequest& request,
                          std::span<CachedPaper> papers) {
    const auto path = root / kIndexName;
    std::error_code existsEc;
    if (papers.empty() || !fs::exists(path, existsEc) || existsEc) {
        return {};
    }
    const auto ftsQuery = buildFtsQuery(request.query);
    if (ftsQuery.empty()) {
        for (auto& paper : papers) {
            paper.bodyMatch = false;
            paper.bodyScore = 0.0;
        }
        return {};
    }
    auto interrupted = [&request] { return request.stop.stop_requested() || request.expired(); };
    auto connection = openIndex(path, SQLITE_OPEN_READONLY);
    if (!connection) {
        return std::unexpected(connection.error());
    }
    sqlite3_progress_handler(
        connection->get(), 1000,
        [](void* context) -> int { return (*static_cast<decltype(interrupted)*>(context))(); },
        &interrupted);
    {
        // The first import creates the file a moment before the tables. It has no texts yet.
        auto table = prepare(connection->get(), "SELECT 1 FROM sqlite_schema WHERE name='bodies'");
        if (!table)
            return std::unexpected(kIndexError);
        const int probe = sqlite3_step(table.get());
        if (interrupted())
            return std::unexpected(request.stop.stop_requested() ? kCancelled : kTimeout);
        if (probe == SQLITE_DONE)
            return {};
        if (probe != SQLITE_ROW)
            return std::unexpected(kIndexError);
    }
    auto stmt = prepare(connection->get(),
                        "SELECT m.hash, bm25(bodies) FROM bodies JOIN manifest m "
                        "ON m.rowid = bodies.rowid WHERE bodies MATCH ? ORDER BY bm25(bodies)");
    if (interrupted())
        return std::unexpected(request.stop.stop_requested() ? kCancelled : kTimeout);
    if (!stmt || !bindText(stmt.get(), ftsQuery)) {
        return std::unexpected(kIndexError);
    }
    std::unordered_map<std::string, double> matches;
    int rc;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        const auto* hash = sqlite3_column_text(stmt.get(), 0);
        if (!hash || sqlite3_column_bytes(stmt.get(), 0) != 64) {
            return std::unexpected(kIndexError);
        }
        const double raw = sqlite3_column_double(stmt.get(), 1);
        const double relevance = std::isfinite(raw) ? std::max(0.0, -raw) : 0.0;
        const double score = 0.001 + 0.779 * (relevance / (1.0 + relevance));
        auto [it, inserted] =
            matches.emplace(std::string(reinterpret_cast<const char*>(hash), 64), score);
        if (!inserted && score > it->second) {
            it->second = score;
        }
    }
    if (interrupted())
        return std::unexpected(request.stop.stop_requested() ? kCancelled : kTimeout);
    if (rc != SQLITE_DONE) {
        return std::unexpected(kIndexError);
    }
    for (auto& paper : papers) {
        if (interrupted())
            return std::unexpected(request.stop.stop_requested() ? kCancelled : kTimeout);
        if (paper.fullText && paper.hash.starts_with(paper.id)) {
            if (const auto it = matches.find(paper.hash); it != matches.end()) {
                paper.bodyMatch = true;
                paper.bodyScore = it->second;
                continue;
            }
        }
        paper.bodyMatch = false;
        paper.bodyScore = 0.0;
    }
    return {};
}

} // namespace paperbridge
