#include "citegraph.hpp"
#include <paperbridge/app/outcome.hpp>

#include <sqlite3.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <map>
#include <set>
#include <unordered_map>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
using Row = std::int64_t;
namespace fs = std::filesystem;

constexpr Failure broken{"citation_store_error",
                         "Could not use citegraph.sqlite. Check its permissions and free space."};

// Paperbridge 2.5 made this, comments included. Another version needs another user_version.
constexpr auto schema = R"sql(
CREATE TABLE meta(
  key TEXT PRIMARY KEY,
  value INTEGER NOT NULL
) WITHOUT ROWID;
CREATE TABLE works(
  work_id INTEGER PRIMARY KEY,
  title TEXT,
  year INTEGER,
  venue TEXT,
  authors TEXT,
  meta_source TEXT,
  meta_fetched_at TEXT,
  created_at TEXT NOT NULL
);
CREATE TABLE work_ids(
  scheme TEXT NOT NULL,
  value TEXT NOT NULL,
  work_id INTEGER NOT NULL REFERENCES works(work_id),
  source TEXT NOT NULL,
  seen_at TEXT NOT NULL,
  PRIMARY KEY(scheme, value)
) WITHOUT ROWID;
CREATE INDEX work_ids_by_work ON work_ids(work_id);
CREATE TABLE merge_log(
  id INTEGER PRIMARY KEY,
  winner INTEGER NOT NULL REFERENCES works(work_id),
  loser INTEGER NOT NULL REFERENCES works(work_id),
  base_a INTEGER NOT NULL REFERENCES works(work_id),
  base_b INTEGER NOT NULL REFERENCES works(work_id),
  reason TEXT NOT NULL,
  evidence TEXT,
  at TEXT NOT NULL,
  seq INTEGER NOT NULL,
  undone_at TEXT,
  undone_seq INTEGER,
  -- 'user' (keeps the pair's classes apart), 'redone' (a user undo
  -- lifted by redo_merge) or 'version_split'
  undo_reason TEXT,
  CHECK (winner <> loser),
  CHECK (base_a <> base_b)
);
CREATE INDEX merge_log_bases ON merge_log(base_a, base_b);
CREATE TABLE work_versions(
  work INTEGER NOT NULL REFERENCES works(work_id),
  version_of INTEGER NOT NULL REFERENCES works(work_id),
  kind TEXT NOT NULL,
  source TEXT NOT NULL,
  PRIMARY KEY(work, version_of),
  CHECK (work <> version_of)
) WITHOUT ROWID;
CREATE TABLE edge_sources(
  citing INTEGER NOT NULL REFERENCES works(work_id),
  cited INTEGER NOT NULL REFERENCES works(work_id),
  source TEXT NOT NULL,
  first_seen TEXT NOT NULL,
  last_seen TEXT NOT NULL,
  first_seen_seq INTEGER NOT NULL,
  refs_seen_seq INTEGER,
  cited_by_seen_seq INTEGER,
  intents TEXT,
  is_influential INTEGER,
  PRIMARY KEY(citing, cited, source)
);
CREATE INDEX edge_sources_by_cited ON edge_sources(cited, citing);
CREATE TABLE related_works(
  work INTEGER NOT NULL REFERENCES works(work_id),
  related INTEGER NOT NULL REFERENCES works(work_id),
  source TEXT NOT NULL,
  first_seen TEXT NOT NULL,
  last_seen TEXT NOT NULL,
  first_seen_seq INTEGER NOT NULL,
  last_seen_seq INTEGER NOT NULL,
  PRIMARY KEY(work, related, source)
);
CREATE TABLE contexts(
  citing INTEGER NOT NULL,
  cited INTEGER NOT NULL,
  source TEXT NOT NULL,
  text_hash TEXT NOT NULL,
  text TEXT NOT NULL,
  first_seen TEXT NOT NULL,
  PRIMARY KEY(citing, cited, source, text_hash)
) WITHOUT ROWID;
CREATE TABLE unresolved_refs(
  work INTEGER NOT NULL REFERENCES works(work_id),
  direction TEXT NOT NULL,
  source TEXT NOT NULL,
  raw_hash TEXT NOT NULL,
  raw TEXT NOT NULL,
  seen_at TEXT NOT NULL,
  PRIMARY KEY(work, direction, source, raw_hash)
) WITHOUT ROWID;
CREATE TABLE fetch_log(
  work INTEGER NOT NULL REFERENCES works(work_id),
  direction TEXT NOT NULL,
  source TEXT NOT NULL,
  generation INTEGER NOT NULL,
  started_at TEXT NOT NULL,
  started_seq INTEGER NOT NULL,
  finished_at TEXT,
  cursor TEXT,
  pages INTEGER NOT NULL DEFAULT 0,
  total_reported INTEGER,
  fetched INTEGER NOT NULL DEFAULT 0,
  truncated INTEGER NOT NULL DEFAULT 0,
  complete INTEGER NOT NULL DEFAULT 0,
  PRIMARY KEY(work, direction, source, generation)
) WITHOUT ROWID;
CREATE TABLE source_rate(
  source TEXT PRIMARY KEY,
  tokens REAL NOT NULL,
  updated_ms INTEGER NOT NULL
) WITHOUT ROWID;
CREATE TABLE source_usage(
  day TEXT NOT NULL,
  source TEXT NOT NULL,
  requests INTEGER NOT NULL,
  PRIMARY KEY(day, source)
) WITHOUT ROWID;
INSERT INTO meta VALUES('seq',0);
PRAGMA user_version=1;
)sql";

