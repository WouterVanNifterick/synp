/**
 * The catalog's SQL (`sql/`, through `sql.gen.ts`, which `scripts/gen-sql.ts` writes): the schema, and the fixed statements by name, so
 * that this builder, the page's worker and FSVR's builder run the same text.
 */

import { CATALOG_SQL_TEXT, SCHEMA_SQL_TEXT } from './sql.gen';

/** The names `catalog.sql` gives its statements and fragments. */
export type CatalogStatement =
  | 'meta_put'
  | 'pack_id'
  | 'pack_slug_at'
  | 'put_pack'
  | 'put_file'
  | 'put_item'
  | 'put_tag'
  | 'put_words'
  | 'put_grams'
  | 'remove_words'
  | 'remove_grams'
  | 'remove_tags'
  | 'remove_links'
  | 'remove_items'
  | 'remove_files'
  | 'remove_pack'
  | 'optimize'
  | 'pack_stamps'
  | 'list_packs'
  | 'rows'
  | 'words_matching'
  | 'grams_matching'
  | 'sounds_with_parts';

const MARKER = /^-- name: ([a-z_][a-z0-9_]*)\s*$/;

/**
 * The statements of a `catalog.sql`, by name: each runs from its `-- name:` line to the next or the end, its comment
 * lines and the `;` at its end left out (synp's `sql/catalog.sql` says so at its top).
 */
export function sqlBlocks(text: string): Map<string, string> {
  const out = new Map<string, string>();
  let name: string | undefined;
  let lines: string[] = [];
  const close = () => {
    if (name !== undefined) out.set(name, lines.join('\n').trim().replace(/;\s*$/, '').trim());
  };
  for (const line of text.split(/\r?\n/)) {
    const marker = MARKER.exec(line);
    if (marker) {
      close();
      name = marker[1]!;
      lines = [];
    } else if (name !== undefined && !line.trimStart().startsWith('--')) lines.push(line);
  }
  close();
  return out;
}

/** The schema, run as it is on an empty database. */
export const SCHEMA_SQL = SCHEMA_SQL_TEXT;

const STATEMENTS = sqlBlocks(CATALOG_SQL_TEXT);

/** A statement of `catalog.sql` by its name. */
export function statement(name: CatalogStatement): string {
  const text = STATEMENTS.get(name);
  if (text === undefined) throw new Error(`catalog.sql has no statement ${name}`);
  return text;
}
