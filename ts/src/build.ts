/**
 * The catalog made from packs (spec/catalog.md, section 2): every pack's files, items, creator tags and the
 * words a search finds them by, one pack at a time, so that a page can put in a pack added at run time or one whose
 * stamp changed without making the rest again.
 */

import { parseTag } from './meta';

import { programNumbers } from './numbers';
import { CATALOG_SCHEMA, PACK_SPAN } from './schema';
import { SCHEMA_SQL, statement } from './sql';
import type { CatalogItem, CatalogPack, Sql, SqlValue } from './types';

/** CLAP's flags as the catalog keeps them, one bit each. */
export const FLAG_BITS: Readonly<Record<string, number>> = { factory: 1, user: 2, demo: 4 };

export const flagBits = (flags: readonly string[]): number => flags.reduce((bits, flag) => bits | (FLAG_BITS[flag] ?? 0), 0);

/** A list as the catalog keeps it in one column: one value a line, the first first; null for none. */
export const lines = (values: readonly string[]): string | null => (values.length ? values.join('\n') : null);

/** A new catalog: the tables, and what made it. */
export function createCatalog(sql: Sql, builder: string): void {
  sql.exec(SCHEMA_SQL);
  const meta = sql.prepare(statement('meta_put'));
  meta.run(['schema', String(CATALOG_SCHEMA)]);
  meta.run(['builder', builder]);
  meta.close();
}

const one = (sql: Sql, query: string, params: readonly SqlValue[] = []): SqlValue => {
  const row = sql.all(query, params)[0];
  return row ? (Object.values(row)[0] ?? null) : null;
};

/** The first id of a pack's files and items, and the first past them. */
const spanOf = (pack: number): [number, number] => [pack * PACK_SPAN, (pack + 1) * PACK_SPAN];

/** A pack and everything of it taken out; nothing when the catalog has no such pack. */
export function removePack(sql: Sql, slug: string): void {
  const id = one(sql, statement('pack_id'), [slug]);
  if (id === null) return;
  const [first, past] = spanOf(Number(id));
  sql.exec('BEGIN');
  try {
    // The words go first, while the rows that give them are there (schema.ts).
    for (const name of ['remove_words', 'remove_grams', 'remove_tags', 'remove_links', 'remove_items', 'remove_files'] as const) {
      const run = sql.prepare(statement(name));
      run.run([first, past]);
      run.close();
    }
    const run = sql.prepare(statement('remove_pack'));
    run.run([id]);
    run.close();
    sql.exec('COMMIT');
  } catch (cause) {
    sql.exec('ROLLBACK');
    throw cause;
  }
}

/**
 * Where each item of a pack stands in a folded list: the item a group shows, its primary or else its first patch, by
 * place in the pack, and how many patches the group has. An item of no group stands for itself.
 */
function headsOf(items: readonly CatalogItem[]): { head: (number | null)[]; variants: (number | null)[] } {
  const groups = new Map<string, number[]>();
  items.forEach((item, at) => {
    if (item.group === null || item.entry !== null) return;
    const members = groups.get(item.group);
    if (members) members.push(at);
    else groups.set(item.group, [at]);
  });
  const head: (number | null)[] = items.map(() => null);
  const variants: (number | null)[] = items.map(() => null);
  for (const members of groups.values()) {
    const first = members.find((at) => items[at]!.primary) ?? members[0]!;
    for (const at of members) if (at !== first) head[at] = first;
    if (members.length > 1) variants[first] = members.length;
  }
  return { head, variants };
}

/** An entry's part as the catalog keeps it: a whole number from 1, else none (spec/catalog.md, section 1). */
const partOf = (item: CatalogItem): number | null => (Number.isInteger(item.part) && item.part! >= 1 && item.part! <= 2 ** 31 - 1 ? item.part! : null);

/**
 * What an item holds as the catalog keeps it: its own content, else a patch's file's content hash, else none
 * (spec/catalog.md, section 1).
 */
function contentOf(item: CatalogItem, files: CatalogPack['files']): string | null {
  if (typeof item.content === 'string' && item.content !== '') return item.content;
  const file = item.entry === null ? files[item.file]?.content : null;
  return typeof file === 'string' && file !== '' ? file : null;
}

/** The types of what an item loads, a line each: its own, its patch's, else its raw file's format; null when not known (spec/catalog.md, section 1). */
function payloadOf(item: CatalogItem, pack: CatalogPack): string | null {
  const own = item.payload ?? (item.parent === null ? null : pack.items[item.parent]?.payload);
  if (own?.length) return lines(own);
  const format = pack.files[item.file]?.format;
  return !format || format === 'synp' || format === 'fsvr' ? null : format === 'syx' ? 'sysex' : format;
}