// A prepared statement with its values. Reading a column that is NULL gives an empty value.
class Query {
public:
    template <class... Values> Query(sqlite3* db, const char* sql, const Values&... values) {
        sqlite3_stmt* raw = nullptr;
        if (sqlite3_prepare_v2(db, sql, -1, &raw, nullptr) != SQLITE_OK)
            throw broken;
        statement_.reset(raw);
        (bind(values), ...);
    }
    bool next() {
        const int code = sqlite3_step(statement_.get());
        if (code != SQLITE_ROW && code != SQLITE_DONE)
            throw broken;
        return code == SQLITE_ROW;
    }
    void run() {
        while (next()) {
        }
    }
    [[nodiscard]] Row number(int column) const {
        return sqlite3_column_int64(statement_.get(), column);
    }
    [[nodiscard]] double real(int column) const {
        return sqlite3_column_double(statement_.get(), column);
    }
    [[nodiscard]] std::string text(int column) const {
        const auto* data = sqlite3_column_text(statement_.get(), column);
        const auto size = sqlite3_column_bytes(statement_.get(), column);
        return data ? std::string(reinterpret_cast<const char*>(data),
                                  static_cast<std::size_t>(size))
                    : std::string{};
    }
    [[nodiscard]] bool null(int column) const {
        return sqlite3_column_type(statement_.get(), column) == SQLITE_NULL;
    }

private:
    void check(int code) {
        if (code != SQLITE_OK)
            throw broken;
    }
    void bind(Row value) { check(sqlite3_bind_int64(statement_.get(), ++last_, value)); }
    void bind(double value) { check(sqlite3_bind_double(statement_.get(), ++last_, value)); }
    // Empty text is stored as NULL.
    void bind(const std::string& value) {
        check(value.empty() ? sqlite3_bind_null(statement_.get(), ++last_)
                            : sqlite3_bind_text64(statement_.get(), ++last_, value.data(),
                                                  value.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
    }
    void bind(const std::optional<Row>& value) {
        if (value)
            bind(*value);
        else
            check(sqlite3_bind_null(statement_.get(), ++last_));
    }
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement_{nullptr,
                                                                          sqlite3_finalize};
    int last_ = 0;
};

std::string now() {
    return std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::milliseconds>(
                                        std::chrono::system_clock::now()));
}

std::string fingerprint(std::string_view text) { // FNV-1a
    std::uint64_t hash = 0xcbf29ce484222325;
    for (const unsigned char c : text)
        hash = (hash ^ c) * 0x100000001b3;
    return std::format("{:016x}", hash);
}

std::string list(const std::vector<std::string>& values) {
    return values.empty() ? std::string{}
                          : Json(values).dump(-1, ' ', false, Json::error_handler_t::replace);
}

std::vector<std::string> unlist(const std::string& text) {
    const auto values = Json::parse(text, nullptr, false);
    std::vector<std::string> result;
    if (values.is_array())
        for (const auto& value : values)
            if (value.is_string())
                result.push_back(value.get<std::string>());
    return result;
}

// Preprints and published papers are never one class, and neither are two DOIs.
bool identifying(std::string_view scheme) {
    return scheme == "doi" || scheme == "arxiv" || scheme == "pmid";
}

// One transaction, with the merges that are active in it. Papers are stored under their own row;
// merged rows form a class, which is named by its root.
class Work {
public:
    Work(sqlite3* db, bool write) : db_(db) {
        Query(db_, write ? "BEGIN IMMEDIATE" : "BEGIN").run();
        try {
            Query merges(db_, "SELECT winner,loser,base_a,base_b,undone_at IS NULL,"
                              "coalesce(undo_reason,'')='user' FROM merge_log ORDER BY id");
            while (merges.next()) {
                if (merges.number(4))
                    link(merges.number(0), merges.number(1));
                const auto pair = std::minmax({merges.number(2), merges.number(3)});
                if (merges.number(5))
                    separated_.insert(pair);
                else
                    separated_.erase(pair);
            }
        } catch (...) {
            end("ROLLBACK");
            throw;
        }
    }
    Work(const Work&) = delete;
    Work& operator=(const Work&) = delete;
    ~Work() {
        if (!done_)
            end("ROLLBACK");
    }
    void commit() {
        Query(db_, "COMMIT").run();
        done_ = true;
    }

