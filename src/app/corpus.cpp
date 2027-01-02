#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/platform.hpp>

#include <nlohmann/json.hpp>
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
    // Compact FTS5 b-tree segments into a single optimal level before commit.
    static_cast<void>(
        sqlite3_exec(db, "INSERT INTO bodies(bodies) VALUES('optimize')", nullptr, nullptr, nullptr));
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

namespace {
constexpr auto kCatalogCacheSchema = R"sql(
    CREATE TABLE IF NOT EXISTS catalog_meta (
        id INTEGER PRIMARY KEY CHECK (id = 1),
        device INTEGER NOT NULL,
        node INTEGER NOT NULL,
        size INTEGER NOT NULL,
        mtime INTEGER NOT NULL,
        ctime INTEGER NOT NULL,
        damaged INTEGER NOT NULL
    );
    CREATE TABLE IF NOT EXISTS catalog_cache (
        seq INTEGER PRIMARY KEY,
        id TEXT NOT NULL,
        title TEXT NOT NULL,
        doi TEXT NOT NULL,
        arxiv_id TEXT NOT NULL,
        isbn TEXT NOT NULL,
        year TEXT NOT NULL,
        venue TEXT NOT NULL,
        url TEXT NOT NULL,
        hash TEXT NOT NULL,
        full_text INTEGER NOT NULL,
        pdf INTEGER NOT NULL,
        yams INTEGER NOT NULL,
        authors_json TEXT NOT NULL,
        abstract_text TEXT NOT NULL,
        summary_json TEXT NOT NULL DEFAULT '',
        title_folded TEXT NOT NULL DEFAULT '',
        row_json TEXT NOT NULL DEFAULT '',
        doi_norm TEXT NOT NULL DEFAULT '',
        arxiv_norm TEXT NOT NULL DEFAULT '',
        isbn_norm TEXT NOT NULL DEFAULT ''
    );
)sql";

bool catalogMetaMatches(sqlite3* db, const platform::FileStamp& stamp, std::size_t* damagedOut) {
    auto stmt = prepare(
        db, "SELECT device, node, size, mtime, ctime, damaged FROM catalog_meta WHERE id = 1");
    if (!stmt || sqlite3_step(stmt.get()) != SQLITE_ROW)
        return false;
    const auto dev = static_cast<std::uint64_t>(sqlite3_column_int64(stmt.get(), 0));
    const auto node = static_cast<std::uint64_t>(sqlite3_column_int64(stmt.get(), 1));
    const auto size = static_cast<std::uint64_t>(sqlite3_column_int64(stmt.get(), 2));
    const auto mtime = sqlite3_column_int64(stmt.get(), 3);
    const auto ctime = sqlite3_column_int64(stmt.get(), 4);
    const auto dmg = sqlite3_column_int64(stmt.get(), 5);
    if (dev != stamp.device || node != stamp.node || size != stamp.size ||
        mtime != stamp.modified.count() || ctime != stamp.changed.count() || dmg < 0)
        return false;
    if (damagedOut)
        *damagedOut = static_cast<std::size_t>(dmg);
    return true;
}

std::string colString(sqlite3_stmt* stmt, int col) {
    const auto* txt = sqlite3_column_text(stmt, col);
    if (!txt)
        return {};
    return std::string(reinterpret_cast<const char*>(txt),
                       static_cast<std::size_t>(sqlite3_column_bytes(stmt, col)));
}

struct ReadTx {
    sqlite3* db = nullptr;
    bool active = false;
    explicit ReadTx(sqlite3* conn) : db(conn) {
        active = db && sqlite3_exec(db, "BEGIN", nullptr, nullptr, nullptr) == SQLITE_OK;
    }
    ~ReadTx() {
        if (active && db)
            static_cast<void>(sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr));
    }
    ReadTx(const ReadTx&) = delete;
    ReadTx& operator=(const ReadTx&) = delete;
};
} // namespace

