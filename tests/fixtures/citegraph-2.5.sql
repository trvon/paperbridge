-- A store that Rust 2.5.0 filled from synthetic services. PRAGMA user_version = 1.
PRAGMA foreign_keys=OFF;
BEGIN TRANSACTION;
CREATE TABLE meta(
  key TEXT PRIMARY KEY,
  value INTEGER NOT NULL
) WITHOUT ROWID;
INSERT INTO meta VALUES('seq',24);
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
INSERT INTO works VALUES(1,'Work 1',2020,'J. Tests','["A. Author","B. Writer"]','openalex','2026-12-24T19:00:44.355Z','2026-12-24T19:00:43.242Z');
INSERT INTO works VALUES(2,NULL,NULL,NULL,NULL,NULL,NULL,'2026-12-24T19:00:43.242Z');
INSERT INTO works VALUES(3,'Work 3',2020,'J. Tests','["A. Author","B. Writer"]','openalex','2026-12-24T19:00:43.288Z','2026-12-24T19:00:43.254Z');
INSERT INTO works VALUES(4,'Work 2',2020,'J. Tests','["A. Author","B. Writer"]','openalex','2026-12-24T19:00:43.288Z','2026-12-24T19:00:43.254Z');
INSERT INTO works VALUES(5,NULL,NULL,NULL,NULL,NULL,NULL,'2026-12-24T19:00:43.254Z');
INSERT INTO works VALUES(6,NULL,NULL,NULL,NULL,NULL,NULL,'2026-12-24T19:00:43.288Z');
INSERT INTO works VALUES(7,'Work 100',2020,'J. Tests','["A. Author","B. Writer"]','openalex','2026-12-24T19:00:43.391Z','2026-12-24T19:00:43.391Z');
INSERT INTO works VALUES(8,'Work 101',2020,'J. Tests','["A. Author","B. Writer"]','openalex','2026-12-24T19:00:43.391Z','2026-12-24T19:00:43.391Z');
INSERT INTO works VALUES(9,NULL,NULL,NULL,NULL,NULL,NULL,'2026-12-24T19:00:43.391Z');
INSERT INTO works VALUES(10,'Work 102',2020,'J. Tests','["A. Author","B. Writer"]','openalex','2026-12-24T19:00:43.477Z','2026-12-24T19:00:43.477Z');
INSERT INTO works VALUES(11,'Work 103',2020,'J. Tests','["A. Author","B. Writer"]','openalex','2026-12-24T19:00:43.477Z','2026-12-24T19:00:43.477Z');
INSERT INTO works VALUES(12,NULL,NULL,NULL,NULL,NULL,NULL,'2026-12-24T19:00:43.477Z');
INSERT INTO works VALUES(13,'Work 9',2020,'J. Tests','["A. Author","B. Writer"]','openalex','2026-12-24T19:00:43.554Z','2026-12-24T19:00:43.547Z');
INSERT INTO works VALUES(14,NULL,NULL,NULL,NULL,NULL,NULL,'2026-12-24T19:00:43.554Z');
INSERT INTO works VALUES(15,'Work 5',2020,'J. Tests','["A. Author","B. Writer"]','openalex','2026-12-24T19:00:43.606Z','2026-12-24T19:00:43.606Z');
INSERT INTO works VALUES(16,NULL,NULL,NULL,NULL,NULL,NULL,'2026-12-24T19:00:43.606Z');
INSERT INTO works VALUES(17,'Empty',2019,NULL,NULL,'semantic_scholar','2026-12-24T19:00:43.654Z','2026-12-24T19:00:43.654Z');
INSERT INTO works VALUES(18,'R',NULL,NULL,NULL,'semantic_scholar','2026-12-24T19:00:43.716Z','2026-12-24T19:00:43.716Z');
INSERT INTO works VALUES(19,NULL,NULL,NULL,NULL,NULL,NULL,'2026-12-24T19:00:43.716Z');
INSERT INTO works VALUES(20,'S2 seed',2018,'V','["C. Third"]','semantic_scholar','2026-12-24T19:00:43.899Z','2026-12-24T19:00:43.899Z');
INSERT INTO works VALUES(21,NULL,NULL,NULL,NULL,NULL,NULL,'2026-12-24T19:00:43.899Z');
INSERT INTO works VALUES(22,NULL,NULL,NULL,NULL,NULL,NULL,'2026-12-24T19:00:43.899Z');
INSERT INTO works VALUES(23,'Citer',2024,'Venue','["D. Four"]','semantic_scholar','2026-12-24T19:00:43.975Z','2026-12-24T19:00:43.974Z');
INSERT INTO works VALUES(24,NULL,NULL,NULL,NULL,NULL,NULL,'2026-12-24T19:00:43.974Z');
INSERT INTO works VALUES(25,NULL,NULL,NULL,NULL,NULL,NULL,'2026-12-24T19:00:43.974Z');
INSERT INTO works VALUES(26,'Attention',NULL,NULL,NULL,'semantic_scholar','2026-12-24T19:00:44.089Z','2026-12-24T19:00:44.089Z');
INSERT INTO works VALUES(27,NULL,NULL,NULL,NULL,NULL,NULL,'2026-12-24T19:00:44.089Z');
INSERT INTO works VALUES(28,NULL,NULL,NULL,NULL,NULL,NULL,'2026-12-24T19:00:44.089Z');
INSERT INTO works VALUES(29,'Ref',NULL,NULL,NULL,'semantic_scholar','2026-12-24T19:00:44.124Z','2026-12-24T19:00:44.124Z');
INSERT INTO works VALUES(30,NULL,NULL,NULL,NULL,NULL,NULL,'2026-12-24T19:00:44.124Z');
INSERT INTO works VALUES(31,'Work 6',2020,'J. Tests','["A. Author","B. Writer"]','openalex','2026-12-24T19:00:44.205Z','2026-12-24T19:00:44.204Z');
INSERT INTO works VALUES(32,NULL,NULL,NULL,NULL,NULL,NULL,'2026-12-24T19:00:44.204Z');
INSERT INTO works VALUES(33,'Work 200',2020,'J. Tests','["A. Author","B. Writer"]','openalex','2026-12-24T19:00:44.248Z','2026-12-24T19:00:44.248Z');
INSERT INTO works VALUES(34,NULL,NULL,NULL,NULL,NULL,NULL,'2026-12-24T19:00:44.248Z');
INSERT INTO works VALUES(35,'Work 201',2020,'J. Tests','["A. Author","B. Writer"]','openalex','2026-12-24T19:00:44.248Z','2026-12-24T19:00:44.248Z');
INSERT INTO works VALUES(36,'Work 202',2020,'J. Tests','["A. Author","B. Writer"]','openalex','2026-12-24T19:00:44.294Z','2026-12-24T19:00:44.294Z');
INSERT INTO works VALUES(37,'Work 203',2020,'J. Tests','["A. Author","B. Writer"]','openalex','2026-12-24T19:00:44.294Z','2026-12-24T19:00:44.294Z');
CREATE TABLE work_ids(
  scheme TEXT NOT NULL,
  value TEXT NOT NULL,
  work_id INTEGER NOT NULL REFERENCES works(work_id),
  source TEXT NOT NULL,
  seen_at TEXT NOT NULL,
  PRIMARY KEY(scheme, value)
) WITHOUT ROWID;
INSERT INTO work_ids VALUES('arxiv','1234.56789',14,'openalex','2026-12-24T19:00:43.554Z');
INSERT INTO work_ids VALUES('arxiv','1706.03762',28,'semantic_scholar','2026-12-24T19:00:44.089Z');
INSERT INTO work_ids VALUES('arxiv','2401.00001',25,'semantic_scholar','2026-12-24T19:00:43.974Z');
INSERT INTO work_ids VALUES('doi','10.5555/c1',9,'openalex','2026-12-24T19:00:43.391Z');
INSERT INTO work_ids VALUES('doi','10.5555/c3',12,'openalex','2026-12-24T19:00:43.477Z');
INSERT INTO work_ids VALUES('doi','10.5555/citer',24,'semantic_scholar','2026-12-24T19:00:43.974Z');
INSERT INTO work_ids VALUES('doi','10.5555/empty',16,'openalex','2026-12-24T19:00:43.606Z');
INSERT INTO work_ids VALUES('doi','10.5555/pub',27,'semantic_scholar','2026-12-24T19:00:44.089Z');
INSERT INTO work_ids VALUES('doi','10.5555/r',19,'semantic_scholar','2026-12-24T19:00:43.716Z');
INSERT INTO work_ids VALUES('doi','10.5555/ref',30,'semantic_scholar','2026-12-24T19:00:44.124Z');
INSERT INTO work_ids VALUES('doi','10.5555/s2',21,'semantic_scholar','2026-12-24T19:00:43.899Z');
INSERT INTO work_ids VALUES('doi','10.5555/same',32,'openalex','2026-12-24T19:00:44.205Z');
INSERT INTO work_ids VALUES('doi','10.5555/seed',2,'openalex','2026-12-24T19:00:43.242Z');
INSERT INTO work_ids VALUES('doi','10.5555/two',6,'openalex','2026-12-24T19:00:43.288Z');
INSERT INTO work_ids VALUES('doi','10.5555/x',34,'openalex','2026-12-24T19:00:44.248Z');
INSERT INTO work_ids VALUES('openalex','W1',1,'openalex','2026-12-24T19:00:43.242Z');
INSERT INTO work_ids VALUES('openalex','W100',7,'openalex','2026-12-24T19:00:43.391Z');
INSERT INTO work_ids VALUES('openalex','W101',8,'openalex','2026-12-24T19:00:43.391Z');
INSERT INTO work_ids VALUES('openalex','W102',10,'openalex','2026-12-24T19:00:43.477Z');
INSERT INTO work_ids VALUES('openalex','W103',11,'openalex','2026-12-24T19:00:43.477Z');
INSERT INTO work_ids VALUES('openalex','W2',4,'openalex','2026-12-24T19:00:43.254Z');
INSERT INTO work_ids VALUES('openalex','W200',33,'openalex','2026-12-24T19:00:44.248Z');
INSERT INTO work_ids VALUES('openalex','W201',35,'openalex','2026-12-24T19:00:44.248Z');
INSERT INTO work_ids VALUES('openalex','W202',36,'openalex','2026-12-24T19:00:44.294Z');
INSERT INTO work_ids VALUES('openalex','W203',37,'openalex','2026-12-24T19:00:44.294Z');
INSERT INTO work_ids VALUES('openalex','W3',3,'openalex','2026-12-24T19:00:43.254Z');
INSERT INTO work_ids VALUES('openalex','W4',5,'openalex','2026-12-24T19:00:43.254Z');
INSERT INTO work_ids VALUES('openalex','W5',15,'openalex','2026-12-24T19:00:43.606Z');
INSERT INTO work_ids VALUES('openalex','W6',31,'openalex','2026-12-24T19:00:44.204Z');
INSERT INTO work_ids VALUES('openalex','W9',13,'openalex','2026-12-24T19:00:43.547Z');
INSERT INTO work_ids VALUES('pmid','77',22,'semantic_scholar','2026-12-24T19:00:43.899Z');
INSERT INTO work_ids VALUES('semantic_scholar','aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa',17,'semantic_scholar','2026-12-24T19:00:43.654Z');
INSERT INTO work_ids VALUES('semantic_scholar','bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb',20,'semantic_scholar','2026-12-24T19:00:43.899Z');
INSERT INTO work_ids VALUES('semantic_scholar','cccccccccccccccccccccccccccccccccccccccc',26,'semantic_scholar','2026-12-24T19:00:44.089Z');
INSERT INTO work_ids VALUES('semantic_scholar','dddddddddddddddddddddddddddddddddddddddd',23,'semantic_scholar','2026-12-24T19:00:43.974Z');
INSERT INTO work_ids VALUES('semantic_scholar','eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee',18,'semantic_scholar','2026-12-24T19:00:43.716Z');
INSERT INTO work_ids VALUES('semantic_scholar','ffffffffffffffffffffffffffffffffffffffff',29,'semantic_scholar','2026-12-24T19:00:44.124Z');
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
INSERT INTO merge_log VALUES(1,1,2,1,2,'strong_id','openalex:["openalex:W1","doi:10.5555/seed"]','2026-12-24T19:00:43.242Z',1,NULL,NULL,NULL);
INSERT INTO merge_log VALUES(2,4,6,4,6,'strong_id','openalex:["openalex:W2","doi:10.5555/two"]','2026-12-24T19:00:43.288Z',3,NULL,NULL,NULL);
INSERT INTO merge_log VALUES(3,8,9,8,9,'strong_id','openalex:["openalex:W101","doi:10.5555/c1"]','2026-12-24T19:00:43.391Z',5,NULL,NULL,NULL);
INSERT INTO merge_log VALUES(4,11,12,11,12,'strong_id','openalex:["openalex:W103","doi:10.5555/c3"]','2026-12-24T19:00:43.477Z',6,NULL,NULL,NULL);
INSERT INTO merge_log VALUES(5,13,14,13,14,'strong_id','openalex:["openalex:W9","arxiv:1234.56789"]','2026-12-24T19:00:43.554Z',8,NULL,NULL,NULL);
INSERT INTO merge_log VALUES(6,15,16,15,16,'strong_id','openalex:["openalex:W5","doi:10.5555/empty"]','2026-12-24T19:00:43.606Z',9,NULL,NULL,NULL);
INSERT INTO merge_log VALUES(7,15,17,17,16,'strong_id','semantic_scholar:["semantic_scholar:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","doi:10.5555/empty"]','2026-12-24T19:00:43.654Z',10,NULL,NULL,NULL);
INSERT INTO merge_log VALUES(8,18,19,18,19,'strong_id','semantic_scholar:["semantic_scholar:eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee","doi:10.5555/r"]','2026-12-24T19:00:43.716Z',12,NULL,NULL,NULL);
INSERT INTO merge_log VALUES(9,20,21,20,21,'strong_id','semantic_scholar:["semantic_scholar:bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb","doi:10.5555/s2","pmid:77"]','2026-12-24T19:00:43.899Z',13,NULL,NULL,NULL);
INSERT INTO merge_log VALUES(10,20,22,20,22,'strong_id','semantic_scholar:["semantic_scholar:bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb","doi:10.5555/s2","pmid:77"]','2026-12-24T19:00:43.899Z',14,NULL,NULL,NULL);
INSERT INTO merge_log VALUES(11,23,24,23,24,'strong_id','semantic_scholar:["semantic_scholar:dddddddddddddddddddddddddddddddddddddddd","doi:10.5555/citer","arxiv:2401.00001"]','2026-12-24T19:00:43.975Z',16,NULL,NULL,NULL);
INSERT INTO merge_log VALUES(12,26,27,26,27,'strong_id','semantic_scholar:["semantic_scholar:cccccccccccccccccccccccccccccccccccccccc","doi:10.5555/pub","arxiv:1706.03762"]','2026-12-24T19:00:44.089Z',17,NULL,NULL,NULL);
INSERT INTO merge_log VALUES(13,29,30,29,30,'strong_id','semantic_scholar:["semantic_scholar:ffffffffffffffffffffffffffffffffffffffff","doi:10.5555/ref"]','2026-12-24T19:00:44.124Z',19,NULL,NULL,NULL);
INSERT INTO merge_log VALUES(14,31,32,31,32,'strong_id','openalex:["openalex:W6","doi:10.5555/same"]','2026-12-24T19:00:44.205Z',20,NULL,NULL,NULL);
INSERT INTO merge_log VALUES(15,33,34,33,34,'strong_id','openalex:["openalex:W200","doi:10.5555/x"]','2026-12-24T19:00:44.248Z',22,NULL,NULL,NULL);
INSERT INTO merge_log VALUES(16,33,35,35,34,'strong_id','openalex:["openalex:W201","doi:10.5555/x"]','2026-12-24T19:00:44.248Z',23,NULL,NULL,NULL);
CREATE TABLE work_versions(
  work INTEGER NOT NULL REFERENCES works(work_id),
  version_of INTEGER NOT NULL REFERENCES works(work_id),
  kind TEXT NOT NULL,
  source TEXT NOT NULL,
  PRIMARY KEY(work, version_of),
  CHECK (work <> version_of)
) WITHOUT ROWID;
INSERT INTO work_versions VALUES(25,23,'preprint','semantic_scholar');
INSERT INTO work_versions VALUES(28,26,'preprint','semantic_scholar');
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
INSERT INTO edge_sources VALUES(1,3,'openalex','2026-12-24T19:00:43.254Z','2026-12-24T19:00:44.363Z',2,24,NULL,NULL,NULL);
INSERT INTO edge_sources VALUES(1,4,'openalex','2026-12-24T19:00:43.254Z','2026-12-24T19:00:44.363Z',2,24,NULL,NULL,NULL);
INSERT INTO edge_sources VALUES(1,5,'openalex','2026-12-24T19:00:43.254Z','2026-12-24T19:00:44.363Z',2,24,NULL,NULL,NULL);
INSERT INTO edge_sources VALUES(7,1,'openalex','2026-12-24T19:00:43.391Z','2026-12-24T19:00:43.391Z',4,NULL,4,NULL,NULL);
INSERT INTO edge_sources VALUES(8,1,'openalex','2026-12-24T19:00:43.391Z','2026-12-24T19:00:43.391Z',4,NULL,4,NULL,NULL);
INSERT INTO edge_sources VALUES(10,1,'openalex','2026-12-24T19:00:43.477Z','2026-12-24T19:00:43.477Z',4,NULL,4,NULL,NULL);
INSERT INTO edge_sources VALUES(11,1,'openalex','2026-12-24T19:00:43.477Z','2026-12-24T19:00:43.477Z',4,NULL,4,NULL,NULL);
INSERT INTO edge_sources VALUES(17,18,'semantic_scholar','2026-12-24T19:00:43.716Z','2026-12-24T19:00:43.716Z',11,11,NULL,NULL,NULL);
INSERT INTO edge_sources VALUES(23,20,'semantic_scholar','2026-12-24T19:00:43.974Z','2026-12-24T19:00:43.974Z',15,NULL,15,'["methodology","background"]',1);
INSERT INTO edge_sources VALUES(26,29,'semantic_scholar','2026-12-24T19:00:44.124Z','2026-12-24T19:00:44.124Z',18,18,NULL,NULL,NULL);
INSERT INTO edge_sources VALUES(33,31,'openalex','2026-12-24T19:00:44.248Z','2026-12-24T19:00:44.248Z',21,NULL,21,NULL,NULL);
INSERT INTO edge_sources VALUES(35,31,'openalex','2026-12-24T19:00:44.248Z','2026-12-24T19:00:44.248Z',21,NULL,21,NULL,NULL);
INSERT INTO edge_sources VALUES(36,31,'openalex','2026-12-24T19:00:44.294Z','2026-12-24T19:00:44.294Z',21,NULL,21,NULL,NULL);
INSERT INTO edge_sources VALUES(37,31,'openalex','2026-12-24T19:00:44.294Z','2026-12-24T19:00:44.294Z',21,NULL,21,NULL,NULL);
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
INSERT INTO related_works VALUES(1,13,'openalex','2026-12-24T19:00:43.547Z','2026-12-24T19:00:43.547Z',7,7);
CREATE TABLE contexts(
  citing INTEGER NOT NULL,
  cited INTEGER NOT NULL,
  source TEXT NOT NULL,
  text_hash TEXT NOT NULL,
  text TEXT NOT NULL,
  first_seen TEXT NOT NULL,
  PRIMARY KEY(citing, cited, source, text_hash)
) WITHOUT ROWID;
INSERT INTO contexts VALUES(23,20,'semantic_scholar','0bace8470fcffad7','as [4]','2026-12-24T19:00:43.974Z');
INSERT INTO contexts VALUES(23,20,'semantic_scholar','c5b7fec655c30968','we follow [4]','2026-12-24T19:00:43.974Z');
INSERT INTO contexts VALUES(26,29,'semantic_scholar','389b2ff29b64fa5b','as in [1]','2026-12-24T19:00:44.124Z');
CREATE TABLE unresolved_refs(
  work INTEGER NOT NULL REFERENCES works(work_id),
  direction TEXT NOT NULL,
  source TEXT NOT NULL,
  raw_hash TEXT NOT NULL,
  raw TEXT NOT NULL,
  seen_at TEXT NOT NULL,
  PRIMARY KEY(work, direction, source, raw_hash)
) WITHOUT ROWID;
INSERT INTO unresolved_refs VALUES(20,'cited_by','semantic_scholar','e8bd3aaafceadf28','{"doi":null,"paperId":null,"title":"Unindexed","year":null}','2026-12-24T19:00:43.974Z');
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
INSERT INTO fetch_log VALUES(1,'cited_by','openalex',1,'2026-12-24T19:00:43.367Z',4,NULL,'4',2,5,4,0,0);
INSERT INTO fetch_log VALUES(1,'refs','openalex',1,'2026-12-24T19:00:43.242Z',2,'2026-12-24T19:00:43.254Z',NULL,1,3,3,0,1);
INSERT INTO fetch_log VALUES(1,'refs','openalex',2,'2026-12-24T19:00:44.355Z',24,'2026-12-24T19:00:44.363Z',NULL,1,3,3,0,1);
INSERT INTO fetch_log VALUES(1,'related','openalex',1,'2026-12-24T19:00:43.545Z',7,'2026-12-24T19:00:43.547Z',NULL,1,1,1,0,1);
INSERT INTO fetch_log VALUES(17,'refs','semantic_scholar',1,'2026-12-24T19:00:43.674Z',11,'2026-12-24T19:00:43.716Z',NULL,1,NULL,1,0,1);
INSERT INTO fetch_log VALUES(20,'cited_by','semantic_scholar',1,'2026-12-24T19:00:43.928Z',15,'2026-12-24T19:00:43.974Z',NULL,1,NULL,2,0,1);
INSERT INTO fetch_log VALUES(26,'refs','semantic_scholar',1,'2026-12-24T19:00:44.103Z',18,'2026-12-24T19:00:44.124Z',NULL,1,NULL,1,0,1);
INSERT INTO fetch_log VALUES(31,'cited_by','openalex',1,'2026-12-24T19:00:44.229Z',21,'2026-12-24T19:00:44.294Z',NULL,2,4,4,0,1);
CREATE TABLE source_rate(
  source TEXT PRIMARY KEY,
  tokens REAL NOT NULL,
  updated_ms INTEGER NOT NULL
) WITHOUT ROWID;
INSERT INTO source_rate VALUES('openalex',99.0,1798138844370);
INSERT INTO source_rate VALUES('semantic_scholar',99.0,1798138844115);
CREATE TABLE source_usage(
  day TEXT NOT NULL,
  source TEXT NOT NULL,
  requests INTEGER NOT NULL,
  PRIMARY KEY(day, source)
) WITHOUT ROWID;
INSERT INTO source_usage VALUES('2026-12-24','openalex',14);
INSERT INTO source_usage VALUES('2026-12-24','semantic_scholar',6);
CREATE INDEX work_ids_by_work ON work_ids(work_id);
CREATE INDEX merge_log_bases ON merge_log(base_a, base_b);
CREATE INDEX edge_sources_by_cited ON edge_sources(cited, citing);
COMMIT;
PRAGMA user_version=1;