    [[nodiscard]] Row root(Row work) const {
        for (auto it = winner_.find(work); it != winner_.end(); it = winner_.find(work))
            work = it->second;
        return work;
    }
    [[nodiscard]] std::vector<Row> members(Row work) const {
        std::vector<Row> all{root(work)};
        for (std::size_t i = 0; i < all.size(); ++i)
            if (const auto it = losers_.find(all[i]); it != losers_.end())
                all.insert(all.end(), it->second.begin(), it->second.end());
        std::ranges::sort(all);
        return all;
    }
    [[nodiscard]] std::vector<WorkId> ids(Row work) const {
        std::vector<WorkId> found;
        for (const auto member : members(work)) {
            Query rows(db_, "SELECT scheme,value FROM work_ids WHERE work_id=? ORDER BY scheme",
                       member);
            while (rows.next())
                found.push_back({rows.text(0), rows.text(1)});
        }
        return found;
    }
    [[nodiscard]] std::optional<Row> find(const WorkId& id) const {
        Query row(db_, "SELECT work_id FROM work_ids WHERE scheme=? AND value=?", id.scheme,
                  id.value);
        return row.next() ? std::optional(row.number(0)) : std::nullopt;
    }
    // The classes linked as other versions, by one service or by any.
    [[nodiscard]] std::vector<Row> versions(Row work, const std::string& source = {}) const {
        std::vector<Row> found;
        for (const auto member : members(work)) {
            Query rows(db_,
                       "SELECT version_of FROM work_versions WHERE work=?1 AND "
                       "(?2 IS NULL OR source=?2) UNION SELECT work FROM work_versions WHERE "
                       "version_of=?1 AND (?2 IS NULL OR source=?2)",
                       member, source);
            while (rows.next())
                if (const auto other = root(rows.number(0));
                    other != root(work) && !std::ranges::contains(found, other))
                    found.push_back(other);
        }
        return found;
    }
    // A service that has one entry for all versions keeps their list under one of them.
    [[nodiscard]] std::vector<Row> holders(const WorkId& subject, const std::string& source) const {
        const auto own = find(subject);
        if (!own)
            return {};
        std::vector<Row> found{root(*own)};
        std::ranges::copy(versions(*own, source), std::back_inserter(found));
        return found;
    }

