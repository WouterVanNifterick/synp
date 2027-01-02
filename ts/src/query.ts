/**
 * The catalog's questions (spec/catalog.md, section 3): a search box's text and the facets chosen, as one
 * set of conditions on `items`; a page of rows under them, the variants of a group folded into its primary; and how many
 * rows each facet's values would give.
 *
 * The text: words, each the start of a word of the name, the tags, the creators, the pack, the section or the group, all
 * of them required; `#<category>` (a shared category or the synth's own); `@<synth>`; `kind:`, `synth:`, `pack:`,
 * `creator:`; `tag:<tag>` and `mytag:<tag>`, the creator's tags and the user's; any other `<key>:<value>`, a tag of either.
 */

import { sortKey } from './numbers';
import { statement } from './sql';
import type { CatalogRoot, CatalogRow, Sql, SqlValue } from './types';

export interface CatalogQuery {
  /** The search box's text. */
  text?: string;
  kind?: string | null;
  synth?: string | null;
  /** A shared category, or a synth's own. */
  category?: string | null;
  /** A pack's slug. */
  pack?: string | null;
  /** Packs of one root: the library's packs, added ones, collections of the library, the user's own. */
  root?: CatalogRoot | null;
  /** Tags each row must have, as written (`character:Warm`, `stab`), the creator's or the user's. */
  tags?: readonly string[];
  /** Tag keys whose values the text's words are looked for in too. */
  tagWords?: readonly string[];
  /**
   * The order of the rows (spec/catalog.md, 3.3): `name`, `category`, `creator`, `kind`, `synth`, `pack` or `tag:<key>`,
   * a `-` before it for the other way round.
   */
  sort?: readonly string[];
  /**
   * Entries inside patches too: `true` every entry (a bank's voices, the voices of a performance's parts);
   * `'programs'` only those that are programs of their own, not the parts of one sound; patches only otherwise.
   */
  entries?: boolean | 'programs';
  /** Only these keys (the starred ones). */
  keys?: readonly string[] | null;
  /** What the app can play: payload types, alone (`fs1x`) or with a synth (`sysex:fs1r`); patches for every synth without it. */
  plays?: readonly string[] | null;
}

interface Where {
  /** Sets the conditions name, put before the statement as `WITH`: what each search word matches, worked out once. */
  sets: string[];
  setParams: SqlValue[];
  /** Conditions on `items i`, all of them required. */
  clauses: string[];
  params: SqlValue[];
}

/**
 * A word as FTS5 takes it, quoted, its quotes doubled: one of three characters or more (code points) anywhere in the
 * item's words, by the trigrams index; a shorter one as the start of a word (spec/catalog.md, 3.2).
 */
const inner = (word: string): boolean => [...word].length >= 3;
const ftsWord = (word: string): string => `"${word.replace(/"/g, '""')}"${inner(word) ? '' : '*'}`;
const matchingOf = (word: string): string => (inner(word) ? GRAMS : MATCHING);

/** What the search box's text says, sorted into words and conditions. */
export interface ParsedText {
  words: string[];
  categories: string[];
  synths: string[];
  kinds: string[];
  packs: string[];
  creators: string[];
  /** `[source, key, value]`: source `creator`, `user`, or `any`. */
  tags: [string, string, string][];
}

const RESERVED = new Set(['kind', 'synth', 'pack', 'creator', 'cat', 'category', 'tag', 'mytag']);

function splitTag(text: string): [string, string] {
  const colon = text.indexOf(':');
  return colon > 0 ? [text.slice(0, colon).toLowerCase(), text.slice(colon + 1)] : ['', text];
}

/** The words of a token or a name: its runs of letters and numbers. */
const wordsOf = (text: string): string[] => text.split(/[^\p{L}\p{N}]+/u).filter(Boolean);

