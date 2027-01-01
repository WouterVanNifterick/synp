/**
 * The library's interface (spec/library.md) in TypeScript: every request, answer and event as a type, and a client over
 * any transport that carries JSON text. The library itself runs elsewhere: in the app's C++, or behind `synp serve`
 * (`nodeServe.ts`). Members named `bytes` are `Uint8Array`s here and base64 on the wire.
 */

import type { RiffAnswer } from './riff';
import type { CatalogQuery } from './query';
import type { CatalogRoot, CatalogRow } from './types';

export type Key = string;

/** Every op of spec/library.md, revision 11. */
export const LIBRARY_OPS = [
  'search', 'facets', 'tags', 'packs', 'pack', 'group', 'entries', 'copies', 'get', 'history', 'diff', 'step', 'similar',
  'save', 'put', 'describe', 'editPatch', 'createPack', 'editPack', 'renamePack', 'removePack', 'copyPack',
  'createSection', 'renameSection', 'removeSection', 'move', 'copy', 'duplicate', 'remove', 'restore', 'emptyTrash',
  'refresh', 'batch', 'star', 'rate', 'tag', 'hide', 'mark', 'junk', 'markName', 'undo', 'redo', 'journal',
  'bulk', 'rename', 'validate', 'dedupe', 'import', 'export', 'analyse',
] as const;

/** The colour marks, 1 to 7 (spec/browse.md, section 6); 0 is none. */
export const MARK_COLOURS = ['red', 'orange', 'yellow', 'green', 'cyan', 'blue', 'purple'] as const;

/** A catalog query and the user's state (library.md, section 7). Junk is hidden unless `junk` says otherwise. */
export interface LibraryQuery extends CatalogQuery {
  starred?: boolean;
  /** At least this many stars. */
  rating?: number;
  userTags?: readonly string[];
  marks?: readonly number[];
  junk?: 'hide' | 'show' | 'only';
}

/** A catalog row with the user's state, always present. */
export interface LibraryRow extends CatalogRow {
  star: boolean;
  rating: number;
  userTags: string[];
  /** A colour, 1 to 7; 0 for none. */
  mark: number;
  junk: boolean;
  /** With `search`'s `tags`: the creator's and the generated ones. */
  tags?: { source: string; key: string; value: string }[];
}

export type LibraryFacet = 'kind' | 'synth' | 'category' | 'categoryNative' | 'pack' | 'creator';
export interface Count { value: string; count: number }
export interface TagCount { source: string; key: string; value: string; count: number }

/** A place in a pack: its slug and the path in it. */
export interface Place { pack: string; path: string }

/** What a write did or, with `dryRun`, would do (library.md 8.1). */
export interface LibraryChange {
  files?: { do: string; pack: string; path: string; to?: string; toPack?: string; toPath?: string; content?: string; size?: number }[];
  meta?: { key: Key; member: string; from: unknown; to: unknown }[];
  state?: { key: Key; member: string; from: unknown; to: unknown }[];
  keys?: { from: Key; to: Key }[];
  packs?: string[];
  journal?: number;
}

export interface Payload { file: string; type: string; holds: string[]; bytes: Uint8Array }
export interface Problem { pack?: string; path?: string; key?: Key; problem: string; [member: string]: unknown }

type Targets = { keys: Key[] } | { items: Place[] };
type One = { key: Key } | { item: Place };
interface Write { dryRun?: boolean }
interface OnePatch extends Write { ifContent?: string }
type Changed = { change: LibraryChange };