    Row sequence() {
        Query row(db_, "UPDATE meta SET value=value+1 WHERE key='seq' RETURNING value");
        if (!row.next())
            throw broken;
        const auto value = row.number(0);
        row.run();
        return value;
    }

    // Finds or adds the paper, joins what its IDs prove to be the same, and returns the row of its
    // first ID.
    Row add(const GraphWork& work, const std::string& source) {
        std::vector<Row> rows;
        for (const auto& id : work.ids)
            rows.push_back(base(id, source));
        std::optional<Row> preprint;
        const auto has = [&](std::string_view scheme) {
            return std::ranges::contains(work.ids, scheme, &WorkId::scheme);
        };
        if (has("doi") && has("arxiv"))
            for (std::size_t i = 1; i < rows.size(); ++i)
                if (work.ids[i].scheme == "arxiv")
                    preprint = rows[i];
        if (preprint)
            split(rows.front(), *preprint);
        const auto evidence = [&] {
            std::vector<std::string> names;
            for (const auto& id : work.ids)
                names.push_back(id.scheme + ":" + id.value);
            return source + ":" + list(names);
        }();
        for (std::size_t i = 1; i < rows.size(); ++i)
            if (rows[i] != preprint)
                join(rows.front(), rows[i], evidence);
        if (preprint && root(*preprint) != root(rows.front()))
            Query(db_, "INSERT INTO work_versions VALUES(?,?,'preprint',?) ON CONFLICT DO NOTHING",
                  *preprint, rows.front(), source)
                .run();
        if (!work.title.empty()) {
            Row year = 0;
            const auto* end = work.year.data() + work.year.size();
            const bool dated = std::from_chars(work.year.data(), end, year).ec == std::errc{};
            Query(db_,
                  "UPDATE works SET title=?,year=?,venue=?,authors=?,meta_source=?,"
                  "meta_fetched_at=? WHERE work_id=?",
                  work.title, dated ? std::optional(year) : std::nullopt, work.venue,
                  list(work.authors), source, now_, rows.front())
                .run();
        }
        return rows.front();
    }

    [[nodiscard]] sqlite3* db() const { return db_; }
    [[nodiscard]] const std::string& time() const { return now_; }

private:
    void end(const char* sql) noexcept {
        sqlite3_exec(db_, sql, nullptr, nullptr, nullptr);
        done_ = true;
    }
    void link(Row winner, Row loser) {
        winner_[loser] = winner;
        losers_[winner].push_back(loser);
    }
    Row base(const WorkId& id, const std::string& source) {
        if (const auto known = find(id))
            return *known;
        Query(db_, "INSERT INTO works(created_at) VALUES(?)", now_).run();
        const Row work = sqlite3_last_insert_rowid(db_);
        Query(db_, "INSERT INTO work_ids VALUES(?,?,?,?,?)", id.scheme, id.value, work, source,
              now_)
            .run();
        return work;
    }
    void join(Row a, Row b, const std::string& evidence) {
        const auto left = root(a), right = root(b);
        if (left == right)
            return;
        std::map<std::string, std::string> known;
        for (const auto& id : ids(left))
            if (identifying(id.scheme))
                known.emplace(id.scheme, id.value);
        for (const auto& id : ids(right)) {
            if (!identifying(id.scheme))
                continue;
            const auto same = known.find(id.scheme);
            if ((same != known.end() && same->second != id.value) ||
                (id.scheme == "doi" && known.contains("arxiv")) ||
                (id.scheme == "arxiv" && known.contains("doi")))
                return;
        }
        // A person separated these. Only a person joins them again.
        if (!separated_.empty())
            for (const auto x : members(left))
                for (const auto y : members(right))
                    if (separated_.contains(std::minmax({x, y})))
                        return;
        const auto [winner, loser] = std::minmax({left, right});
        Query(db_,
              "INSERT INTO merge_log(winner,loser,base_a,base_b,reason,evidence,at,seq) "
              "VALUES(?,?,?,?,'strong_id',?,?,?)",
              winner, loser, a, b, evidence, now_, sequence())
            .run();
        link(winner, loser);
    }
    // Undoes the merge that made two versions one, if no later merge of the class depends on it.
    void split(Row work, Row preprint) {
        const auto top = root(work);
        if (top != root(preprint))
            return;
        std::optional<std::array<Row, 3>> last;
        for (const auto member : members(top)) {
            Query rows(db_,
                       "SELECT id,winner,loser,seq FROM merge_log WHERE loser=? AND "
                       "undone_at IS NULL",
                       member);
            while (rows.next())
                if (!last || rows.number(0) > last->front())
                    last = {rows.number(0), rows.number(1), rows.number(2)};
        }
        if (!last)
            return;
        const auto [id, winner, loser] = *last;
        winner_.erase(loser);
        std::erase(losers_[winner], loser);
        if (root(work) == root(preprint))
            return link(winner, loser);
        Query(db_,
              "UPDATE merge_log SET undone_at=?,undone_seq=?,undo_reason='version_split' "
              "WHERE id=?",
              now_, sequence(), id)
            .run();
    }

