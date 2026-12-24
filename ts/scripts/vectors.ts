/**
 * The conformance vectors' expectations, filled in by this TypeScript, the reference implementation
 * (`conformance/README.md`). Reads each area's cases, makes a binary input from its
 * recipe when the file is not there yet (never rewriting one that is), and writes `expect` back into the cases.
 *
 *   pnpm --filter @synp/core exec tsx scripts/vectors.ts <synp checkout>/conformance
 *
 * Run it on a checkout of synp, which may be another than this code's: an app that keeps a copy of synp runs its copy's
 * script on synp's own checkout.
 */

import { createHash } from 'node:crypto';
import { existsSync, mkdirSync, readdirSync, readFileSync, statSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { deflateRawSync } from 'node:zlib';

import { isUid, metaJson, newUid, parseMeta, parseTag, tagOf } from '../src/meta';
import { readSynp, SYNP_LIMITS, synpFromEntries } from '../src/synp';
import { bankNumber, compareNames, programNumber, programNumbers } from '../src/numbers';
import { crc32, readZipEntries, writeZip, type ZipFileEntry } from '../src/zip';

import { buildCatalog } from '../src/build';
import { readRiff } from '../src/riff';
import { memoryCatalog } from '../src/nodeSqlite';
import type { CatalogPack } from '../src/types';
import { answerQuery, type QueryCase, synpAnswer, VECTOR_TABLES, vectorTable } from '../src/vectors';

const root = process.argv[2];
if (!root) throw new Error('usage: synp-vectors.ts <synp checkout>/conformance');

type Json = unknown;
interface Cases<C> {
  about: string;
  cases: C[];
}

const read = <T>(path: string): T => JSON.parse(readFileSync(path, 'utf8')) as T;
const write = (path: string, value: Json): void => writeFileSync(path, `${JSON.stringify(value, null, 2)}\n`);
const sha256 = (bytes: Uint8Array): string => createHash('sha256').update(bytes).digest('hex');
const fromHex = (hex: string): Uint8Array => Uint8Array.from(hex.match(/../g) ?? [], (pair) => parseInt(pair, 16));

interface Bytes {
  text?: string;
  hex?: string;
  base64?: string;
}
const bytesOf = (spec: Bytes): Uint8Array =>
  spec.text !== undefined ? new TextEncoder().encode(spec.text) : spec.hex !== undefined ? fromHex(spec.hex) : Uint8Array.from(Buffer.from(spec.base64 ?? '', 'base64'));

const deflater = (entry: ZipFileEntry): Uint8Array => Uint8Array.from(deflateRawSync(entry.data, { level: 9 }));

function area<C extends { name: string; expect?: Json }>(name: string, answer: (c: C) => Json): void {
  const path = join(root!, name, 'cases.json');
  const file = read<Cases<C>>(path);
  for (const c of file.cases) c.expect = answer(c);
  write(path, file);
  console.log(`${name}: ${file.cases.length} cases`);
}

const refused = async (run: () => Promise<Json> | Json): Promise<Json> => {
  try {
    return await run();
  } catch {
    return { refused: true };
  }
};

// json, tags, meta, keys: answers from text.
area<{ name: string; input: string }>('json', (c) => {
  const value = JSON.parse(c.input) as Json;
  return { compact: JSON.stringify(value), pretty: JSON.stringify(value, null, 2) };
});
area<{ name: string; input: string }>('tags', (c) => {
  const { key, value } = parseTag(c.input);
  return { key, value, tag: tagOf(key, value) };
});
area<{ name: string; hex: string }>('riff', (c) => {
  try {
    return readRiff(fromHex(c.hex));
  } catch {
    return { refused: true };
  }
});
const metaAnswers = new Map<string, Json>();
for (const c of read<Cases<{ name: string; input: string }>>(join(root, 'meta', 'cases.json')).cases) {
  try {
    const { meta, problems } = parseMeta(c.input);
    metaAnswers.set(c.name, { meta, problems: problems.length, written: metaJson(meta) });
  } catch {
    metaAnswers.set(c.name, { refused: true });
  }
}
area<{ name: string }>('meta', (c) => metaAnswers.get(c.name));
area<{ name: string; uid?: { now: number; random: string }; isUid?: { value: string }; hash?: { hex: string } }>('keys', (c) => {
  if (c.uid) return newUid(c.uid.now, fromHex(c.uid.random));
  if (c.isUid) return isUid(c.isUid.value);
  if (c.hash) return `h:${sha256(fromHex(c.hash.hex)).slice(0, 16)}`;
  throw new Error(`keys: ${c.name} asks nothing`);
});
area<{ name: string; bank?: string; program?: string; programs?: [string, string][]; sorted?: string[] }>('numbers', (c) =>
  c.sorted ? [...c.sorted].sort(compareNames) : c.bank !== undefined ? bankNumber(c.bank) : c.program !== undefined ? programNumber(c.program) : programNumbers(c.programs!.map(([path, kind]) => ({ path, kind }))),
);

// zip and synp: binary inputs made once from their recipes.
interface EntrySpec extends Bytes {
  name: string;
  /** Its date as a zip keeps it, `yyyy-mm-ddThh:mm:ss`; 1980-01-01 00:00 when not given. */
  modified?: string;
}
interface Damage {
  kind: 'flip-data' | 'truncate' | 'encrypt-flag' | 'method';
  entry?: string;
  bytes?: number;
  value?: number;
}

/** Each entry's local header offset, walking a zip this script wrote (no extra fields, no data descriptors). */
function localHeaders(zip: Uint8Array): Map<string, number> {
  const view = new DataView(zip.buffer, zip.byteOffset, zip.byteLength);
  const out = new Map<string, number>();
  let at = 0;
  while (view.getUint32(at, true) === 0x04034b50) {
    const nameLength = view.getUint16(at + 26, true);
    const name = new TextDecoder().decode(zip.subarray(at + 30, at + 30 + nameLength));
    out.set(name, at);
    at += 30 + nameLength + view.getUint32(at + 18, true);
  }
  return out;
}

function damaged(zip: Uint8Array, damage: Damage): Uint8Array {
  const out = zip.slice();
  const view = new DataView(out.buffer);
  if (damage.kind === 'truncate') return out.slice(0, out.length - (damage.bytes ?? 1));
  const centralAt = view.getUint32(out.length - 22 + 16, true);
  if (damage.kind === 'flip-data') {
    const at = localHeaders(out).get(damage.entry ?? '');
    if (at === undefined) throw new Error(`no entry ${damage.entry}`);
    const dataAt = at + 30 + view.getUint16(at + 26, true);
    out[dataAt] = out[dataAt]! ^ 0xff;
  } else if (damage.kind === 'encrypt-flag') {
    view.setUint16(6, view.getUint16(6, true) | 1, true);
    view.setUint16(centralAt + 8, view.getUint16(centralAt + 8, true) | 1, true);
  } else {
    view.setUint16(8, damage.value ?? 0, true);
    view.setUint16(centralAt + 10, damage.value ?? 0, true);
  }
  return out;
}

const entryList = (specs: readonly EntrySpec[]): ZipFileEntry[] =>
  specs.map((spec) => ({ name: spec.name, data: bytesOf(spec), ...(spec.modified === undefined ? {} : { modified: spec.modified }) }));

/** The case's file, made from its recipe when it is not there yet. */
function input(dir: string, file: string, make: () => Uint8Array): Uint8Array {
  const path = join(dir, file);
  if (!existsSync(path)) writeFileSync(path, make());
  return Uint8Array.from(readFileSync(path));
}

interface ZipCase {
  name: string;
  file: string;
  entries?: EntrySpec[];
  raw?: Bytes;
  deflate?: boolean;
  damage?: Damage;
  write?: boolean;
  expect?: Json;
}
const zipDir = join(root, 'zip');
const zipCases = read<Cases<ZipCase>>(join(zipDir, 'cases.json'));
for (const c of zipCases.cases) {
  const bytes = input(zipDir, c.file, () => {
    if (c.raw) return bytesOf(c.raw);
    const zip = writeZip(entryList(c.entries ?? []), c.deflate ? deflater : undefined);
    return c.damage ? damaged(zip, c.damage) : zip;
  });
  const answer = (await refused(async () => ({
    entries: (await readZipEntries(bytes, SYNP_LIMITS)).map((e) => ({
      name: e.name,
      size: e.data.length,
      crc32: crc32(e.data),
      sha256: sha256(e.data),
      modified: e.modified ?? null,
    })),
  }))) as Record<string, Json>;
  if (c.write) {
    const written = writeZip(entryList(c.entries ?? []));
    const file = `${c.name}.written.zip`;
    writeFileSync(join(zipDir, file), written);
    answer.bytes = { file, size: written.length, sha256: sha256(written) };
  }
  c.expect = answer;
}
write(join(zipDir, 'cases.json'), zipCases);
console.log(`zip: ${zipCases.cases.length} cases`);

interface SynpCase {
  name: string;
  /** A `.synp` or `.fsvr` file; or `folder`, an exploded patch. */
  file?: string;
  folder?: string;
  meta?: Json;
  metaText?: string;
  entries?: EntrySpec[];
  raw?: Bytes;
  deflate?: boolean;
  expect?: Json;
}
const synpDir = join(root, 'synp');
const synpCases = read<Cases<SynpCase> & { writtenAt: string }>(join(synpDir, 'cases.json'));
/** The files under a folder, by their paths under it with `/` between folders. */
const folderFiles = (folder: string): [string, Uint8Array][] =>
  readdirSync(folder).flatMap((name) => {
    const path = join(folder, name);
    return statSync(path).isDirectory()
      ? folderFiles(path).map(([inner, data]) => [`${name}/${inner}`, data] as [string, Uint8Array])
      : [[name, Uint8Array.from(readFileSync(path))] as [string, Uint8Array]];
  });

for (const c of synpCases.cases) {
  const metaText = c.metaText ?? (c.meta === undefined ? undefined : `${JSON.stringify(c.meta, null, 2)}\n`);
  const entries = [...(metaText === undefined ? [] : [{ name: 'meta.json', text: metaText }]), ...(c.entries ?? [])];
  if (c.folder) {
    const folder = join(synpDir, c.folder);
    if (!existsSync(folder)) {
      for (const entry of entryList(entries)) {
        mkdirSync(dirname(join(folder, entry.name)), { recursive: true });
        writeFileSync(join(folder, entry.name), entry.data);
      }
    }
    c.expect = await refused(() => synpAnswer(synpFromEntries(folderFiles(folder)), synpCases.writtenAt));
    continue;
  }
  const bytes = input(synpDir, c.file!, () => (c.raw ? bytesOf(c.raw) : writeZip(entryList(entries), c.deflate ? deflater : undefined)));
  c.expect = await refused(async () => synpAnswer(await readSynp(bytes), synpCases.writtenAt));
}
write(join(synpDir, 'cases.json'), synpCases);
console.log(`synp: ${synpCases.cases.length} cases`);

// catalog: the tables built from packs.json, and the answers to queries.json.
const catalogDir = join(root, 'catalog');
const { packs } = read<{ packs: CatalogPack[] }>(join(catalogDir, 'packs.json'));
const { sql } = memoryCatalog();
buildCatalog(sql, packs, 'conformance');

write(join(catalogDir, 'tables.json'), {
  about: 'Every table of the catalog built from packs.json, in id order (tags by item, source, key, value), and the words items_words gives each item.',
  ...Object.fromEntries(Object.keys(VECTOR_TABLES).map((name) => [name, vectorTable(sql, name)])),
});
console.log('catalog: tables');

const queriesPath = join(catalogDir, 'queries.json');
const queries = read<Cases<QueryCase>>(queriesPath);
for (const c of queries.cases) c.expect = answerQuery(sql, c);
write(queriesPath, queries);
console.log(`catalog: ${queries.cases.length} queries`);
