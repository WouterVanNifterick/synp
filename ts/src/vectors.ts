/**
 * The answers the conformance vectors keep (`conformance/README.md`): a patch as `synp/` gives it, each case of
 * `catalog/queries.json` in the shape the file keeps, and each table read in the order `catalog/tables.json` lists it.
 * One answer for the script that writes the expectations and for every test that checks them.
 */

import { riffAnswers } from './riff';
import { packStamps } from './build';
import { type CatalogQuery, copiesOf, entriesOf, type Facet, facetCounts, groupItems, idsOfKeys, listPacks, parseText, search, tagCounts } from './query';
import { contentOfSynp, loadsOf, type Synp, writeSynpStored } from './synp';
import type { Sql, SqlValue } from './types';

export interface QueryCase {
  name: string;
  call: 'search' | 'facets' | 'tags' | 'entries' | 'group' | 'copies' | 'keys' | 'packs' | 'stamps' | 'parse';
  query?: CatalogQuery;
  page?: { offset?: number; limit?: number; fold?: boolean };
  facet?: Facet;
  limit?: number;
  key?: string;
  pack?: string;
  group?: string;
  keys?: string[];
  text?: string;
  expect?: unknown;
}

/** A case's answer: a search as its total and rows `[id, key, variants]`, copies as `[id, key, copies]`, counts as arrays, other reads as given. */
export function answerQuery(sql: Sql, c: QueryCase): unknown {
  const query = c.query ?? {};
  switch (c.call) {
    case 'search': {
      const page = search(sql, query, c.page ?? {});
      return { total: page.total, rows: page.rows.map((r) => [r.id, r.key, r.variants]) };
    }
    case 'facets':
      return facetCounts(sql, query, c.facet!).map((f) => [f.value, f.count]);
    case 'tags':
      return tagCounts(sql, query, c.limit).map((t) => [t.source, t.key, t.value, t.count]);
    case 'entries':
      return entriesOf(sql, c.key!).map((r) => [r.id, r.key]);
    case 'group':
      return groupItems(sql, c.pack!, c.group!).map((r) => [r.id, r.key, r.variants]);
    case 'copies':
      return copiesOf(sql, c.key!).map((r) => [r.id, r.key, r.copies]);
    case 'keys':
      return idsOfKeys(sql, c.keys!);
    case 'packs':
      return listPacks(sql);
    case 'stamps':
      return [...packStamps(sql)];
    case 'parse':
      return parseText(c.text!);
  }
}

/** The tables `tables.json` lists, each with the order its rows are in. */
export const VECTOR_TABLES: Readonly<Record<string, string>> = {
  meta: 'key',
  packs: 'id',
  files: 'id',
  items: 'id',
  tags: 'item, source, key, value',
  links: 'item, rel, target',
  items_words: 'id',
};

/** A table's rows in that order, as `tables.json` keeps them: its column names, and each row's values. */
export function vectorTable(sql: Sql, name: string): { columns: string[]; rows: SqlValue[][] } {
  const order = VECTOR_TABLES[name];
  if (order === undefined) throw new Error(`no vector table ${name}`);
  const rows = sql.all(`SELECT * FROM ${name} ORDER BY ${order}`);
  const columns = rows[0] ? Object.keys(rows[0]) : [];
  return { columns, rows: rows.map((row) => columns.map((column) => row[column] ?? null)) };
}

const hex = (bytes: ArrayBuffer): string => [...new Uint8Array(bytes)].map((b) => b.toString(16).padStart(2, '0')).join('');
const sha256 = async (bytes: Uint8Array): Promise<string> => hex(await crypto.subtle.digest('SHA-256', bytes as Uint8Array<ArrayBuffer>));

/**
 * The answer to a `.synp` case, in the shape `cases.json` keeps it; a value as JSON gives it back. It is rewritten
 * stored with its entries dated `at`, the cases' `writtenAt`.
 */
export async function synpAnswer(synp: Synp, at: string): Promise<unknown> {
  const stored = writeSynpStored(synp, at);
  const entries = [];
  for (const [name, data] of [...synp.entries].sort(([a], [b]) => (a < b ? -1 : a > b ? 1 : 0))) entries.push({ name, size: data.length, sha256: await sha256(data) });
  return JSON.parse(
    JSON.stringify({
      meta: synp.meta,
      problems: synp.problems.length,
      entries,
      loads: loadsOf(synp).map((load) => ({ type: load.type, files: load.files.map((p) => p.file) })),
      rewritten: { stored: { size: stored.length, sha256: await sha256(stored) }, content: await contentOfSynp(synp) },
      ...(synp.meta.riffs?.length ? { riffs: riffAnswers(synp.meta, synp.entries) } : {}),
    }),
  );
}
