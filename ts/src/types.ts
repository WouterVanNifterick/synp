/**
 * What the catalog is made from and what it answers with. A pack comes in as `CatalogPack` whatever it was: a pack's
 * `index.json` (`fromSynpackIndex`), a collection of the library as the editor lists it, a pack added in the app.
 */

import type { SynpackItem } from './packIndex';

/** A value SQLite takes and gives. */
export type SqlValue = string | number | null;

/**
 * The little of a SQLite connection the catalog uses, so that one builder and one set of queries serve `node:sqlite`
 * (`nodeSqlite.ts`) and sqlite-wasm in the page alike. Every call is synchronous, as both are.
 */
export interface Sql {
  exec(sql: string): void;
  all(sql: string, params?: readonly SqlValue[]): Record<string, SqlValue>[];
  /** A statement run many times; `close` when done with it. */
  prepare(sql: string): { run(params: readonly SqlValue[]): void; close(): void };
}

/** An item as a pack's index has it: `file` is its place in the pack's `files`, `parent` its patch's row. */
export type CatalogItem = SynpackItem;

export interface CatalogFile {
  path: string;
  format: string;
  size: number | null;
  hash: string | null;
  /** A patch's content hash (synp's spec/format.md, 3.5); null or absent for a file that is not a patch. */
  content?: string | null;
}

/** Where a pack sits: the library's packs, packs added in the app, a collection of the library, the user's own. */
export type CatalogRoot = 'packs' | 'added' | 'library' | 'user';

export interface CatalogPack {
  /** Unique in the catalog: a pack's id, `<kind>/<folder>` for a collection of the library. */
  slug: string;
  uid?: string;
  root: CatalogRoot;
  /** Its folder under the root, `/` between parts. */
  path: string;
  title: string;
  vendor?: string;
  owner: string;
  status?: string;
  category: string[];
  /** Its cover, relative to its folder. */
  image: string | null;
  /** CLAP's: `factory`, `user`, `demo`. */
  flags: string[];
  writable: boolean;
  /** Changes when what it lists changes: an index's stamp, a listing's hash. */
  stamp: string;
  /** What a pack's page shows beside its items: `pack.json` as read, or a collection's `collection.json`. */
  info: unknown;
  files: CatalogFile[];
  items: CatalogItem[];
}

/** A row a search gives: an item, where it is, and how many variants its group has. */
export interface CatalogRow {
  id: number;
  key: string;
  pack: string;
  packTitle: string;
  root: CatalogRoot;
  /** The pack's folder under its root, and the file under the pack's folder. */
  packPath: string;
  file: string;
  entry: number | null;
  /** The key of the patch an entry is part of. */
  parent: string | null;
  section: string;
  name: string;
  kind: string;
  synth: string | null;
  category: string[];
  categoryNative: string | null;
  creators: string[];
  group: string | null;
  variant: string | null;
  primary: boolean;
  program: number | null;
  flags: number;
  preview: boolean;
  /**
   * The part of its patch's sound an entry plays, from 1; null for a patch and a bank's program. Every row the catalog
   * gives has it; optional so that a row made by hand before schema 3 still types.
   */
  part?: number | null;
  /** The items of its group, itself among them; 1 for an item with no group. */
  variants: number;
  /**
   * What it holds (spec/catalog.md, section 1), the same as its copies'; null when not known. Every row the catalog
   * gives has it and `copies`; both are optional so that a row made by hand before schema 4 still types.
   */
  content?: string | null;
  /** The items in the catalog that hold what it holds, itself among them, matched or not; 1 when its content is not known. */
  copies?: number;
  /** The types of what it loads (`fs1x`, `sysex`), empty when not known; optional so that a row made by hand before schema 7 still types. */
  payload?: string[];
}