/** The search box's text sorted: `"two words"` keeps a phrase together as one token. */
export function parseText(text: string): ParsedText {
  const out: ParsedText = { words: [], categories: [], synths: [], kinds: [], packs: [], creators: [], tags: [] };
  const tokens = text.match(/"[^"]*"|\S+/g) ?? [];
  for (const raw of tokens) {
    const token = raw.replace(/^"|"$/g, '');
    if (!token) continue;
    if (raw.startsWith('#') && token.length > 1) {
      out.categories.push(token.slice(1));
      continue;
    }
    if (raw.startsWith('@') && token.length > 1) {
      out.synths.push(token.slice(1).toLowerCase());
      continue;
    }
    const colon = token.indexOf(':');
    if (colon > 0 && colon < token.length - 1) {
      const key = token.slice(0, colon).toLowerCase();
      const value = token.slice(colon + 1);
      if (key === 'kind') out.kinds.push(value.toLowerCase());
      else if (key === 'synth') out.synths.push(value.toLowerCase());
      else if (key === 'pack') out.packs.push(value);
      else if (key === 'creator') out.creators.push(value);
      else if (key === 'cat' || key === 'category') out.categories.push(value);
      else if (key === 'tag' || key === 'mytag') out.tags.push([key === 'tag' ? 'creator' : 'user', ...splitTag(value)]);
      else if (!RESERVED.has(key)) out.tags.push(['any', key, value]);
      continue;
    }
    out.words.push(...wordsOf(token));
  }
  return out;
}

/** The facets a query can be counted by. */
export type Facet = 'kind' | 'synth' | 'category' | 'categoryNative' | 'pack';

const ENTRY_KEY = /^(.*)#(\d+)$/;

/**
 * The row of each key the catalog has, in the order given: a key as an item keeps it, or an entry's as its patch's key
 * and `#<entry>` (`build.ts` keeps no key for such an entry). A key the catalog lacks gives nothing.
 */
export function idsOfKeys(sql: Sql, keys: readonly string[]): number[] {
  if (!keys.length) return [];
  const found = new Map<string, number>();
  const own = sql.all('SELECT j.value AS key, (SELECT i.id FROM items i WHERE i.key = j.value LIMIT 1) AS id FROM json_each(?) j', [JSON.stringify(keys)]);
  for (const row of own) if (row.id !== null) found.set(String(row.key), Number(row.id));
  const entries = keys.flatMap((key) => {
    const match = found.has(key) ? null : ENTRY_KEY.exec(key);
    return match ? [[key, match[1]!, Number(match[2])]] : [];
  });
  if (entries.length) {
    const derived = sql.all(
      `SELECT json_extract(j.value, '$[0]') AS key, (SELECT c.id FROM items c WHERE c.parent =
         (SELECT p.id FROM items p WHERE p.key = json_extract(j.value, '$[1]') LIMIT 1) AND c.entry = json_extract(j.value, '$[2]') AND c.key IS NULL) AS id
       FROM json_each(?) j`,
      [JSON.stringify(entries)],
    );
    for (const row of derived) if (row.id !== null) found.set(String(row.key), Number(row.id));
  }
  return keys.flatMap((key) => (found.has(key) ? [found.get(key)!] : []));
}

const MATCHING = statement('words_matching');
const GRAMS = statement('grams_matching');

/** The patches that are one sound, whose entries are its parts and what it holds with them (catalog.sql). */
const SOUNDS = statement('sounds_with_parts');

/** A word in the tags of some keys, as the indexes find it in an item's words: anywhere, or a short one at a word's start. */
const TAGS = ' UNION SELECT item FROM tags WHERE key IN (SELECT value FROM json_each(?)) AND ';
const TAGS_HOLDING = `${TAGS}instr(lower(value), lower(?)) > 0`;
const TAGS_STARTING = `${TAGS}' ' || lower(value) GLOB '*[^0-9a-z]' || lower(?) || '*'`;

