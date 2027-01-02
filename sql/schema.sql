-- The catalog's tables, schema 8 (spec/catalog.md). Every implementation runs this file as it is, in one go, on an
-- empty database, then puts `schema` and `builder` into `meta` (catalog.sql, meta_put).
CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT NOT NULL);
CREATE TABLE packs (
  id INTEGER PRIMARY KEY, slug TEXT NOT NULL UNIQUE, uid TEXT,
  root TEXT NOT NULL, path TEXT NOT NULL,
  title TEXT NOT NULL, vendor TEXT, owner TEXT NOT NULL, status TEXT, category TEXT, image TEXT,
  flags INTEGER NOT NULL DEFAULT 0, items INTEGER NOT NULL DEFAULT 0,
  writable INTEGER NOT NULL DEFAULT 0, stamp TEXT NOT NULL, json TEXT NOT NULL);
CREATE TABLE files (
  id INTEGER PRIMARY KEY, pack INTEGER NOT NULL REFERENCES packs,
  path TEXT NOT NULL, section TEXT NOT NULL DEFAULT '', format TEXT NOT NULL, size INTEGER, hash TEXT, content TEXT);
CREATE TABLE items (
  id INTEGER PRIMARY KEY,
  key TEXT,
  pack INTEGER NOT NULL REFERENCES packs,
  file INTEGER NOT NULL REFERENCES files,
  entry INTEGER,
  parent INTEGER REFERENCES items,
  head INTEGER REFERENCES items,
  variants INTEGER,
  name TEXT NOT NULL, kind TEXT NOT NULL, synth TEXT, category TEXT, category_native TEXT, creators TEXT,
  grp TEXT, variant TEXT, is_primary INTEGER NOT NULL DEFAULT 0,
  program INTEGER, flags INTEGER NOT NULL DEFAULT 0, preview INTEGER NOT NULL DEFAULT 0, part INTEGER, content TEXT,
  payload TEXT);
CREATE INDEX items_key ON items (key) WHERE key IS NOT NULL;
CREATE INDEX items_parent ON items (parent) WHERE parent IS NOT NULL;
CREATE INDEX items_group ON items (pack, grp) WHERE grp IS NOT NULL;
CREATE INDEX items_variants ON items (head) WHERE head IS NOT NULL;
CREATE INDEX items_patches ON items (kind, synth, category, category_native, pack, head) WHERE entry IS NULL;
CREATE INDEX items_parts ON items (parent) WHERE part IS NOT NULL;
CREATE INDEX items_content ON items (content) WHERE content IS NOT NULL;
-- A file's items, for taking a pack out (spec/catalog.md, 2.3): SQLite looks for the items of each file it deletes,
-- and with no index on the column it reads every item of the catalog to find them.
CREATE INDEX items_file ON items (file);
CREATE TABLE tags (
  item INTEGER NOT NULL REFERENCES items,
  source TEXT NOT NULL,
  key TEXT NOT NULL,
  value TEXT NOT NULL);
CREATE INDEX tags_kv ON tags (key, value);
CREATE INDEX tags_item ON tags (item);
CREATE TABLE links (item INTEGER NOT NULL REFERENCES items, rel TEXT NOT NULL, target TEXT NOT NULL);
CREATE INDEX links_item ON links (item);
CREATE VIEW items_words AS
  SELECT i.id AS id,
    i.name || ' ' || coalesce(i.creators, '') || ' ' || coalesce(i.grp, '') || ' ' ||
    CASE WHEN i.entry IS NULL THEN p.title || ' ' || f.section ELSE '' END || ' ' ||
    coalesce(i.category, '') || ' ' || coalesce(i.category_native, '') || ' ' ||
    coalesce((SELECT group_concat(word, ' ') FROM (
      SELECT CASE t.source WHEN 'generated' THEN t.value ELSE t.key || ' ' || t.value END AS word
      FROM tags t WHERE t.item = i.id ORDER BY t.source, t.key, t.value)), '') AS words
  FROM items i JOIN packs p ON p.id = i.pack JOIN files f ON f.id = i.file;
CREATE VIRTUAL TABLE items_fts USING fts5 (
  words, content = '', detail = none, columnsize = 0, tokenize = 'unicode61 remove_diacritics 2');
-- The same words by their trigrams, for a search word inside a word (spec/catalog.md, 3.2): detail = full, so that a
-- word is matched as its trigrams in a row, not as each of them anywhere.
CREATE VIRTUAL TABLE items_grams USING fts5 (
  words, content = '', detail = full, columnsize = 0, tokenize = 'trigram remove_diacritics 1');