/** Each op's members. */
export interface LibraryRequests {
  search: { query?: LibraryQuery; offset?: number; limit?: number; fold?: boolean; tags?: boolean };
  facets: { query?: LibraryQuery; facets: LibraryFacet[] };
  tags: { query?: LibraryQuery; limit?: number };
  packs: object;
  pack: { pack: string; cover?: boolean };
  group: { pack: string; group: string };
  entries: { key: Key };
  copies: { key: Key };
  get: ({ key: Key } | { keys: Key[] }) & { file?: boolean; loads?: boolean; system?: boolean; riffs?: boolean; version?: number };
  history: { key: Key };
  diff: { a: { key: Key; version?: number }; b: { key: Key; version?: number } };
  step: { query?: LibraryQuery; fold?: boolean; key: Key; by?: number };
  similar: { key: Key; query?: LibraryQuery; fold?: boolean; limit?: number };
  save: OnePatch & { pack?: string; section?: string; path?: string; replace?: Key; item?: Place; meta: Record<string, unknown>; payloads: Payload[]; media?: { file: string; bytes: Uint8Array }[] };
  put: Write & { pack: string; section?: string; files: { path: string; bytes: Uint8Array }[]; unique?: boolean };
  describe: Write & { pack: string; path: string; item?: Record<string, unknown>; entries?: Record<string, Record<string, unknown>> };
  editPatch: OnePatch & One & { set?: Record<string, unknown>; remove?: string[] };
  createPack: Write & { source: string; id: string; manifest?: Record<string, unknown> };
  editPack: Write & { pack: string; set?: Record<string, unknown>; remove?: string[]; cover?: { file: string; bytes: Uint8Array } };
  renamePack: Write & { pack: string; id: string; title?: string };
  removePack: Write & { pack: string };
  copyPack: Write & { pack: string; source: string; id?: string };
  createSection: Write & { pack: string; path: string };
  renameSection: Write & { pack: string; path: string; to: string };
  removeSection: Write & { pack: string; path: string };
  move: Write & Targets & { to: { pack: string; section?: string; path?: string } };
  copy: Write & Targets & { to: { pack: string; section?: string; path?: string } };
  duplicate: Write & Targets;
  remove: Write & Targets;
  restore: OnePatch & One & { version: number };
  emptyTrash: Write & { before?: number };
  refresh: { force?: boolean };
  batch: Write & { requests: LibraryRequest[] };
  star: Write & { keys: Key[]; on: boolean };
  rate: Write & { keys: Key[]; rating: number };
  tag: Write & { keys: Key[]; add?: string[]; remove?: string[] };
  hide: Write & { keys: Key[]; tags: string[]; on: boolean };
  mark: Write & { keys: Key[]; color: number };
  junk: Write & { keys: Key[]; on: boolean };
  /** The user's own name for a colour (1 to 7); an empty name takes it away. At most 32 characters. */
  markName: Write & { color: number; name: string };
  undo: object;
  redo: object;
  journal: { limit?: number };
  bulk: Write & ({ keys: Key[] } | { query: LibraryQuery }) & { set?: Record<string, unknown>; addTags?: string[]; removeTags?: string[] };
  rename: Write & { keys: Key[]; names?: string[]; find?: string; replace?: string; regex?: boolean; paths?: string[] };
  validate: Write & ({ pack: string } | { keys: Key[] }) & { fix?: boolean };
  dedupe: { pack?: string };
  import: Write & { pack: string; section?: string; files?: { name: string; bytes: Uint8Array }[]; paths?: string[]; as?: 'raw' | 'synp' };
  export: ({ keys: Key[] } | { pack: string }) & { to: 'synpack' | 'bank'; kind?: string };
  /** Works out the tags of `limit` items (1) that some analyser has not answered for yet; again until `left` is 0. */
  analyse: { query?: LibraryQuery; limit?: number };
}

export interface GetAnswer {
  row: LibraryRow;
  pack: string;
  path: string;
  entry: number | null;
  file?: string;
  meta?: Record<string, unknown>;
  loads?: { type: string; files: string[]; bytes: Uint8Array }[];
  bytes?: Uint8Array;
  /** With `riffs`: a `.synp`'s riffs, each its events or why it cannot be played (library.md 7). */
  riffs?: RiffAnswer[];
}

/** Each op's `ok`. Answers grow: a member not named here may be there. */
export interface LibraryAnswers {
  search: { total: number; rows: LibraryRow[]; ready: boolean };
  facets: Partial<Record<LibraryFacet, Count[]>> & { ready?: boolean };
  /** `markNames`: the user's names for colours, by the colour's number as a string; `{}` when none. */
  tags: { tags: TagCount[]; markNames: Record<string, string> };
  packs: { packs: { slug: string; id: string; source: string; root: CatalogRoot; title: string; bank: number | null; items: number; writable: boolean; reason?: string; stamp: string; dir?: string }[]; problems: Problem[] };
  pack: { pack: Record<string, unknown> & { sections: string[]; writable: boolean; reason?: string; dir?: string } };
  group: { rows: LibraryRow[] };
  entries: { rows: LibraryRow[] };
  copies: { rows: LibraryRow[] };
  get: GetAnswer & { items?: (GetAnswer | { key: Key; error: { code: string; message: string } })[] };
  history: { versions: { n: number; modified: string; size: number; content: string }[] };
  diff: { meta: { member: string; a: unknown; b: unknown }[]; entries: { name: string; a: unknown; b: unknown }[]; params?: unknown[] };
  step: { key: Key | null; row: LibraryRow | null; place: number | null; total: number };
  similar: { rows: (LibraryRow & { score: number })[] };
  save: Changed & { key: Key; pack: string; path: string; content: string; written: boolean };
  put: Changed & { keys?: Key[]; paths?: string[] };
  describe: Changed;
  editPatch: Changed & { key: Key };
  createPack: Changed & { pack: string };
  editPack: Changed;
  renamePack: Changed & { pack: string };
  removePack: Changed;
  copyPack: Changed & { pack: string };
  createSection: Changed;
  renameSection: Changed;
  removeSection: Changed;
  move: Changed;
  copy: Changed & { keys?: Key[] };
  duplicate: Changed & { keys?: Key[] };
  remove: Changed;
  restore: Changed;
  emptyTrash: { deleted: number[]; size: number };
  refresh: { changed: string[]; problems: Problem[] };
  batch: Changed & { results: unknown[] };
  star: Changed;
  rate: Changed;
  tag: Changed;
  hide: Changed;
  mark: Changed;
  junk: Changed;
  markName: Changed;
  undo: Changed & { undoes?: number };
  redo: Changed;
  journal: { entries: { id: number; at: string; op: string; summary: string; undone: boolean }[] };
  bulk: Changed & { skipped?: { key: Key; reason: string }[] };
  rename: Changed;
  validate: Changed & { problems: Problem[] };
  dedupe: { groups: Key[][] };
  import: Changed & { skipped?: { name: string; reason: string }[] };
  export: { bytes: Uint8Array };
  analyse: { done: number; left: number };
}