std::optional<CatalogStats> readCachedCatalogStats(const fs::path& root) {
    const auto manifest = root / "corpus.json";
    const auto stamp = platform::fileStamp(manifest);
    if (!stamp)
        return std::nullopt;
    const auto indexPath = root / kIndexName;
    std::error_code ec;
    if (!fs::exists(indexPath, ec) || ec)
        return std::nullopt;
    auto connection = openIndex(indexPath, SQLITE_OPEN_READONLY);
    if (!connection)
        return std::nullopt;
    auto* db = connection->get();
    ReadTx tx(db);
    if (!tx.active)
        return std::nullopt;
    std::size_t damaged = 0;
    if (!catalogMetaMatches(db, *stamp, &damaged))
        return std::nullopt;
    auto countStmt = prepare(db, "SELECT COUNT(*) FROM catalog_cache");
    if (!countStmt || sqlite3_step(countStmt.get()) != SQLITE_ROW)
        return std::nullopt;
    const auto count = sqlite3_column_int64(countStmt.get(), 0);
    if (count < 0)
        return std::nullopt;
    return CatalogStats{.count = static_cast<std::size_t>(count), .damaged = damaged};
}

std::optional<CachedCorpusStats> readCachedCatalogCorpusStats(const fs::path& root) {
    const auto manifest = root / "corpus.json";
    const auto stamp = platform::fileStamp(manifest);
    if (!stamp)
        return std::nullopt;
    const auto indexPath = root / kIndexName;
    std::error_code ec;
    if (!fs::exists(indexPath, ec) || ec)
        return std::nullopt;
    auto connection = openIndex(indexPath, SQLITE_OPEN_READONLY);
    if (!connection)
        return std::nullopt;
    auto* db = connection->get();
    ReadTx tx(db);
    if (!tx.active)
        return std::nullopt;
    CachedCorpusStats stats{};
    if (!catalogMetaMatches(db, *stamp, &stats.damaged))
        return std::nullopt;
    if (auto verStmt = prepare(db, "PRAGMA user_version");
        !verStmt || sqlite3_step(verStmt.get()) != SQLITE_ROW ||
        sqlite3_column_int64(verStmt.get(), 0) < 3)
        return std::nullopt;

    {
        auto agg = prepare(
            db,
            "SELECT "
            "COUNT(*), "
            "COALESCE(SUM(CASE WHEN pdf != 0 THEN 1 ELSE 0 END), 0), "
            "COALESCE(SUM(CASE WHEN full_text != 0 THEN 1 ELSE 0 END), 0), "
            "COALESCE(SUM(CASE WHEN yams != 0 THEN 1 ELSE 0 END), 0), "
            "COALESCE(SUM(CASE WHEN doi != '' THEN 1 ELSE 0 END), 0), "
            "COALESCE(SUM(CASE WHEN arxiv_id != '' THEN 1 ELSE 0 END), 0), "
            "COALESCE(SUM(CASE WHEN authors_json != '' AND authors_json != '[]' THEN 1 ELSE 0 "
            "END), 0), "
            "COALESCE(SUM(CASE WHEN venue != '' THEN 1 ELSE 0 END), 0), "
            "COALESCE(SUM(CASE WHEN length(year) >= 4 AND substr(year, 1, 4) GLOB "
            "'[12][0-9][0-9][0-9]' THEN 1 ELSE 0 END), 0), "
            "COALESCE(SUM(CASE WHEN authors_json = '' OR authors_json = '[]' "
            "OR NOT (length(year) >= 4 AND substr(year, 1, 4) GLOB '[12][0-9][0-9][0-9]') "
            "OR venue = '' "
            "OR substr(title, 1, 16) = 'Recovered paper ' "
            "THEN 1 ELSE 0 END), 0) "
            "FROM catalog_cache");
        if (!agg || sqlite3_step(agg.get()) != SQLITE_ROW)
            return std::nullopt;
        auto readCount = [&](int col, std::size_t& dst) -> bool {
            const auto v = sqlite3_column_int64(agg.get(), col);
            if (v < 0)
                return false;
            dst = static_cast<std::size_t>(v);
            return true;
        };
        if (!readCount(0, stats.papers) || !readCount(1, stats.withPdf) ||
            !readCount(2, stats.withFullText) || !readCount(3, stats.withYams) ||
            !readCount(4, stats.withDoi) || !readCount(5, stats.withArxiv) ||
            !readCount(6, stats.withAuthors) || !readCount(7, stats.withVenue) ||
            !readCount(8, stats.withYear) || !readCount(9, stats.incompleteMetadata))
            return std::nullopt;
    }

    {
        auto yrs = prepare(
            db,
            "SELECT substr(year, 1, 4) AS y, COUNT(*) "
            "FROM catalog_cache "
            "WHERE length(year) >= 4 AND substr(year, 1, 4) GLOB '[12][0-9][0-9][0-9]' "
            "GROUP BY y ORDER BY y ASC");
        if (!yrs)
            return std::nullopt;
        int rc = SQLITE_OK;
        while ((rc = sqlite3_step(yrs.get())) == SQLITE_ROW) {
            const auto cnt = sqlite3_column_int64(yrs.get(), 1);
            if (cnt < 0)
                return std::nullopt;
            stats.years.emplace(colString(yrs.get(), 0), static_cast<std::size_t>(cnt));
        }
        if (rc != SQLITE_DONE)
            return std::nullopt;
    }

    {
        auto venues = prepare(
            db,
            "SELECT venue, COUNT(*) AS c "
            "FROM catalog_cache "
            "WHERE venue != '' "
            "GROUP BY venue ORDER BY c DESC, venue ASC LIMIT 10");
        if (!venues)
            return std::nullopt;
        stats.topVenues.reserve(10);
        int rc = SQLITE_OK;
        while ((rc = sqlite3_step(venues.get())) == SQLITE_ROW) {
            const auto cnt = sqlite3_column_int64(venues.get(), 1);
            if (cnt < 0)
                return std::nullopt;
            stats.topVenues.emplace_back(colString(venues.get(), 0), static_cast<std::size_t>(cnt));
        }
        if (rc != SQLITE_DONE)
            return std::nullopt;
    }

    return stats;
}

