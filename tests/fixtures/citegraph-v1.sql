-- citegraph.sqlite as Rust 2.5.0 creates it. PRAGMA user_version = 1, WAL.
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
