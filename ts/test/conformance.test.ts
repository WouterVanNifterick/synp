/**
 * The conformance vectors (`conformance/README.md`), every case: JSON as JavaScript writes it, tags, `meta.json`, keys,
 * zip archives, `.synp` patches (each also written deflated and read back with the same content), and the catalog's
 * tables and queries in `node:sqlite`. And `src/sql.gen.ts` holds `sql/` as it is, and taking a pack out reads no table
 * whole for each row it deletes.
 */

import { createHash } from 'node:crypto';
import { readdirSync, readFileSync, statSync } from 'node:fs';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';

import { describe, expect, it } from 'vitest';

import { sqlGenText } from '../scripts/gen-sql';
import { buildCatalog } from '../src/build';
import { isUid, metaJson, newUid, parseMeta, parseTag, tagOf } from '../src/meta';
import { memoryCatalog } from '../src/nodeSqlite';
import { bankNumber, compareNames, programNumber, programNumbers } from '../src/numbers';
import { SCHEMA_SQL, statement } from '../src/sql';
import { contentOfSynp, readSynp, SYNP_LIMITS, synpFileContent, synpFromEntries, writeSynp } from '../src/synp';
import type { CatalogPack } from '../src/types';
import { answerQuery, type QueryCase, synpAnswer, VECTOR_TABLES, vectorTable } from '../src/vectors';
import { crc32, readZipEntries, writeZip } from '../src/zip';

const at = (path: string): string => fileURLToPath(new URL(`../../${path}`, import.meta.url));
const json = (path: string): unknown => JSON.parse(readFileSync(at(path), 'utf8'));
const cases = <C>(area: string): (readonly [string, C])[] => (json(`conformance/${area}/cases.json`) as { cases: (C & { name: string })[] }).cases.map((c) => [c.name, c] as const);
const bytes = (path: string): Uint8Array => Uint8Array.from(readFileSync(at(`conformance/${path}`)));
const sha256 = (data: Uint8Array): string => createHash('sha256').update(data).digest('hex');
const fromHex = (hex: string): Uint8Array => Uint8Array.from(hex.match(/../g) ?? [], (pair) => parseInt(pair, 16));

/** Any error is a refusal; its words are each implementation's own. */
async function refusedOr<T>(run: () => Promise<T> | T): Promise<T | { refused: true }> {
  try {
    return await run();
  } catch {
    return { refused: true };
  }
}

/** A value as JSON gives it back: what the vectors hold, members named `__proto__` among them. */
const asJson = (value: unknown): unknown => JSON.parse(JSON.stringify(value));

/** An exploded patch's files, by their paths under its folder with `/` between folders. */
const folderFiles = (folder: string): [string, Uint8Array][] =>
  readdirSync(folder).flatMap((name) => {
    const path = join(folder, name);
    return statSync(path).isDirectory()
      ? folderFiles(path).map(([inner, data]) => [`${name}/${inner}`, data] as [string, Uint8Array])
      : [[name, Uint8Array.from(readFileSync(path))] as [string, Uint8Array]];
  });

interface Entry {
  name: string;
  text?: string;
  hex?: string;
  modified?: string;
}
const entryData = (e: Entry): Uint8Array => (e.text !== undefined ? new TextEncoder().encode(e.text) : fromHex(e.hex ?? ''));