/** The conditions of a query on `items i`, each facet's own left out when `without` names it, for that facet's counts. */
function whereOf(sql: Sql, query: CatalogQuery, without?: Facet): Where {
  const where: Where = { sets: [], setParams: [], clauses: [], params: [] };
  const add = (clause: string, ...values: SqlValue[]) => {
    where.clauses.push(clause);
    where.params.push(...values);
  };
  const set = (name: string, select: string, ...values: SqlValue[]) => {
    where.sets.push(`${name} AS MATERIALIZED (${select})`);
    where.setParams.push(...values);
  };
  const parsed = parseText(query.text ?? '');
  if (!query.entries) where.clauses.push('i.entry IS NULL');
  // A bank's programs are rows; a sound's parts are not, nor what else its patch holds with them (its sequence).
  else if (query.entries === 'programs') where.clauses.push(`(i.entry IS NULL OR i.parent NOT IN (${SOUNDS}))`);
  const tagWords = query.tagWords?.length ? JSON.stringify(query.tagWords.map((key) => key.toLowerCase())) : null;
  if (parsed.words.length && !query.entries && !tagWords) {
    // The short words at once, as starts of words, and the others at once, anywhere: every word must match.
    const short = parsed.words.filter((word) => !inner(word));
    const long = parsed.words.filter(inner);
    if (short.length) {
      set('matched', MATCHING, short.map(ftsWord).join(' '));
      add('i.id IN matched');
    }
    if (long.length) {
      set('inside', GRAMS, long.map(ftsWord).join(' '));
      add('i.id IN inside');
    }
  } else {
    // An entry has its own name's words and its patch's: each word in either (`rom1a brass`, the brass voices of ROM1A).
    // With tagWords, those tags' values too.
    parsed.words.forEach((word, n) => {
      if (tagWords) set(`word${n}`, matchingOf(word) + (inner(word) ? TAGS_HOLDING : TAGS_STARTING), ftsWord(word), tagWords, word);
      else set(`word${n}`, matchingOf(word), ftsWord(word));
      add(query.entries ? `(i.id IN word${n} OR i.parent IN word${n})` : `i.id IN word${n}`);
    });
  }
  if (without !== 'kind') for (const kind of [...parsed.kinds, ...(query.kind ? [query.kind] : [])]) add('i.kind = ?', kind);
  if (without !== 'synth') for (const synth of [...parsed.synths, ...(query.synth ? [query.synth] : [])]) add('i.synth = ?', synth);
  if (without !== 'category' && without !== 'categoryNative')   // a category is either (3.2)
    for (const category of [...parsed.categories, ...(query.category ? [query.category] : [])])
      add(
        "(i.category_native = ? COLLATE NOCASE OR (char(10) || lower(coalesce(i.category, '')) || char(10)) LIKE '%' || char(10) || lower(?) || char(10) || '%')",
        category,
        category,
      );
  if (without !== 'pack') for (const pack of [...parsed.packs, ...(query.pack ? [query.pack] : [])]) add('i.pack = (SELECT id FROM packs WHERE slug = ?)', pack);
  if (query.root) add('i.pack IN (SELECT id FROM packs WHERE root = ?)', query.root);
  for (const creator of parsed.creators) add("lower(coalesce(i.creators, '')) LIKE '%' || lower(?) || '%'", creator);
  const tags: [string, string, string][] = [...parsed.tags, ...(query.tags ?? []).map((tag): [string, string, string] => ['any', ...splitTag(tag)])];
  for (const [source, key, value] of tags) {
    if (source === 'any') add('i.id IN (SELECT item FROM tags WHERE key = ? AND value = ? COLLATE NOCASE)', key, value);
    else add('i.id IN (SELECT item FROM tags WHERE key = ? AND value = ? COLLATE NOCASE AND source = ?)', key, value, source);
  }
  if (query.plays) {
    const params: string[] = [];
    const any = query.plays.map((play) => {
      const [type, synth] = play.split(/:(.*)/s) as [string, string?];
      params.push(...(synth === undefined ? [type] : [synth, type]));
      return `${synth === undefined ? '' : 'i.synth = ? AND '}instr(char(10) || i.payload || char(10), char(10) || ? || char(10)) > 0`;
    });
    add(`(${['i.payload IS NULL', ...any].join(' OR ')})`, ...params);
  }
  if (query.keys) add('i.id IN (SELECT value FROM json_each(?))', JSON.stringify(idsOfKeys(sql, query.keys)));
  return where;
}

const withSql = (where: Where): string => (where.sets.length ? `WITH ${where.sets.join(', ')} ` : '');

const whereSql = (where: Where): string => (where.clauses.length ? `WHERE ${where.clauses.join(' AND ')}` : '');

const split = (value: SqlValue): string[] => (typeof value === 'string' && value ? value.split('\n') : []);

