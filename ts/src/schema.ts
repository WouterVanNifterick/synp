/**
 * The catalog's tables (spec/catalog.md): made from the packs' indexes, never edited by
 * hand and never committed, so that a deleted catalog is made again from the same packs. The same statements, synp's
 * `sql/` (`sql.ts`), make it in Node (`node:sqlite`), in the page (sqlite-wasm) and in FSVR (sqlite3).
 *
 * A pack's id is its place among the packs, and a file's and an item's id are the pack's id times 2^24 plus the
 * file's or item's place in the pack: the items' ids are the order a list shows them in, so a page of a list walks the
 * table and a pack's rows are one range of ids. An entry whose key is its patch's key and `#<entry>` keeps no key of
 * its own, and an item that stands for itself in a folded list keeps no `head`.
 *
 * `items_fts` keeps the words of an item and no text, and no sizes, so it cannot delete a row by its id alone: a row
 * goes with the words `items_words` gives for it, which come from the rows `removePack` deletes after it.
 */

/** The schema's number, in `meta` under `schema`. A reader that finds another builds the catalog again. */
export const CATALOG_SCHEMA = 5;

/** A pack's id times this is the first id of its files and items: a pack holds fewer than 2^24 of either. */
export const PACK_SPAN = 2 ** 24;

/** The tables, as synp's `sql/schema.sql` makes them (`sql.ts`). */
export { SCHEMA_SQL } from './sql';
