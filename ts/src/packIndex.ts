/**
 * A pack's `index.json` (spec/format.md, section 7.4): its files and a row for each patch and each entry a patch holds,
 * with what a list shows and filters on. The catalog is made from these rows (`build.ts`); how an app makes them from
 * its packs is its own.
 */

export const SYNPACK_INDEX_FORMAT = 'synpack-index';
export const SYNPACK_INDEX_VERSION = 1;

/** The members of a row, in the order a row holds them. */
export const SYNPACK_INDEX_COLUMNS = [
  'key',
  'file',
  'entry',
  'parent',
  'section',
  'name',
  'kind',
  'synth',
  'category',
  'categoryNative',
  'creators',
  'tags',
  'group',
  'variant',
  'primary',
  'program',
  'flags',
  'preview',
  'generated',
  'part',
  'content',
  'payload',
] as const;

/** CLAP's flags as the catalog keeps them, one bit each. */
export const ITEM_FLAGS = { factory: 1, user: 2, demo: 4 } as const;

export interface SynpackItem {
  key: string;
  /** Its file's place in `files`. */
  file: number;
  /** Its place in its file (CLAP's load key), from 0; null for the whole file. */
  entry: number | null;
  /** The row of the patch an entry is part of. */
  parent: number | null;
  /** The folder it is in, under the pack's sections; '' at the top. */
  section: string;
  name: string;
  /** `performance`, `voice`, `fseq`, `song`, `kit`. */
  kind: string;
  /** A kind of `src/engine/kinds/kinds.json` (`fs1r`, `dx7` ...), or the family's name in lower case where it has none. */
  synth: string | null;
  /** The shared categories (docs/37, section 5), the main one first. */
  category: string[];
  categoryNative: string | null;
  creators: string[];
  tags: string[];
  group: string | null;
  variant: string | null;
  primary: boolean;
  program: number | null;
  flags: number;
  /** Whether it has a clip to hear. */
  preview: boolean;
  /** Its generated tags (a `.synp`'s `meta.analysis.tags`); absent in an index of revision 1. */
  generated?: string[];
  /**
   * The part of its patch's sound an entry plays, from 1, as the patch's `contents` gives it; null for a patch and a
   * bank's program, absent in an index before revision 3.
   */
  part?: number | null;
  /**
   * What it holds, as its writer derives it from all the data it loads and never from where it is: two items with the
   * same content hold the same, so a list shows them once (synp's spec/format.md, 7.4); null or absent when not known.
   */
  content?: string | null;
  /** The types of what a patch loads, in the order of its loads (`fs1x`, `sysex`); null or absent for an entry and when not known. */
  payload?: string[] | null;
}

/**
 * `[path, format, size, sha256, content]`: a file of the pack, its format its extension, `content` a patch's content
 * hash (synp's spec/format.md, 3.5) or null. An index of revision 1 has the first four.
 */
export type SynpackFile = [string, string, number, string | null, (string | null)?];

/** The members of an index that hold its rows. */
export interface SynpackRows {
  columns: readonly string[];
  items: unknown[][];
}

export const extensionOf = (path: string): string => {
  const name = path.slice(path.lastIndexOf('/') + 1);
  const dot = name.lastIndexOf('.');
  return dot > 0 ? name.slice(dot + 1).toLowerCase() : '';
};

/** A row as `index.json` holds it: the members in `SYNPACK_INDEX_COLUMNS`' order, booleans as 0 and 1. */
export const itemRow = (item: SynpackItem): unknown[] =>
  SYNPACK_INDEX_COLUMNS.map((column) => {
    const value = column === 'generated' ? (item.generated ?? []) : column === 'part' || column === 'content' || column === 'payload' ? (item[column] ?? null) : item[column];
    return typeof value === 'boolean' ? (value ? 1 : 0) : value;
  });

/** A row of `index.json` read back. */
export function rowItem(columns: readonly string[], row: readonly unknown[]): SynpackItem {
  const out: Record<string, unknown> = {};
  columns.forEach((column, at) => {
    out[column] = row[at];
  });
  for (const flag of ['primary', 'preview'] as const) out[flag] = out[flag] === 1 || out[flag] === true;
  return out as unknown as SynpackItem;
}

/** The items of an index, as objects. */
export const itemsOf = (index: SynpackRows): SynpackItem[] => index.items.map((row) => rowItem(index.columns, row));