std::optional<std::vector<std::string>>
readCachedCatalogSummaries(const fs::path& root, std::size_t offset, std::size_t limit,
                           std::size_t* totalOut, std::size_t* damagedOut) {
    const auto manifest = root / "corpus.json";
    const auto stamp = platform::fileStamp(manifest);
    if (!stamp)
        return std::nullopt;
    const auto indexPath = root / kIndexName;
    std::error_code ec;
    if (!fs::exists(indexPath, ec) || ec)
        return std::nullopt;
    auto connection = openIndex(indexPath, SQLITE_OPEN_READONLY);
    if (!connection)
        return std::nullopt;
    auto* db = connection->get();
    ReadTx tx(db);
    if (!tx.active)
        return std::nullopt;
    std::size_t damaged = 0;
    if (!catalogMetaMatches(db, *stamp, &damaged))
        return std::nullopt;
    std::size_t totalVal = 0;
    if (totalOut) {
        auto countStmt = prepare(db, "SELECT COUNT(*) FROM catalog_cache");
        if (!countStmt || sqlite3_step(countStmt.get()) != SQLITE_ROW)
            return std::nullopt;
        const auto cnt = sqlite3_column_int64(countStmt.get(), 0);
        if (cnt < 0)
            return std::nullopt;
        totalVal = static_cast<std::size_t>(cnt);
    }
    auto stmt =
        prepare(db, "SELECT summary_json FROM catalog_cache ORDER BY seq LIMIT ? OFFSET ?");
    if (!stmt)
        return std::nullopt;
    const sqlite3_int64 sqlLimit =
        limit > static_cast<std::size_t>(std::numeric_limits<sqlite3_int64>::max())
            ? -1
            : static_cast<sqlite3_int64>(limit);
    const sqlite3_int64 sqlOffset =
        offset > static_cast<std::size_t>(std::numeric_limits<sqlite3_int64>::max())
            ? std::numeric_limits<sqlite3_int64>::max()
            : static_cast<sqlite3_int64>(offset);
    if (sqlite3_bind_int64(stmt.get(), 1, sqlLimit) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, sqlOffset) != SQLITE_OK)
        return std::nullopt;
    std::vector<std::string> out;
    if (limit <= 4096)
        out.reserve(limit);
    int rc = SQLITE_OK;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        auto s = colString(stmt.get(), 0);
        if (s.empty())
            return std::nullopt;
        out.push_back(std::move(s));
    }
    if (rc != SQLITE_DONE)
        return std::nullopt;
    if (totalOut)
        *totalOut = totalVal;
    if (damagedOut)
        *damagedOut = damaged;
    return out;
}