    sqlite3* db_;
    std::string now_ = now();
    bool done_ = false;
    std::unordered_map<Row, Row> winner_;
    std::unordered_map<Row, std::vector<Row>> losers_;
    std::set<std::pair<Row, Row>> separated_;
};

// The three kinds of lists, as columns of their tables.
struct Lists {
    const char* table;
    const char* subject;
    const char* neighbor;
    const char* seen;
};
Lists columns(std::string_view direction) {
    if (direction == "refs")
        return {"edge_sources", "citing", "cited", "refs_seen_seq"};
    if (direction == "cited_by")
        return {"edge_sources", "cited", "citing", "cited_by_seen_seq"};
    return {"related_works", "work", "related", "last_seen_seq"};
}

constexpr auto generationColumns =
    "SELECT work,generation,started_seq,started_at,finished_at,cursor,total_reported,fetched,"
    "complete,truncated FROM fetch_log WHERE work=? AND direction=? AND source=? ";
Generation generation(const Query& row) {
    Generation result{row.number(0),
                      row.number(1),
                      row.number(2),
                      row.text(3),
                      row.text(4),
                      row.text(5),
                      {},
                      static_cast<std::size_t>(row.number(7)),
                      row.number(8) != 0,
                      row.number(9) != 0};
    if (!row.null(6))
        result.total = static_cast<std::size_t>(row.number(6));
    return result;
}

std::optional<Generation> newest(const Work& work, Row holder, const ListName& list) {
    std::optional<Generation> found;
    for (const auto member : work.members(holder)) {
        const auto sql = std::string(generationColumns) + "ORDER BY started_seq DESC LIMIT 1";
        Query row(work.db(), sql.c_str(), member, list.direction, list.source);
        if (row.next() && (!found || row.number(2) > found->started))
            found = generation(row);
    }
    return found;
}
} // namespace