function rowOf(row: Record<string, SqlValue>): CatalogRow {
  const parent = row.parent_key === null ? null : String(row.parent_key);
  return {
    id: Number(row.id),
    key: row.key === null ? `${parent}#${row.entry}` : String(row.key),
    pack: String(row.slug),
    packTitle: String(row.title),
    root: String(row.root) as CatalogRoot,
    packPath: String(row.pack_path),
    file: String(row.file_path),
    entry: row.entry === null ? null : Number(row.entry),
    parent,
    section: String(row.section),
    name: String(row.name),
    kind: String(row.kind),
    synth: row.synth === null ? null : String(row.synth),
    category: split(row.category),
    categoryNative: row.category_native === null ? null : String(row.category_native),
    creators: split(row.creators),
    group: row.grp === null ? null : String(row.grp),
    variant: row.variant === null ? null : String(row.variant),
    primary: row.is_primary === 1,
    program: row.program === null ? null : Number(row.program),
    flags: Number(row.flags),
    preview: row.preview === 1,
    part: row.part === null || row.part === undefined ? null : Number(row.part),
    variants: Number(row.variants ?? 1),
    content: row.content === null || row.content === undefined ? null : String(row.content),
    copies: Number(row.copies ?? 1),
    payload: split(row.payload ?? null),
  };
}

/** A row's columns, its group's count of variants whether it is the group's head or not (catalog.sql, `rows`). */
const ROWS = statement('rows');

export interface Page {
  rows: CatalogRow[];
  /** How many rows the query gives in all, a folded group counted once. */
  total: number;
}

/**
 * The rows a query gives, as ids in the packs' order and each pack's own (the items' ids, `schema.ts`). With `fold`
 * (the default), a group whose items match gives one row: its head (the primary) when the head matches, else the first
 * of its items that does, so that a row is always one the query asked for (a DX7 variant under `@dx7`, not its FS1R
 * primary). An item of no group is a row of its own. Then rows that hold the same are one (`foldCopies`).
 */
export function hitsOf(sql: Sql, query: CatalogQuery, fold = true): number[] {
  const where = whereOf(sql, query);
  // SQLite gathers them as one value each, the items a group shows by another apart (a few hundred of the library's
  // 232,345); the order and the fold are the script's, which does both faster.
  const found = sql.all(
    `${withSql(where)}SELECT ${
      fold
        ? `json_group_array(i.id) FILTER (WHERE i.head IS NULL) AS ids, json_group_array(json_array(i.id, i.head)) FILTER (WHERE i.head IS NOT NULL) AS folded, ` +
          `json_group_array(json_array(i.id, i.content, i.head IS NOT NULL OR i.variants IS NOT NULL)) FILTER (WHERE i.content IS NOT NULL) AS contents`
        : 'json_group_array(i.id) AS ids'
    } FROM items i ${whereSql(where)}`,
    [...where.setParams, ...where.params],
  )[0];
  const own = Float64Array.from(JSON.parse(typeof found?.ids === 'string' ? found.ids : '[]') as number[]).sort();
  const contents = JSON.parse(typeof found?.contents === 'string' ? found.contents : '[]') as [number, string, number][];
  return fold ? foldCopies(groupRows(own, JSON.parse(typeof found?.folded === 'string' ? found.folded : '[]') as [number, number][]), contents) : Array.from(own);
}

const ITEM_SORT = (column: string): string => `SELECT id, ${column} AS value FROM items WHERE id IN (SELECT value FROM json_each(?))`;

/** What each row is sorted by: a statement over the ids that gives an id and a value. */
const SORTS: ReadonlyMap<string, string> = new Map([
  ['name', ITEM_SORT('name')],
  ['category', ITEM_SORT('category')],
  ['creator', ITEM_SORT('creators')],
  ['kind', ITEM_SORT('kind')],
  ['synth', ITEM_SORT('synth')],
  ['pack', 'SELECT i.id, p.title AS value FROM items i JOIN packs p ON p.id = i.pack WHERE i.id IN (SELECT value FROM json_each(?))'],
]);
const TAG_SORT = 'SELECT item AS id, value FROM tags WHERE key = ? AND item IN (SELECT value FROM json_each(?)) ORDER BY rowid';

/** The ids in the order of a query's `sort`, those alike in all of it as they were. */
function sortHits(sql: Sql, hits: number[], sort: readonly string[]): number[] {
  const ids = JSON.stringify(hits);
  const orders = sort.flatMap((by) => {
    const down = by.startsWith('-');
    const what = down ? by.slice(1) : by;
    const field = SORTS.get(what);
    const tag = /^tag:(.+)$/s.exec(what)?.[1];
    if (!field && tag === undefined) return [];
    const values = new Map<number, string>();
    for (const row of field ? sql.all(field, [ids]) : sql.all(TAG_SORT, [tag!.toLowerCase(), ids])) {
      const first = split(row.value ?? null)[0];
      if (first && !values.has(Number(row.id))) values.set(Number(row.id), sortKey(first, false));
    }
    return [{ down, values }];
  });
  return [...hits].sort((a, b) => {
    for (const { down, values } of orders) {
      const x = values.get(a);
      const y = values.get(b);
      if (x === y) continue;
      if (x === undefined || y === undefined) return x === undefined ? 1 : -1;
      return x < y !== down ? -1 : 1;
    }
    return 0;
  });
}