std::optional<std::vector<CachedPaper>> readCachedCatalogPapers(
    const fs::path& root, std::stop_token stop, bool abstracts, std::size_t offset,
    std::size_t limit, std::size_t* totalOut, std::size_t* damagedOut) {
    const auto manifest = root / "corpus.json";
    const auto stamp = platform::fileStamp(manifest);
    if (!stamp)
        return std::nullopt;
    const auto indexPath = root / kIndexName;
    std::error_code ec;
    if (!fs::exists(indexPath, ec) || ec)
        return std::nullopt;
    auto connection = openIndex(indexPath, SQLITE_OPEN_READONLY);
    if (!connection)
        return std::nullopt;
    auto* db = connection->get();
    ReadTx tx(db);
    if (!tx.active)
        return std::nullopt;
    std::size_t damaged = 0;
    if (!catalogMetaMatches(db, *stamp, &damaged))
        return std::nullopt;
    if (auto verStmt = prepare(db, "PRAGMA user_version");
        !verStmt || sqlite3_step(verStmt.get()) != SQLITE_ROW ||
        sqlite3_column_int64(verStmt.get(), 0) < 3)
        return std::nullopt;
    std::size_t totalVal = 0;
    if (totalOut) {
        auto countStmt = prepare(db, "SELECT COUNT(*) FROM catalog_cache");
        if (!countStmt || sqlite3_step(countStmt.get()) != SQLITE_ROW)
            return std::nullopt;
        const auto cnt = sqlite3_column_int64(countStmt.get(), 0);
        if (cnt < 0)
            return std::nullopt;
        totalVal = static_cast<std::size_t>(cnt);
    }
    const char* sql =
        abstracts
            ? "SELECT id, title, doi, arxiv_id, isbn, year, venue, url, hash, full_text, pdf, "
              "yams, authors_json, abstract_text, title_folded FROM catalog_cache ORDER BY seq "
              "LIMIT ? OFFSET ?"
            : "SELECT id, title, doi, arxiv_id, isbn, year, venue, url, hash, full_text, pdf, "
              "yams, authors_json, '', title_folded FROM catalog_cache ORDER BY seq "
              "LIMIT ? OFFSET ?";
    auto stmt = prepare(db, sql);
    if (!stmt)
        return std::nullopt;
    const sqlite3_int64 sqlLimit =
        limit > static_cast<std::size_t>(std::numeric_limits<sqlite3_int64>::max())
            ? -1
            : static_cast<sqlite3_int64>(limit);
    const sqlite3_int64 sqlOffset =
        offset > static_cast<std::size_t>(std::numeric_limits<sqlite3_int64>::max())
            ? std::numeric_limits<sqlite3_int64>::max()
            : static_cast<sqlite3_int64>(offset);
    if (sqlite3_bind_int64(stmt.get(), 1, sqlLimit) != SQLITE_OK ||
        sqlite3_bind_int64(stmt.get(), 2, sqlOffset) != SQLITE_OK)
        return std::nullopt;

    std::vector<CachedPaper> papers;
    if (limit <= 4096)
        papers.reserve(limit);
    int rc = SQLITE_OK;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        if (stop.stop_requested())
            return std::nullopt;
        CachedPaper row;
        row.id = colString(stmt.get(), 0);
        row.title = colString(stmt.get(), 1);
        row.doi = colString(stmt.get(), 2);
        row.arxivId = colString(stmt.get(), 3);
        row.isbn = colString(stmt.get(), 4);
        row.year = colString(stmt.get(), 5);
        row.venue = colString(stmt.get(), 6);
        row.url = colString(stmt.get(), 7);
        row.hash = colString(stmt.get(), 8);
        row.fullText = sqlite3_column_int(stmt.get(), 9) != 0;
        row.pdf = sqlite3_column_int(stmt.get(), 10) != 0;
        row.yams = sqlite3_column_int(stmt.get(), 11) != 0;
        const auto authorsStr = colString(stmt.get(), 12);
        if (!authorsStr.empty() && authorsStr != "[]") {
            if (authorsStr.front() == '[') {
                const auto parsed = nlohmann::json::parse(authorsStr, nullptr, false);
                if (parsed.is_array()) {
                    row.authors.reserve(parsed.size());
                    for (const auto& a : parsed)
                        if (a.is_string() && !a.get_ref<const std::string&>().empty())
                            row.authors.push_back(a.get<std::string>());
                }
            } else {
                std::size_t pos = 0;
                while (pos < authorsStr.size()) {
                    const auto sep = authorsStr.find('\x1f', pos);
                    const auto len = sep == std::string::npos ? authorsStr.size() - pos : sep - pos;
                    if (len > 0)
                        row.authors.emplace_back(authorsStr.data() + pos, len);
                    if (sep == std::string::npos)
                        break;
                    pos = sep + 1;
                }
            }
        }
        if (abstracts)
            row.abstractText = colString(stmt.get(), 13);
        row.titleFolded = colString(stmt.get(), 14);
        papers.push_back(std::move(row));
    }
    if (rc != SQLITE_DONE)
        return std::nullopt;
    if (totalOut)
        *totalOut = totalVal;
    if (damagedOut)
        *damagedOut = damaged;
    return papers;
}