/** The program numbers of a pack's `.synp` patches that give none, by the item's place (spec/catalog.md, section 1). */
function programsOf({ files, items }: CatalogPack): Map<number, number | null> {
  const patches = items.flatMap((item, at) => (item.entry === null && item.program === null && files[item.file]?.format === 'synp' ? [at] : []));
  const numbers = programNumbers(patches.map((at) => ({ path: files[items[at]!.file]!.path, kind: items[at]!.kind })));
  return new Map(patches.map((at, n) => [at, numbers[n]!]));
}

/**
 * A pack put in, in place of any pack of its slug: its files, its items in their order (an entry's parent is a row
 * of the same pack), each item's creator tags, and its words. `place` is its id, its place among the packs, from 1;
 * another pack there is an error.
 */
export function putPack(sql: Sql, pack: CatalogPack, place: number): void {
  if (!Number.isInteger(place) || place < 1 || place * PACK_SPAN > Number.MAX_SAFE_INTEGER) throw new RangeError(`no pack can be at ${place}`);
  if (pack.files.length >= PACK_SPAN || pack.items.length >= PACK_SPAN) throw new RangeError(`${pack.slug}: more files or items than a pack can hold`);
  removePack(sql, pack.slug);
  const taken = one(sql, statement('pack_slug_at'), [place]);
  if (taken !== null) throw new Error(`${pack.slug}: ${String(taken)} is at ${place}`);
  const [first, past] = spanOf(place);
  const { head, variants } = headsOf(pack.items);
  const programs = programsOf(pack);
  const sections: string[] = [];
  for (const item of pack.items) sections[item.file] ??= item.section;
  sql.exec('BEGIN');
  // A variant may come before the primary it names as its head: the references hold once the pack is in.
  sql.exec('PRAGMA defer_foreign_keys = ON');
  const statements: { close(): void }[] = [];
  try {
    const addPack = sql.prepare(statement('put_pack'));
    const addFile = sql.prepare(statement('put_file'));
    const addItem = sql.prepare(statement('put_item'));
    const addTag = sql.prepare(statement('put_tag'));
    const addWords = sql.prepare(statement('put_words'));
    const addGrams = sql.prepare(statement('put_grams'));
    statements.push(addPack, addFile, addItem, addTag, addWords, addGrams);

    addPack.run([
      place,
      pack.slug,
      pack.uid ?? null,
      pack.root,
      pack.path,
      pack.title,
      pack.vendor ?? null,
      pack.owner,
      pack.status ?? null,
      lines(pack.category),
      pack.image,
      flagBits(pack.flags),
      pack.items.length,
      pack.writable ? 1 : 0,
      pack.stamp,
      JSON.stringify(pack.info ?? null),
    ]);
    pack.files.forEach((file, at) => addFile.run([first + at, place, file.path, sections[at] ?? '', file.format, file.size, file.hash, file.content ?? null]));
    pack.items.forEach((item, at) => {
      const id = first + at;
      const parent = item.parent === null ? null : pack.items[item.parent];
      // An entry keyed as its patch and its place in it is found by those (`query.ts`), and keeps no key of its own.
      const derived = parent !== null && parent !== undefined && item.entry !== null && item.key === `${parent.key}#${item.entry}`;
      addItem.run([
        id,
        derived ? null : item.key,
        place,
        first + item.file,
        item.entry,
        item.parent === null ? null : first + item.parent,
        head[at] === null ? null : first + head[at]!,
        variants[at],
        item.name,
        item.kind,
        item.synth,
        lines(item.category),
        item.categoryNative,
        lines(item.creators),
        item.group,
        item.variant,
        item.primary ? 1 : 0,
        programs.get(at) ?? item.program,
        item.flags,
        item.preview ? 1 : 0,
        partOf(item),
        contentOf(item, pack.files),
        payloadOf(item, pack),
      ]);
      for (const [source, tags] of [['creator', item.tags], ['generated', item.generated ?? []]] as const) {
        for (const tag of tags) {
          const { key, value } = parseTag(tag);
          addTag.run([id, source, key, value]);
        }
      }
    });
    addWords.run([first, past]);
    addGrams.run([first, past]);
    for (const statement of statements) statement.close();
    sql.exec('COMMIT');
  } catch (cause) {
    sql.exec('ROLLBACK');
    throw cause;
  }
}

/** A catalog made from packs, in the order given, into a new database. */
export function buildCatalog(sql: Sql, packs: readonly CatalogPack[], builder: string): { packs: number; items: number } {
  createCatalog(sql, builder);
  packs.forEach((pack, at) => putPack(sql, pack, at + 1));
  return { packs: packs.length, items: packs.reduce((n, pack) => n + pack.items.length, 0) };
}

/** The packs a catalog has, by slug, with their stamps: what a page compares its packs' stamps against. */
export function packStamps(sql: Sql): Map<string, string> {
  return new Map(sql.all(statement('pack_stamps')).map((row) => [String(row.slug), String(row.stamp)]));
}