CitationGraph::CitationGraph(const fs::path& file) : db_(nullptr, sqlite3_close_v2) {
    auto open = [&](const std::string& name, int flags) {
        sqlite3* raw = nullptr;
        const int code = sqlite3_open_v2(
            name.c_str(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | flags, nullptr);
        db_.reset(raw);
        if (code != SQLITE_OK)
            throw broken;
        sqlite3_busy_timeout(raw, 5000);
        Query(raw, "PRAGMA foreign_keys=ON").run();
        auto version = [&] {
            Query row(raw, "PRAGMA user_version");
            return row.next() ? row.number(0) : -1;
        };
        auto empty = [&] {
            Query row(raw, "SELECT count(*) FROM sqlite_master");
            return version() == 0 && row.next() && row.number(0) == 0;
        };
        if (empty()) {
            Query(raw, "PRAGMA journal_mode=WAL").run();
            Query(raw, "BEGIN IMMEDIATE").run();
            // Another process may have made it meanwhile.
            if (empty() && sqlite3_exec(raw, schema, nullptr, nullptr, nullptr) != SQLITE_OK)
                throw broken;
            Query(raw, "COMMIT").run();
        }
        if (version() != 1)
            throw broken;
    };
    try {
        std::error_code error;
        fs::create_directories(file.parent_path(), error);
        const auto directory = fs::canonical(file.parent_path(), error);
        if (error || file.empty())
            throw broken;
        open((directory / file.filename()).string(), SQLITE_OPEN_NOFOLLOW);
        kept_ = true;
    } catch (const Failure&) {
        open(":memory:", 0);
    }
}

std::optional<std::int64_t> CitationGraph::take(const std::string& source, RequestRate rate) {
    const auto today = std::format(
        "{:%F}", std::chrono::floor<std::chrono::days>(std::chrono::system_clock::now()));
    const Row ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::system_clock::now().time_since_epoch())
                       .count();
    Query(db_.get(), "BEGIN IMMEDIATE").run();
    try {
        std::optional<std::int64_t> wait = 0;
        {
            Query used(db_.get(), "SELECT requests FROM source_usage WHERE day=? AND source=?",
                       today, source);
            if (used.next() && used.number(0) >= rate.daily)
                wait.reset();
        }
        double tokens = rate.burst;
        {
            Query bucket(db_.get(), "SELECT tokens,updated_ms FROM source_rate WHERE source=?",
                         source);
            // A clock that went back adds nothing.
            if (bucket.next())
                tokens =
                    std::min(rate.burst, bucket.real(0) + rate.perSecond / 1000 *
                                                              static_cast<double>(std::max(
                                                                  Row{0}, ms - bucket.number(1))));
        }
        if (wait && tokens < 1) {
            if (rate.perSecond <= 0)
                wait.reset();
            else
                wait = static_cast<std::int64_t>(std::ceil((1 - tokens) / rate.perSecond * 1000));
        }
        if (wait == 0) {
            Query(db_.get(), "INSERT OR REPLACE INTO source_rate VALUES(?,?,?)", source, tokens - 1,
                  ms)
                .run();
            Query(db_.get(),
                  "INSERT INTO source_usage VALUES(?,?,1) ON CONFLICT DO UPDATE SET "
                  "requests=requests+1",
                  today, source)
                .run();
        }
        Query(db_.get(), "COMMIT").run();
        return wait;
    } catch (const Failure&) {
        sqlite3_exec(db_.get(), "ROLLBACK", nullptr, nullptr, nullptr);
        throw;
    }
}

std::string CitationGraph::sourceId(const WorkId& subject, const std::string& source) {
    const Work work(db_.get(), false);
    for (const auto holder : work.holders(subject, source))
        for (const auto& id : work.ids(holder))
            if (id.scheme == source)
                return id.value;
    return {};
}

std::optional<Generation> CitationGraph::latest(const ListName& list) {
    const Work work(db_.get(), false);
    for (const auto holder : work.holders(list.subject, list.source))
        if (auto found = newest(work, holder, list))
            return found;
    return std::nullopt;
}

void CitationGraph::describe(const GraphWork& paper, const std::string& source) {
    Work work(db_.get(), true);
    work.add(paper, source);
    work.commit();
}

void CitationGraph::markAsked(const std::vector<WorkId>& ids) {
    Work work(db_.get(), true);
    for (const auto& id : ids)
        if (const auto row = work.find(id))
            Query(db_.get(),
                  "UPDATE works SET meta_source=?,meta_fetched_at=? WHERE work_id=? AND "
                  "title IS NULL",
                  id.scheme, work.time(), *row)
                .run();
    work.commit();
}