std::optional<CatalogRowLookup> readCachedCatalogRow(const fs::path& root, std::string_view id,
                                                     bool allowHashPrefix,
                                                     std::string_view doiNorm,
                                                     std::string_view arxivNorm,
                                                     std::string_view isbnNorm) {
    const auto manifest = root / "corpus.json";
    const auto stamp = platform::fileStamp(manifest);
    if (!stamp)
        return std::nullopt;
    const auto indexPath = root / kIndexName;
    std::error_code ec;
    if (!fs::exists(indexPath, ec) || ec)
        return std::nullopt;
    auto connection = openIndex(indexPath, SQLITE_OPEN_READONLY);
    if (!connection)
        return std::nullopt;
    auto* db = connection->get();
    ReadTx tx(db);
    if (!tx.active)
        return std::nullopt;
    if (!catalogMetaMatches(db, *stamp, nullptr))
        return std::nullopt;
    sqlite3_int64 ver = 0;
    if (auto verStmt = prepare(db, "PRAGMA user_version");
        !verStmt || sqlite3_step(verStmt.get()) != SQLITE_ROW)
        return std::nullopt;
    else
        ver = sqlite3_column_int64(verStmt.get(), 0);
    if (ver < 3)
        return std::nullopt;

    auto bindSv = [](sqlite3_stmt* s, int idx, std::string_view v) {
        return sqlite3_bind_text64(s, idx, v.data(), v.size(), SQLITE_TRANSIENT, SQLITE_UTF8) ==
               SQLITE_OK;
    };

    // 1. Exact ID match (indexed O(log N)). Use LIMIT 2 so duplicate IDs fall back to
    //    loadCatalog(), preserving openCached()'s kInvalidCorpus check on corrupt corpora.
    {
        auto stmt = prepare(db, "SELECT row_json FROM catalog_cache WHERE id = ? LIMIT 2");
        if (!stmt || !bindSv(stmt.get(), 1, id))
            return std::nullopt;
        const int rc1 = sqlite3_step(stmt.get());
        if (rc1 == SQLITE_ROW) {
            auto row = colString(stmt.get(), 0);
            if (row.empty())
                return std::nullopt;
            const int rc2 = sqlite3_step(stmt.get());
            if (rc2 != SQLITE_DONE)
                return std::nullopt;
            return CatalogRowLookup{CatalogRowStatus::Found, std::move(row)};
        }
        if (rc1 != SQLITE_DONE)
            return std::nullopt;
    }

    // 2. Hash prefix match (indexed range scan on lowercase hex hash, plus empty-hash fallback).
    std::string prefixRow;
    if (allowHashPrefix && !id.empty() &&
        id.find_first_not_of("0123456789abcdef") == std::string_view::npos) {
        std::string upper(id);
        upper.back() = static_cast<char>(upper.back() + 1);
        std::size_t hits = 0;
        auto scanPrefix = [&](const char* sql) -> bool {
            auto stmt = prepare(db, sql);
            if (!stmt || !bindSv(stmt.get(), 1, id) || !bindSv(stmt.get(), 2, upper))
                return false;
            int rc = SQLITE_OK;
            while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
                ++hits;
                if (hits == 1)
                    prefixRow = colString(stmt.get(), 0);
                if (hits >= 2)
                    return true;
            }
            return rc == SQLITE_DONE;
        };
        if (!scanPrefix("SELECT row_json FROM catalog_cache WHERE hash >= ? AND hash < ? LIMIT 2"))
            return std::nullopt;
        if (hits < 2 && !scanPrefix("SELECT row_json FROM catalog_cache WHERE hash = '' AND id >= "
                                    "? AND id < ? LIMIT 2"))
            return std::nullopt;
        if (hits >= 2)
            return CatalogRowLookup{CatalogRowStatus::Ambiguous, {}};
        if (hits == 1) {
            if (prefixRow.empty())
                return std::nullopt;
            return CatalogRowLookup{CatalogRowStatus::Found, std::move(prefixRow)};
        }
    }

    // 3. Normalized DOI / arXiv / ISBN match, preferring rows with full_text = 1 then lowest seq.
    if (!doiNorm.empty() || !arxivNorm.empty() || !isbnNorm.empty()) {
        auto queryId = [&](const char* sql, std::string_view val, std::string& bestRow,
                           bool& bestHasText, sqlite3_int64& bestSeq) -> bool {
            if (val.empty())
                return true;
            auto stmt = prepare(db, sql);
            if (!stmt || !bindSv(stmt.get(), 1, val))
                return false;
            const int rc = sqlite3_step(stmt.get());
            if (rc == SQLITE_ROW) {
                auto row = colString(stmt.get(), 0);
                const bool ft = sqlite3_column_int(stmt.get(), 1) != 0;
                const sqlite3_int64 seq = sqlite3_column_int64(stmt.get(), 2);
                if (row.empty())
                    return false;
                if (bestRow.empty() || (ft && !bestHasText) ||
                    (ft == bestHasText && seq < bestSeq)) {
                    bestRow = std::move(row);
                    bestHasText = ft;
                    bestSeq = seq;
                }
                return true;
            }
            return rc == SQLITE_DONE;
        };
        std::string bestRow;
        bool bestHasText = false;
        sqlite3_int64 bestSeq = std::numeric_limits<sqlite3_int64>::max();
        if (!queryId("SELECT row_json, full_text, seq FROM catalog_cache WHERE doi_norm = ? "
                     "ORDER BY full_text DESC, seq ASC LIMIT 1",
                     doiNorm, bestRow, bestHasText, bestSeq) ||
            !queryId("SELECT row_json, full_text, seq FROM catalog_cache WHERE arxiv_norm = ? "
                     "ORDER BY full_text DESC, seq ASC LIMIT 1",
                     arxivNorm, bestRow, bestHasText, bestSeq) ||
            !queryId("SELECT row_json, full_text, seq FROM catalog_cache WHERE isbn_norm = ? "
                     "ORDER BY full_text DESC, seq ASC LIMIT 1",
                     isbnNorm, bestRow, bestHasText, bestSeq))
            return std::nullopt;
        if (!bestRow.empty())
            return CatalogRowLookup{CatalogRowStatus::Found, std::move(bestRow)};
    }

    return CatalogRowLookup{CatalogRowStatus::NotFound, {}};
}

