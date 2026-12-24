-- The catalog's fixed statements (spec/catalog.md), each under a `-- name:` line. A statement runs until the next
-- `-- name:` line or the end of the file. An implementation drops the lines inside a statement that start with `--`,
-- and the `;` at its end, and runs the rest as it is. Parameters are positional `?`, in the order each block's
-- comment gives them.
--
-- A `fragment` is not a statement on its own: the queries append their conditions to it (spec/catalog.md, "Queries").

-- name: meta_put
-- key, value
INSERT INTO meta (key, value) VALUES (?, ?);

-- name: pack_id
-- slug
SELECT id FROM packs WHERE slug = ?;

-- name: pack_slug_at
-- id
SELECT slug FROM packs WHERE id = ?;

-- name: put_pack
-- id, slug, uid, root, path, title, vendor, owner, status, category, image, flags, items, writable, stamp, json
INSERT INTO packs (id, slug, uid, root, path, title, vendor, owner, status, category, image, flags, items, writable, stamp, json) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);

-- name: put_file
-- id, pack, path, section, format, size, hash, content
INSERT INTO files (id, pack, path, section, format, size, hash, content) VALUES (?, ?, ?, ?, ?, ?, ?, ?);

-- name: put_item
-- id, key, pack, file, entry, parent, head, variants, name, kind, synth, category, category_native, creators, grp,
-- variant, is_primary, program, flags, preview, part, content, payload
INSERT INTO items (id, key, pack, file, entry, parent, head, variants, name, kind, synth, category, category_native, creators, grp, variant, is_primary, program, flags, preview, part, content, payload) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);

-- name: put_tag
-- item, source, key, value
INSERT INTO tags (item, source, key, value) VALUES (?, ?, ?, ?);

-- name: put_words
-- first id of the pack, first id past it
INSERT INTO items_fts (rowid, words) SELECT id, words FROM items_words WHERE id >= ? AND id < ?;

-- name: put_grams
-- first id of the pack, first id past it
INSERT INTO items_grams (rowid, words) SELECT id, words FROM items_words WHERE id >= ? AND id < ?;

-- name: remove_words
-- first id of the pack, first id past it. Runs before the rows the words come from are deleted: items_fts keeps no
-- text, so a row goes with the words items_words gives for it.
INSERT INTO items_fts (items_fts, rowid, words) SELECT 'delete', id, words FROM items_words WHERE id >= ? AND id < ?;

-- name: remove_grams
-- first id of the pack, first id past it. Runs before the rows the words come from are deleted, as remove_words does.
INSERT INTO items_grams (items_grams, rowid, words) SELECT 'delete', id, words FROM items_words WHERE id >= ? AND id < ?;

-- name: remove_tags
-- first id, first id past
DELETE FROM tags WHERE item >= ? AND item < ?;

-- name: remove_links
-- first id, first id past
DELETE FROM links WHERE item >= ? AND item < ?;

-- name: remove_items
-- first id, first id past
DELETE FROM items WHERE id >= ? AND id < ?;

-- name: remove_files
-- first id, first id past
DELETE FROM files WHERE id >= ? AND id < ?;

-- name: remove_pack
-- id
DELETE FROM packs WHERE id = ?;

-- name: optimize
-- no parameters; a builder may run it once a whole catalog is in
INSERT INTO items_fts (items_fts) VALUES ('optimize');

-- name: pack_stamps
-- no parameters
SELECT slug, stamp FROM packs ORDER BY id;

-- name: list_packs
-- no parameters
SELECT id, slug, title, root, owner, items, image, path FROM packs ORDER BY id;

-- name: rows
-- fragment: a row's columns, its group's count of variants whether it is the group's head or not, and how many items
-- hold what it holds (spec/catalog.md, 3.3)
SELECT i.id, i.key, i.entry, f.section, i.name, i.kind, i.synth, i.category, i.category_native, i.creators, i.grp, i.variant,
  i.is_primary, i.program, i.flags, i.preview, i.part, i.payload, p.slug, p.title, p.root, p.path AS pack_path, f.path AS file_path,
  (SELECT q.key FROM items q WHERE q.id = i.parent) AS parent_key,
  coalesce(i.variants, (SELECT h.variants FROM items h WHERE h.id = i.head), 1) AS variants,
  i.content, CASE WHEN i.content IS NULL THEN 1 ELSE (SELECT count(*) FROM items c WHERE c.content = i.content) END AS copies
  FROM items i JOIN packs p ON p.id = i.pack JOIN files f ON f.id = i.file

-- name: words_matching
-- fragment: the ids of the items whose words match an FTS5 query, the query its one parameter
SELECT rowid AS id FROM items_fts WHERE items_fts MATCH ?

-- name: grams_matching
-- fragment: the ids of the items whose words hold each quoted word of an FTS5 query somewhere, the query its one
-- parameter (spec/catalog.md, 3.2)
SELECT rowid AS id FROM items_grams WHERE items_grams MATCH ?

-- name: sounds_with_parts
-- fragment: the ids of the patches that hold an entry with a part, each one sound whose entries are not programs of
-- their own (spec/catalog.md, 3.2); no parameters
SELECT parent FROM items WHERE part IS NOT NULL AND parent IS NOT NULL
