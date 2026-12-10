/**
 * The catalog in Node: `node:sqlite` as the catalog's `Sql`, and a catalog written to a file. Node only, so `index.ts`
 * does not export it: the builder of the app's catalog and the tests import it by its own name.
 */

import { existsSync, mkdirSync, renameSync, rmSync } from 'node:fs';
import { dirname } from 'node:path';
import { DatabaseSync, type StatementSync } from 'node:sqlite';

import { buildCatalog } from './build';
import type { CatalogPack, Sql, SqlValue } from './types';

/** A `node:sqlite` database as the catalog's `Sql`, the statements of `all` kept by their text (a few hundred at most). */
export function nodeSql(db: DatabaseSync): Sql {
  const kept = new Map<string, StatementSync>();
  const statementOf = (sql: string): StatementSync => {
    let statement = kept.get(sql);
    if (!statement) {
      if (kept.size >= 256) kept.clear();
      statement = db.prepare(sql);
      kept.set(sql, statement);
    }
    return statement;
  };
  return {
    exec(sql) {
      // A statement kept across a change of the schema would be prepared against tables that are gone.
      kept.clear();
      db.exec(sql);
    },
    all: (sql, params = []) => statementOf(sql).all(...(params as SqlValue[])) as Record<string, SqlValue>[],
    prepare(sql) {
      const statement = db.prepare(sql);
      return { run: (params) => void statement.run(...(params as SqlValue[])), close: () => undefined };
    },
  };
}

/** A database in memory, as the catalog's `Sql`, with the connection to close it by. */
export function memoryCatalog(): { sql: Sql; db: DatabaseSync } {
  const db = new DatabaseSync(':memory:');
  return { sql: nodeSql(db), db };
}

/**
 * A catalog made from packs into `file`: built beside it and moved into place when done, so that a reader never opens
 * half a catalog. Written as one file (no journal left beside it) and compacted.
 */
export function writeCatalogFile(file: string, packs: readonly CatalogPack[], builder: string): { packs: number; items: number } {
  mkdirSync(dirname(file), { recursive: true });
  const partial = `${file}.partial`;
  rmSync(partial, { force: true });
  const db = new DatabaseSync(partial);
  try {
    db.exec('PRAGMA journal_mode = OFF; PRAGMA synchronous = OFF; PRAGMA page_size = 4096;');
    const counts = buildCatalog(nodeSql(db), packs, builder);
    db.exec("INSERT INTO items_fts (items_fts) VALUES ('optimize');");
    db.exec('VACUUM;');
    db.close();
    if (existsSync(file)) rmSync(file);
    renameSync(partial, file);
    return counts;
  } catch (cause) {
    db.close();
    rmSync(partial, { force: true });
    throw cause;
  }
}