void syncCatalogCache(const fs::path& root, const platform::FileStamp& readStamp,
                      std::span<const CachedPaper> papers, std::size_t damaged,
                      std::span<const std::string> summaries,
                      std::span<const std::string> rawRows,
                      std::span<const CatalogNormIds> normIds) {
    try {
        const auto manifest = root / "corpus.json";
        if (platform::fileStamp(manifest) != readStamp)
            return;
        const auto indexPath = root / kIndexName;
        std::error_code ec;
        if (!fs::exists(indexPath, ec) || ec || platform::isLink(indexPath))
            return;
        auto connection = openIndex(indexPath, SQLITE_OPEN_READWRITE);
        if (!connection)
            return;
        auto* db = connection->get();
        if (sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK)
            return;
        if (sqlite3_exec(db, kCatalogCacheSchema, nullptr, nullptr, nullptr) != SQLITE_OK) {
            static_cast<void>(sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr));
            return;
        }
        // Upgrade older catalog_cache tables that lacked newer columns.
        bool upgraded = false;
        for (const char* colSql : {
                 "ALTER TABLE catalog_cache ADD COLUMN summary_json TEXT NOT NULL DEFAULT ''",
                 "ALTER TABLE catalog_cache ADD COLUMN title_folded TEXT NOT NULL DEFAULT ''",
                 "ALTER TABLE catalog_cache ADD COLUMN row_json TEXT NOT NULL DEFAULT ''",
                 "ALTER TABLE catalog_cache ADD COLUMN doi_norm TEXT NOT NULL DEFAULT ''",
                 "ALTER TABLE catalog_cache ADD COLUMN arxiv_norm TEXT NOT NULL DEFAULT ''",
                 "ALTER TABLE catalog_cache ADD COLUMN isbn_norm TEXT NOT NULL DEFAULT ''",
             }) {
            if (sqlite3_exec(db, colSql, nullptr, nullptr, nullptr) == SQLITE_OK)
                upgraded = true;
        }
        if (sqlite3_exec(
                db,
                "CREATE INDEX IF NOT EXISTS idx_catalog_id ON catalog_cache(id);"
                "CREATE INDEX IF NOT EXISTS idx_catalog_hash ON catalog_cache(hash);"
                "CREATE INDEX IF NOT EXISTS idx_catalog_doi ON catalog_cache(doi_norm);"
                "CREATE INDEX IF NOT EXISTS idx_catalog_arxiv ON catalog_cache(arxiv_norm);"
                "CREATE INDEX IF NOT EXISTS idx_catalog_isbn ON catalog_cache(isbn_norm);",
                nullptr, nullptr, nullptr) != SQLITE_OK) {
            static_cast<void>(sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr));
            return;
        }
        // Track schema version via PRAGMA user_version so punctuation-only titles (whose folded
        // form is legitimately empty) do not trigger repeated rebuilds.
        constexpr sqlite3_int64 kCatalogCacheVersion = 3;
        sqlite3_int64 currentVer = 0;
        if (auto verStmt = prepare(db, "PRAGMA user_version");
            verStmt && sqlite3_step(verStmt.get()) == SQLITE_ROW)
            currentVer = sqlite3_column_int64(verStmt.get(), 0);
        bool needsRefresh = upgraded || currentVer < kCatalogCacheVersion;
        if (!needsRefresh && !summaries.empty()) {
            auto emptyCheck =
                prepare(db, "SELECT 1 FROM catalog_cache WHERE summary_json = '' LIMIT 1");
            if (!emptyCheck || sqlite3_step(emptyCheck.get()) == SQLITE_ROW)
                needsRefresh = true;
        }
        if (!needsRefresh && !rawRows.empty()) {
            auto emptyRow = prepare(db, "SELECT 1 FROM catalog_cache WHERE row_json = '' LIMIT 1");
            if (!emptyRow || sqlite3_step(emptyRow.get()) == SQLITE_ROW)
                needsRefresh = true;
        }
        if (!needsRefresh && catalogMetaMatches(db, readStamp, nullptr)) {
            static_cast<void>(sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr));
            return;
        }
        if (sqlite3_exec(db, "DELETE FROM catalog_cache; DELETE FROM catalog_meta;", nullptr,
                         nullptr, nullptr) != SQLITE_OK) {
            static_cast<void>(sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr));
            return;
        }
        auto ins = prepare(
            db,
            "INSERT INTO catalog_cache(seq, id, title, doi, arxiv_id, isbn, year, venue, url, "
            "hash, full_text, pdf, yams, authors_json, abstract_text, summary_json, title_folded, "
            "row_json, doi_norm, arxiv_norm, isbn_norm) "
            "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
        if (!ins) {
            static_cast<void>(sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr));
            return;
        }
        auto bindCol = [](sqlite3_stmt* s, int idx, std::string_view v) {
            return sqlite3_bind_text64(s, idx, v.data(), v.size(), SQLITE_TRANSIENT, SQLITE_UTF8) ==
                   SQLITE_OK;
        };
        sqlite3_int64 seq = 0;
        for (std::size_t idx = 0; idx < papers.size(); ++idx) {
            const auto& p = papers[idx];
            bool needsJsonAuthors = !p.authors.empty() && !p.authors.front().empty() &&
                                    p.authors.front().front() == '[';
            if (!needsJsonAuthors) {
                for (const auto& a : p.authors) {
                    if (a.find('\x1f') != std::string::npos) {
                        needsJsonAuthors = true;
                        break;
                    }
                }
            }
            std::string authorsPacked;
            if (needsJsonAuthors) {
                authorsPacked = nlohmann::json(p.authors).dump();
            } else {
                for (std::size_t a = 0; a < p.authors.size(); ++a) {
                    if (a > 0)
                        authorsPacked.push_back('\x1f');
                    authorsPacked += p.authors[a];
                }
            }
            const std::string_view summary =
                idx < summaries.size() ? std::string_view(summaries[idx]) : std::string_view{};
            const std::string_view rawRow =
                idx < rawRows.size() ? std::string_view(rawRows[idx]) : std::string_view{};
            const auto foldedTitle =
                p.titleFolded.empty() ? foldedTitleWords(p.title) : p.titleFolded;
            const std::string_view doiNorm =
                idx < normIds.size() ? std::string_view(normIds[idx].doi) : std::string_view{};
            const std::string_view arxivNorm =
                idx < normIds.size() ? std::string_view(normIds[idx].arxiv) : std::string_view{};
            const std::string_view isbnNorm =
                idx < normIds.size() ? std::string_view(normIds[idx].isbn) : std::string_view{};
            if (sqlite3_reset(ins.get()) != SQLITE_OK ||
                sqlite3_bind_int64(ins.get(), 1, seq++) != SQLITE_OK ||
                !bindCol(ins.get(), 2, p.id) || !bindCol(ins.get(), 3, p.title) ||
                !bindCol(ins.get(), 4, p.doi) || !bindCol(ins.get(), 5, p.arxivId) ||
                !bindCol(ins.get(), 6, p.isbn) || !bindCol(ins.get(), 7, p.year) ||
                !bindCol(ins.get(), 8, p.venue) || !bindCol(ins.get(), 9, p.url) ||
                !bindCol(ins.get(), 10, p.hash) ||
                sqlite3_bind_int(ins.get(), 11, p.fullText ? 1 : 0) != SQLITE_OK ||
                sqlite3_bind_int(ins.get(), 12, p.pdf ? 1 : 0) != SQLITE_OK ||
                sqlite3_bind_int(ins.get(), 13, p.yams ? 1 : 0) != SQLITE_OK ||
                !bindCol(ins.get(), 14, authorsPacked) || !bindCol(ins.get(), 15, p.abstractText) ||
                !bindCol(ins.get(), 16, summary) || !bindCol(ins.get(), 17, foldedTitle) ||
                !bindCol(ins.get(), 18, rawRow) || !bindCol(ins.get(), 19, doiNorm) ||
                !bindCol(ins.get(), 20, arxivNorm) || !bindCol(ins.get(), 21, isbnNorm) ||
                sqlite3_step(ins.get()) != SQLITE_DONE) {
                static_cast<void>(sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr));
                return;
            }
        }
        auto meta = prepare(db,
                            "INSERT INTO catalog_meta(id, device, node, size, mtime, ctime, "
                            "damaged) VALUES(1,?,?,?,?,?,?)");
        if (!meta ||
            sqlite3_bind_int64(meta.get(), 1, static_cast<sqlite3_int64>(readStamp.device)) !=
                SQLITE_OK ||
            sqlite3_bind_int64(meta.get(), 2, static_cast<sqlite3_int64>(readStamp.node)) !=
                SQLITE_OK ||
            sqlite3_bind_int64(meta.get(), 3, static_cast<sqlite3_int64>(readStamp.size)) !=
                SQLITE_OK ||
            sqlite3_bind_int64(meta.get(), 4, readStamp.modified.count()) != SQLITE_OK ||
            sqlite3_bind_int64(meta.get(), 5, readStamp.changed.count()) != SQLITE_OK ||
            sqlite3_bind_int64(meta.get(), 6, static_cast<sqlite3_int64>(damaged)) != SQLITE_OK ||
            sqlite3_step(meta.get()) != SQLITE_DONE) {
            static_cast<void>(sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr));
            return;
        }
        // Re-verify FileStamp did not change mid-sync before committing.
        if (platform::fileStamp(manifest) != readStamp) {
            static_cast<void>(sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr));
            return;
        }
        if (sqlite3_exec(db, "PRAGMA user_version = 3", nullptr, nullptr, nullptr) != SQLITE_OK) {
            static_cast<void>(sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr));
            return;
        }
        static_cast<void>(sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr));
    } catch (...) {
    }
}

} // namespace paperbridge