Generation CitationGraph::start(const ListName& list, const GraphWork& subject) {
    Work work(db_.get(), true);
    const auto row = work.add(subject, list.source);
    Row number = 1;
    for (const auto member : work.members(row)) {
        Query last(db_.get(),
                   "SELECT coalesce(max(generation),0)+1 FROM fetch_log WHERE work=? AND "
                   "direction=? AND source=?",
                   member, list.direction, list.source);
        if (last.next())
            number = std::max(number, last.number(0));
    }
    Generation result{
        .work = row, .number = number, .started = work.sequence(), .startedAt = work.time()};
    Query(db_.get(),
          "INSERT INTO fetch_log(work,direction,source,generation,started_at,started_seq) "
          "VALUES(?,?,?,?,?,?)",
          row, list.direction, list.source, number, result.startedAt, result.started)
        .run();
    work.commit();
    return result;
}

bool CitationGraph::add(const ListName& list, Generation& generation, const ListPage& page) {
    Work work(db_.get(), true);
    const auto current = newest(work, generation.work, list);
    if (!current || current->started != generation.started || current->complete ||
        current->cursor != generation.cursor || current->fetched != generation.fetched)
        return false;
    const auto subject = generation.work;
    const auto& time = work.time();
    for (const auto& row : page.rows) {
        if (row.work.ids.empty()) {
            Query(db_.get(),
                  "INSERT INTO unresolved_refs VALUES(?,?,?,?,?,?) ON CONFLICT DO NOTHING", subject,
                  list.direction, list.source, fingerprint(row.raw), row.raw, time)
                .run();
            continue;
        }
        const auto other = work.add(row.work, list.source);
        if (list.direction == "related") {
            Query(db_.get(),
                  "INSERT INTO related_works VALUES(?,?,?,?,?,?,?) ON CONFLICT DO UPDATE SET "
                  "last_seen=max(last_seen,excluded.last_seen),"
                  "last_seen_seq=max(last_seen_seq,excluded.last_seen_seq)",
                  subject, other, list.source, time, time, generation.started, generation.started)
                .run();
            continue;
        }
        const bool refs = list.direction == "refs";
        const auto citing = refs ? subject : other, cited = refs ? other : subject;
        const auto seen = std::optional(generation.started);
        Query(db_.get(),
              "INSERT INTO edge_sources VALUES(?,?,?,?,?,?,?,?,?,?) ON CONFLICT DO UPDATE SET "
              "last_seen=max(last_seen,excluded.last_seen),"
              "refs_seen_seq=nullif(max(coalesce(refs_seen_seq,0),"
              "coalesce(excluded.refs_seen_seq,0)),0),"
              "cited_by_seen_seq=nullif(max(coalesce(cited_by_seen_seq,0),"
              "coalesce(excluded.cited_by_seen_seq,0)),0),"
              "intents=coalesce(excluded.intents,intents),"
              "is_influential=coalesce(excluded.is_influential,is_influential)",
              citing, cited, list.source, time, time, generation.started,
              refs ? seen : std::nullopt, refs ? std::nullopt : seen,
              ::paperbridge::list(row.intents),
              row.influential ? std::optional<Row>(*row.influential) : std::nullopt)
            .run();
        for (const auto& text : row.contexts)
            if (!text.empty())
                Query(db_.get(), "INSERT INTO contexts VALUES(?,?,?,?,?,?) ON CONFLICT DO NOTHING",
                      citing, cited, list.source, fingerprint(text), text, time)
                    .run();
    }
    auto updated = generation;
    updated.fetched += page.rows.size();
    updated.cursor = page.complete ? std::string{} : page.cursor;
    if (page.total)
        updated.total = page.total;
    updated.complete = page.complete;
    updated.capped = page.capped;
    if (page.complete)
        updated.finishedAt = time;
    Query(db_.get(),
          "UPDATE fetch_log SET finished_at=?,cursor=?,pages=pages+1,total_reported=?,fetched=?,"
          "truncated=?,complete=? WHERE work=? AND direction=? AND source=? AND generation=?",
          updated.finishedAt, updated.cursor,
          updated.total ? std::optional(static_cast<Row>(*updated.total)) : std::nullopt,
          static_cast<Row>(updated.fetched), Row{page.capped}, Row{page.complete}, subject,
          list.direction, list.source, updated.number)
        .run();
    work.commit();
    generation = std::move(updated);
    return true;
}