/**
 * The same ids in the order `search` gives them: the query's `sort`, else the rows named by its text first, those whose
 * name has its words and no others, in their order (spec/catalog.md, 3.3). A list keeps these for its query and takes each page by `rowsOf`.
 */
export function resultsOf(sql: Sql, query: CatalogQuery, fold = true): number[] {
  const hits = hitsOf(sql, query, fold);
  if (query.sort?.length) return sortHits(sql, hits, query.sort);
  const asked = parseText(query.text ?? '').words.map((word) => word.toLowerCase());
  if (!asked.length || hits.length < 2) return hits;
  const named = new Set<number>();
  for (const row of sql.all('SELECT id, name FROM items WHERE id IN (SELECT value FROM json_each(?))', [JSON.stringify(hits)])) {
    const words = wordsOf(String(row.name));
    if (words.length === asked.length && words.every((word, n) => word.toLowerCase() === asked[n])) named.add(Number(row.id));
  }
  return named.size ? [...hits.filter((id) => named.has(id)), ...hits.filter((id) => !named.has(id))] : hits;
}

/** The rows of the items that matched: those that stand for themselves (`own`, in order), and for each group one. */
function groupRows(own: Float64Array, folded: readonly [number, number][]): number[] {
  if (!folded.length) return Array.from(own);
  // A group whose head matched is shown by it, which is among `own`; else by the least of its items that matched.
  const has = (id: number): boolean => {
    let low = 0;
    let high = own.length - 1;
    while (low <= high) {
      const middle = (low + high) >> 1;
      if (own[middle] === id) return true;
      if (own[middle]! < id) low = middle + 1;
      else high = middle - 1;
    }
    return false;
  };
  const shown = new Map<number, number>();
  for (const [id, head] of folded) if (!has(head) && !(shown.get(head)! <= id)) shown.set(head, id);
  if (!shown.size) return Array.from(own);
  const rows = new Float64Array(own.length + shown.size);
  rows.set(own);
  rows.set(Array.from(shown.values()), own.length);
  return Array.from(rows.sort());
}

/**
 * Rows that hold the same, one (spec/catalog.md, 3.3): a group's row stays, so its variants stay in reach, and takes
 * the other rows of its content; of a content no group's row has, the first row stays. `contents` is each matched
 * item's `[id, content, whether it is a group's]`, of those that have a content.
 */
function foldCopies(rows: number[], contents: readonly [number, string, number][]): number[] {
  if (contents.length < 2) return rows;
  const of = new Map<number, [string, number]>();
  for (const [id, content, grouped] of contents) of.set(id, [content, grouped]);
  const grouped = new Set<string>();
  for (const id of rows) {
    const held = of.get(id);
    if (held?.[1]) grouped.add(held[0]);
  }
  const seen = new Set<string>();
  return rows.filter((id) => {
    const held = of.get(id);
    if (!held || held[1]) return true;
    if (grouped.has(held[0]) || seen.has(held[0])) return false;
    seen.add(held[0]);
    return true;
  });
}

/** The rows of these ids, in the order given; an id the catalog lacks gives nothing. */
export function rowsOf(sql: Sql, ids: readonly number[]): CatalogRow[] {
  if (!ids.length) return [];
  const rows = new Map(sql.all(`${ROWS} WHERE i.id IN (SELECT value FROM json_each(?))`, [JSON.stringify(ids)]).map((row) => [Number(row.id), rowOf(row)]));
  return ids.flatMap((id) => rows.get(id) ?? []);
}

/** A page of the rows a query gives (`resultsOf`), and how many it gives in all. */
export function search(sql: Sql, query: CatalogQuery, page: { offset?: number; limit?: number; fold?: boolean } = {}): Page {
  const hits = resultsOf(sql, query, page.fold ?? true);
  const limit = Math.max(0, Math.min(page.limit ?? 100, 10_000));
  const offset = Math.max(0, page.offset ?? 0);
  return { rows: rowsOf(sql, hits.slice(offset, offset + limit)), total: hits.length };
}