describe('the format vectors', () => {
  it.each(cases<{ input: string; expect: { compact: string; pretty: string } }>('json'))('json %s', (_, c) => {
    const value = JSON.parse(c.input) as unknown;
    expect(JSON.stringify(value)).toBe(c.expect.compact);
    expect(JSON.stringify(value, null, 2)).toBe(c.expect.pretty);
  });

  it.each(cases<{ input: string; expect: { key: string; value: string; tag: string } }>('tags'))('tag %s', (_, c) => {
    const { key, value } = parseTag(c.input);
    expect({ key, value, tag: tagOf(key, value) }).toEqual(c.expect);
  });

  it.each(cases<{ input: string; expect: unknown }>('meta'))('meta %s', async (_, c) => {
    const got = await refusedOr(() => {
      const { meta, problems } = parseMeta(c.input);
      return { meta: asJson(meta), problems: problems.length, written: metaJson(meta) };
    });
    expect(got).toEqual(asJson(c.expect));
  });

  it.each(cases<{ uid?: { now: number; random: string }; isUid?: { value: string }; hash?: { hex: string }; expect: unknown }>('keys'))('key %s', (_, c) => {
    if (c.uid) expect(newUid(c.uid.now, fromHex(c.uid.random))).toBe(c.expect);
    else if (c.isUid) expect(isUid(c.isUid.value)).toBe(c.expect);
    else expect(`h:${sha256(fromHex(c.hash!.hex)).slice(0, 16)}`).toBe(c.expect);
  });

  it.each(cases<{ bank?: string; program?: string; programs?: [string, string][]; sorted?: string[]; expect: unknown }>('numbers'))('number %s', (_, c) => {
    if (c.bank !== undefined) expect(bankNumber(c.bank)).toBe(c.expect);
    else if (c.program !== undefined) expect(programNumber(c.program)).toBe(c.expect);
    else if (c.sorted) expect([...c.sorted].sort(compareNames)).toEqual(c.expect);
    else expect(programNumbers(c.programs!.map(([path, kind]) => ({ path, kind })))).toEqual(c.expect);
  });

  it.each(cases<{ file: string; entries?: Entry[]; write?: boolean; expect: { refused?: true; entries?: unknown; bytes?: { file: string; size: number; sha256: string } } }>('zip'))(
    'zip %s',
    async (_, c) => {
      const got = await refusedOr(async () => ({
        entries: (await readZipEntries(bytes(`zip/${c.file}`), SYNP_LIMITS)).map((e) => ({
          name: e.name,
          size: e.data.length,
          crc32: crc32(e.data),
          sha256: sha256(e.data),
          modified: e.modified,
        })),
      }));
      const { bytes: written, ...read } = c.expect;
      expect(got).toEqual(read);
      if (c.write) {
        const out = writeZip((c.entries ?? []).map((e) => ({ name: e.name, data: entryData(e), modified: e.modified })));
        expect({ size: out.length, sha256: sha256(out) }).toEqual({ size: written!.size, sha256: written!.sha256 });
        expect(sha256(bytes(`zip/${written!.file}`))).toBe(written!.sha256);
      }
    },
  );

  it.each(cases<{ file?: string; folder?: string; expect: unknown }>('synp'))('synp %s', async (_, c) => {
    const got = await refusedOr(async () => {
      const synp = c.folder ? synpFromEntries(folderFiles(at(`conformance/synp/${c.folder}`))) : await readSynp(bytes(`synp/${c.file}`));
      const deflated = await writeSynp(synp);
      expect(await synpFileContent(deflated)).toBe(await contentOfSynp(synp));
      return synpAnswer(synp, (json('conformance/synp/cases.json') as { writtenAt: string }).writtenAt);
    });
    expect(got).toEqual(asJson(c.expect));
  });
});

describe('the catalog vectors', () => {
  const { packs } = json('conformance/catalog/packs.json') as { packs: CatalogPack[] };
  const tables = json('conformance/catalog/tables.json') as Record<string, unknown>;
  const { cases: queries } = json('conformance/catalog/queries.json') as { cases: QueryCase[] };
  const { sql } = memoryCatalog();
  buildCatalog(sql, packs, 'conformance');

  it.each(Object.keys(VECTOR_TABLES))('builds the table %s as listed', (name) => {
    expect(vectorTable(sql, name)).toEqual(tables[name]);
  });

  it.each(queries.map((c) => [c.name, c] as const))('answers %s', (_, c) => {
    expect(answerQuery(sql, c)).toEqual(c.expect);
  });
});

describe('the SQL', () => {
  it('is what src/sql.gen.ts holds (scripts/gen-sql.ts)', () => {
    const generated = readFileSync(fileURLToPath(new URL('../src/sql.gen.ts', import.meta.url)), 'utf8');
    expect(generated).toBe(sqlGenText(readFileSync(at('sql/schema.sql'), 'utf8'), readFileSync(at('sql/catalog.sql'), 'utf8')));
  });

  // Taking a pack out (spec/catalog.md, 2.3): a statement that deletes a pack's rows finds the rows that name each of
  // them by an index. A plan that reads a table from end to end does so once for every row deleted.
  it.each(['remove_tags', 'remove_links', 'remove_items', 'remove_files'] as const)('%s reads no table whole', (name) => {
    const { sql, db } = memoryCatalog();
    sql.exec('PRAGMA foreign_keys = ON;');
    sql.exec(SCHEMA_SQL);
    const plan = sql.all(`EXPLAIN QUERY PLAN ${statement(name)}`, [0, 0]).map((step) => String(step.detail));
    db.close();
    // The plan holds the statement's own search and one more for each column that names its rows.
    expect(plan.length).toBeGreaterThan(name === 'remove_items' || name === 'remove_files' ? 1 : 0);
    expect(plan.filter((step) => step.startsWith('SCAN'))).toEqual([]);
  });
});