export type LibraryOp = keyof LibraryRequests;
export type LibraryRequest<O extends LibraryOp = LibraryOp> = O extends LibraryOp ? { op: O; id?: number | string } & LibraryRequests[O] : never;

export type LibraryEvent =
  | { event: 'indexing'; done: number; total: number }
  | { event: 'ready' }
  | { event: 'changed'; packs: string[]; keys: Key[]; why: 'write' | 'refresh' | 'state' | 'analyse' }
  | { event: 'progress'; id: number | string; done: number; total: number };

/** An answer `{ error }`, thrown: its `code` (library.md 6.2) and the members besides. */
export class LibraryError extends Error {
  readonly code: string;
  readonly detail: Record<string, unknown>;
  constructor(error: { code: string; message?: string; [member: string]: unknown }) {
    super(error.message || error.code);
    this.name = 'LibraryError';
    this.code = error.code;
    this.detail = error;
  }
}

/** Carries JSON text: a request out and its answer back, and events where it can. */
export interface LibraryTransport {
  send(request: string): Promise<string>;
  /** Events as JSON text; answers how to stop listening. */
  listen?(listener: (event: string) => void): () => void;
}

const base64Of = (bytes: Uint8Array): string => {
  let binary = '';
  for (let i = 0; i < bytes.length; i += 0x8000) binary += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
  return btoa(binary);
};
const bytesOf = (base64: string): Uint8Array => Uint8Array.from(atob(base64), (c) => c.charCodeAt(0));

/** JSON text, members named `bytes` as base64. */
export const libraryText = (value: unknown): string =>
  JSON.stringify(value, (name, v: unknown) => (name === 'bytes' && v instanceof Uint8Array ? base64Of(v) : v));

/** A value from JSON text, members named `bytes` as `Uint8Array`s. */
export const libraryValue = (text: string): unknown =>
  JSON.parse(text, (name, v: unknown) => (name === 'bytes' && typeof v === 'string' ? bytesOf(v) : v));

export class LibraryClient {
  private next = 1;
  constructor(private readonly transport: LibraryTransport) {}

  /** A request's `ok`; an `error` is thrown as a `LibraryError`. */
  async call<O extends LibraryOp>(request: LibraryRequest<O>): Promise<LibraryAnswers[O]> {
    const sent = request.id === undefined ? { ...request, id: this.next++ } : request;
    const answer = libraryValue(await this.transport.send(libraryText(sent))) as { ok?: unknown; error?: { code: string } };
    if (answer.error) throw new LibraryError(answer.error);
    return answer.ok as LibraryAnswers[O];
  }

  /** The library's events, where the transport carries them; answers how to stop listening. */
  onEvent(listener: (event: LibraryEvent) => void): () => void {
    return this.transport.listen?.((text) => listener(libraryValue(text) as LibraryEvent)) ?? (() => {});
  }
}

/** Requests as `POST <url>`, answers as the response's text; events from an `EventSource` at `events`, if given. */
export function httpTransport(url: string, events?: string): LibraryTransport {
  return {
    async send(request) {
      const response = await fetch(url, { method: 'POST', headers: { 'content-type': 'application/json' }, body: request });
      if (!response.ok) throw new Error(`${url}: HTTP ${response.status}`);
      return response.text();
    },
    listen: events
      ? (listener) => {
          const source = new EventSource(events);
          source.onmessage = (message) => listener(String(message.data));
          return () => source.close();
        }
      : undefined,
  };
}