Neighbors CitationGraph::read(const ListName& list, const Generation& generation,
                              std::size_t offset, std::size_t limit, bool fresh) {
    const Work work(db_.get(), false);
    const auto subjects = work.members(generation.work);
    const auto table = columns(list.direction);
    // A complete reading drops what it no longer returned. A partial one proves nothing.
    Row since = fresh ? generation.started : 0;
    if (!fresh)
        for (const auto subject : subjects) {
            Query row(db_.get(),
                      "SELECT max(started_seq) FROM fetch_log WHERE work=? AND direction=? AND "
                      "source=? AND complete=1",
                      subject, list.direction, list.source);
            if (row.next())
                since = std::max(since, row.number(0));
        }
    const auto sql = std::format("SELECT rowid,{} FROM {} WHERE {}=? AND source=? AND {}>=?",
                                 table.neighbor, table.table, table.subject, table.seen);
    std::vector<std::pair<Row, Row>> found;
    for (const auto subject : subjects) {
        Query rows(db_.get(), sql.c_str(), subject, list.source, since);
        while (rows.next())
            found.emplace_back(rows.number(0), work.root(rows.number(1)));
    }
    std::ranges::sort(found); // In the order they were first seen.
    Neighbors result;
    std::set<Row> known{work.root(generation.work)};
    for (const auto& [_, root] : found) {
        if (!known.insert(root).second)
            continue;
        if (result.count++ < offset || result.rows.size() >= limit)
            continue;
        Neighbor row;
        row.work.ids = work.ids(root);
        const auto members = work.members(root);
        for (const auto member : members) {
            Query meta(db_.get(),
                       "SELECT title,year,venue,authors,meta_fetched_at FROM works WHERE work_id=?",
                       member);
            if (!meta.next())
                continue;
            row.asked = row.asked || !meta.null(4);
            if (row.work.title.empty() && !meta.null(0)) {
                row.work.title = meta.text(0);
                row.work.year = meta.text(1);
                row.work.venue = meta.text(2);
                row.work.authors = unlist(meta.text(3));
            }
        }
        for (const auto version : work.versions(root))
            row.versions.push_back(work.ids(version));
        for (const auto subject : subjects)
            for (const auto member : members) {
                if (list.direction == "related") {
                    if (row.evidence.empty())
                        row.evidence.push_back({list.source, {}, {}});
                    continue;
                }
                const auto citing = list.direction == "refs" ? subject : member;
                const auto cited = list.direction == "refs" ? member : subject;
                Query edges(db_.get(),
                            "SELECT source,intents,is_influential FROM edge_sources WHERE "
                            "citing=? AND cited=? ORDER BY source",
                            citing, cited);
                while (edges.next()) {
                    Evidence one{edges.text(0), unlist(edges.text(1)), {}};
                    if (!edges.null(2))
                        one.influential = edges.number(2) != 0;
                    if (!std::ranges::contains(row.evidence, one.source, &Evidence::source))
                        row.evidence.push_back(std::move(one));
                }
                Query texts(db_.get(),
                            "SELECT source,text FROM contexts WHERE citing=? AND cited=?", citing,
                            cited);
                while (texts.next())
                    row.contexts.push_back({texts.text(0), texts.text(1)});
            }
        std::ranges::sort(row.evidence, {}, &Evidence::source);
        result.rows.push_back(std::move(row));
    }
    return result;
}
} // namespace paperbridge