/** The items of a group in their order: the variants a folded row stands for. */
export function groupItems(sql: Sql, pack: string, group: string): CatalogRow[] {
  return sql.all(`${ROWS} WHERE i.pack = (SELECT id FROM packs WHERE slug = ?) AND i.grp = ? AND i.entry IS NULL ORDER BY i.id`, [pack, group]).map(rowOf);
}

/** The items that hold what a key's item holds, in their order, itself among them (spec/catalog.md, 3.5). */
export function copiesOf(sql: Sql, key: string): CatalogRow[] {
  const [id] = idsOfKeys(sql, [key]);
  if (id === undefined) return [];
  return sql.all(`${ROWS} WHERE i.id = ? OR i.content = (SELECT content FROM items WHERE id = ?) ORDER BY i.id`, [id, id]).map(rowOf);
}

/** The entries a patch holds, in their order. */
export function entriesOf(sql: Sql, key: string): CatalogRow[] {
  const [id] = idsOfKeys(sql, [key]);
  return id === undefined ? [] : sql.all(`${ROWS} WHERE i.parent = ? ORDER BY i.id`, [id]).map(rowOf);
}

const FACET_VALUE: Readonly<Record<Exclude<Facet, 'pack' | 'category'>, string>> = {
  kind: 'i.kind',
  synth: 'i.synth',
  categoryNative: 'i.category_native',
};

/** How many items each value of a facet has under the query, the facet's own choice left out; most first. */
export function facetCounts(sql: Sql, query: CatalogQuery, facet: Facet): { value: string; count: number }[] {
  const where = whereOf(sql, query, facet);
  const params = [...where.setParams, ...where.params];
  if (facet === 'category') {
    // Each line of an item's once.
    const counts = new Map<string, number>();
    for (const row of sql.all(`${withSql(where)}SELECT i.category AS lines, count(*) AS n FROM items i ${whereSql(where)} GROUP BY i.category`, params))
      for (const line of new Set(split(row.lines))) if (line) counts.set(line, (counts.get(line) ?? 0) + Number(row.n));
    return [...counts]
      .map(([value, count]) => ({ value, count }))
      .sort((a, b) => b.count - a.count || (a.value < b.value ? -1 : 1));
  }
  const counted =
    facet === 'pack'
      ? `SELECT p.slug AS value, c.n FROM (SELECT i.pack, count(*) AS n FROM items i ${whereSql(where)} GROUP BY i.pack) c JOIN packs p ON p.id = c.pack`
      : `SELECT ${FACET_VALUE[facet]} AS value, count(*) AS n FROM items i ${whereSql(where)} GROUP BY value HAVING value IS NOT NULL`;
  return sql
    .all(`${withSql(where)}${counted} ORDER BY n DESC, value`, params)
    .map((row) => ({ value: String(row.value), count: Number(row.n) }));
}

/** The tags of the items a query gives, by key and value, with how many items have each; most first. */
export function tagCounts(sql: Sql, query: CatalogQuery, limit = 200): { source: string; key: string; value: string; count: number }[] {
  const where = whereOf(sql, query);
  return sql
    .all(
      `${withSql(where)}SELECT t.source, t.key, t.value, count(DISTINCT t.item) AS n FROM tags t JOIN items i ON i.id = t.item
       ${whereSql(where)} GROUP BY t.source, t.key, t.value ORDER BY n DESC, t.key, t.value LIMIT ?`,
      [...where.setParams, ...where.params, limit],
    )
    .map((row) => ({ source: String(row.source), key: String(row.key), value: String(row.value), count: Number(row.n) }));
}

/** The packs in their order, with what a list of packs shows. */
export function listPacks(sql: Sql): { place: number; slug: string; title: string; root: CatalogRoot; owner: string; items: number; image: string | null; path: string }[] {
  return sql.all(statement('list_packs')).map((row) => ({
    place: Number(row.id),
    slug: String(row.slug),
    title: String(row.title),
    root: String(row.root) as CatalogRoot,
    owner: String(row.owner),
    items: Number(row.items),
    image: row.image === null ? null : String(row.image),
    path: String(row.path),
  }));
}
