/**
 * A `.synp` patch (spec/format.md, section 3, revision 2): `meta.json` and the entries beside it, read from a
 * zip, from the entries of an exploded `<name>.synp/` folder, or from FSVR's `.fsvr` preset (XML with the SysEx in
 * base64). Written as a zip in name order, dated 1980-01-01, its
 * entries deflated but for media and what deflate does not shrink (`writeSynp`), or every entry stored
 * (`writeSynpStored`), the form whose bytes every implementation gives alike. A save that would not change the patch's
 * content (`synpContent`) is not written (`saveSynp`). Entries this code does not know are kept as they were.
 */

import { deflateRaw, readZipEntries, writeZip, ZipError, zipEntryNames, zipTime } from "./zip";
import { emptyMeta, metaJson, parseMeta, type SynpMeta, type SynpPayload } from "./meta";

export const SYNP_EXTENSION = "synp";
export const SYNP_META = "meta.json";
export const SYNP_SYSEX = "patch.syx";
export const SYNP_FS1X = "fs1x.json";

/** A patch is at most this big unpacked, and holds at most this many entries. */
export const SYNP_LIMITS = { files: 4096, bytes: 64 * 1024 * 1024 };

/** Entries a writer stores rather than deflates: media, which deflate does not shrink. */
export const SYNP_STORED = /\.(?:ogg|jpe?g|png|webp)$/i;

/** The entries of split SysEx: `data/performance.syx`, `data/voice-1.syx` (section 3.1). */
const DATA_SYSEX = /^data\/[^/]+\.syx$/i;

export interface Synp {
  meta: SynpMeta;
  /** Every entry but `meta.json`, by its path inside the patch. */
  entries: Map<string, Uint8Array>;
  /** What could not be taken as written. */
  problems: string[];
}

const decoder = new TextDecoder();
const encoder = new TextEncoder();

/** The opening of FSVR's version 1, `<fsvr version="1"`, after an optional XML declaration. */
export function isFsvrXml(bytes: Uint8Array): boolean {
  const head = decoder.decode(bytes.subarray(0, 256)).replace(/^﻿/, "");
  return /^\s*(?:<\?xml[^>]*>\s*)?<fsvr\b[^>]*\bversion\s*=\s*"1"/.test(head);
}

/** Whether the bytes are a zip whose top holds `meta.json` or `patch.syx`, or FSVR's XML `.fsvr`. */
export function looksLikeSynp(bytes: Uint8Array): boolean {
  const names = zipEntryNames(bytes);
  if (names) return names.includes(SYNP_META) || names.includes(SYNP_SYSEX);
  return isFsvrXml(bytes);
}

const XML_ENTITIES: Record<string, string> = { amp: "&", lt: "<", gt: ">", quot: '"', apos: "'" };
const unescapeXml = (text: string): string =>
  text.replace(/&(#x[0-9a-f]+|#\d+|amp|lt|gt|quot|apos);/gi, (_, e: string) =>
    e[0] === "#" ? String.fromCodePoint(e[1] === "x" || e[1] === "X" ? parseInt(e.slice(2), 16) : parseInt(e.slice(1), 10)) : XML_ENTITIES[e.toLowerCase()]!,
  );

function base64Bytes(text: string): Uint8Array {
  const clean = text.replace(/\s+/g, "");
  const binary = atob(clean);
  const out = new Uint8Array(binary.length);
  for (let i = 0; i < binary.length; i += 1) out[i] = binary.charCodeAt(i);
  return out;
}

/** FSVR's version 1: `<fsvr version="1" type="…"><name/><category/><sysex encoding="base64"/></fsvr>`. */
function readFsvrXml(bytes: Uint8Array): Synp {
  const text = decoder.decode(bytes);
  const element = (tag: string): string | undefined => {
    const match = new RegExp(`<${tag}\\b[^>]*>([\\s\\S]*?)</${tag}>`).exec(text);
    return match ? unescapeXml(match[1]!.trim()) : undefined;
  };
  const type = /<fsvr\b[^>]*\btype\s*=\s*"([^"]*)"/.exec(text)?.[1];
  const sysex = /<sysex\b[^>]*>([\s\S]*?)<\/sysex>/.exec(text)?.[1];
  if (sysex === undefined) throw new ZipError("an FSVR preset with no sysex element");
  const meta: SynpMeta = { ...emptyMeta(element("name") ?? ""), version: 0 };
  if (type) meta.kind = type;
  const category = element("category");
  if (category) meta.categoryNative = category;
  return { meta, entries: new Map([[SYNP_SYSEX, base64Bytes(sysex)]]), problems: [] };
}

/**
 * Whether a folder named `<name>.synp` is an exploded patch rather than a section of a pack: it holds `meta.json` or
 * `patch.syx` (section 3). `names` are its files' paths under it, `/` between folders.
 */
export function isSynpFolder(folder: string, names: Iterable<string>): boolean {
  if (!/\.synp$/i.test(folder)) return false;
  for (const name of names) if (name === SYNP_META || name === SYNP_SYSEX) return true;
  return false;
}

/**
 * A patch from its entries, `meta.json` among them or not (an older zip may have none): a zip's, or an exploded
 * folder's files by their paths under it. Held to `SYNP_LIMITS` as a zip is.
 */
export function synpFromEntries(entries: Iterable<readonly [string, Uint8Array]>): Synp {
  const map = new Map<string, Uint8Array>();
  let metaText: string | undefined;
  let bytes = 0;
  for (const [name, data] of entries) {
    bytes += data.length;
    if (map.size >= SYNP_LIMITS.files) throw new ZipError(`more than ${SYNP_LIMITS.files.toLocaleString("en")} files`);
    if (bytes > SYNP_LIMITS.bytes) throw new ZipError(`more than ${Math.round(SYNP_LIMITS.bytes / 2 ** 20)} MB unpacked`);
    if (name === SYNP_META) metaText = decoder.decode(data);
    else map.set(name, data);
  }
  if (metaText === undefined && !map.has(SYNP_SYSEX)) throw new ZipError(`neither ${SYNP_META} nor ${SYNP_SYSEX}: not a patch file`);
  if (metaText === undefined) return { meta: { ...emptyMeta(), version: 0 }, entries: map, problems: [] };
  const { meta, problems } = parseMeta(metaText);
  return { meta, entries: map, problems };
}

/** A `.synp` or `.fsvr` read from its bytes. Throws a `ZipError` saying why when it is neither. */
export async function readSynp(bytes: Uint8Array): Promise<Synp> {
  if (zipEntryNames(bytes)) {
    const entries = await readZipEntries(bytes, SYNP_LIMITS);
    return synpFromEntries(entries.map((e) => [e.name, e.data] as const));
  }
  if (isFsvrXml(bytes)) return readFsvrXml(bytes);
  throw new ZipError("not a zip archive and not an FSVR preset");
}

/**
 * The entries as written: `meta.json` from `meta`, then every entry, all in name order, each dated `at` (section 3.2),
 * `yyyy-mm-ddThh:mm:ss` on the writer's clock; now when not given.
 */
export function synpEntries(synp: Pick<Synp, "meta" | "entries">, at: string = zipTime()): { name: string; data: Uint8Array; modified: string }[] {
  const all: { name: string; data: Uint8Array; modified: string }[] = [{ name: SYNP_META, data: encoder.encode(metaJson(synp.meta)), modified: at }];
  for (const [name, data] of synp.entries) if (name !== SYNP_META) all.push({ name, data, modified: at });
  return all.sort((a, b) => (a.name < b.name ? -1 : a.name > b.name ? 1 : 0));
}

/**
 * A `.synp` as bytes with every entry stored, dated `at` (now when not given): the same patch written at the same time
 * gives the same bytes in every implementation.
 */
export function writeSynpStored(synp: Pick<Synp, "meta" | "entries">, at?: string): Uint8Array {
  return writeZip(synpEntries(synp, at));
}

/**
 * A `.synp` as bytes, as a writer SHOULD write it (section 3.2): each entry deflated, but for media (`SYNP_STORED`) and
 * an entry whose deflated form is not smaller, which are stored; each dated `at`, now when not given. The same patch
 * written at the same time gives this code the same bytes; another implementation's deflate may pack it otherwise, with
 * the same content.
 */
export async function writeSynp(synp: Pick<Synp, "meta" | "entries">, at?: string): Promise<Uint8Array> {
  const entries = synpEntries(synp, at);
  const packed = new Map<string, Uint8Array>();
  for (const entry of entries) {
    if (entry.data.length === 0 || SYNP_STORED.test(entry.name)) continue;
    const deflated = await deflateRaw(entry.data);
    if (deflated.length < entry.data.length) packed.set(entry.name, deflated);
  }
  return writeZip(entries, (entry) => packed.get(entry.name));
}

const hex = (bytes: ArrayBuffer): string => [...new Uint8Array(bytes)].map((b) => b.toString(16).padStart(2, "0")).join("");
const sha256 = async (bytes: Uint8Array): Promise<string> => hex(await crypto.subtle.digest("SHA-256", bytes as Uint8Array<ArrayBuffer>));

/**
 * A patch's content hash (section 3.5): the SHA-256 of one line `<SHA-256 of the entry's bytes> <name>\n` for each
 * entry, `meta.json` among them, in name order by UTF-16 code unit. However a patch is packed, the same content gives
 * the same hash.
 */
export async function synpContent(entries: Iterable<readonly [string, Uint8Array]>): Promise<string> {
  const sorted = [...entries].sort(([a], [b]) => (a < b ? -1 : a > b ? 1 : 0));
  const lines: string[] = [];
  for (const [name, data] of sorted) lines.push(`${await sha256(data)} ${name}\n`);
  return sha256(encoder.encode(lines.join("")));
}

/** The content hash of a patch as it would be written: `meta.json` from `meta`, then its entries. */
export const contentOfSynp = (synp: Pick<Synp, "meta" | "entries">): Promise<string> =>
  synpContent(synpEntries(synp).map((e) => [e.name, e.data] as const));

/** The content hash of a `.synp` file as it is: its entries as stored, `meta.json` as written in it. */
export async function synpFileContent(bytes: Uint8Array): Promise<string> {
  const entries = await readZipEntries(bytes, SYNP_LIMITS);
  return synpContent(entries.map((e) => [e.name, e.data] as const));
}

/**
 * The bytes to save a patch as, or undefined when the file it would replace already holds the same content: a writer
 * MUST NOT rewrite such a file (section 3.2), so a patch's date is when its content last changed. A file that is not a
 * readable zip is replaced. The entries are dated `at`, now when not given.
 */
export async function saveSynp(synp: Pick<Synp, "meta" | "entries">, existing?: Uint8Array, at?: string): Promise<Uint8Array | undefined> {
  if (existing) {
    const before = await synpFileContent(existing).catch(() => undefined);
    if (before !== undefined && before === (await contentOfSynp(synp))) return undefined;
  }
  return writeSynp(synp, at);
}

/** One load: the payloads of one type, in the order they are sent (section 3.1). */
export interface SynpLoad {
  type: string;
  files: SynpPayload[];
}

/** Whether a payload is system settings: the user's, so a load leaves them out unless asked (section 3.1). */
const isSystem = ({ file, holds }: SynpPayload): boolean => (holds?.length ? holds.every((held) => held === "system") : file === "data/system.syx");

/**
 * The loads in the order a reader tries them (section 3.1): the payloads of `meta.payload` the patch has, by type, the
 * types in the order they first appear; without a list, or when none of it is there, `fs1x.json`, then `patch.syx` or
 * else every `data/*.syx` in name order. A patch that has `patch.syx` and `data/*.syx` both is read without the latter.
 * The system settings it holds are left out, unless `system` is set.
 */
export function loadsOf(synp: Pick<Synp, "meta" | "entries">, system = false): SynpLoad[] {
  const whole = synp.entries.has(SYNP_SYSEX);
  const present = (file: string): boolean => synp.entries.has(file) && !(whole && DATA_SYSEX.test(file));
  let payloads = (synp.meta.payload ?? []).filter((p) => present(p.file));
  if (payloads.length === 0) {
    payloads = [];
    if (synp.entries.has(SYNP_FS1X)) payloads.push({ file: SYNP_FS1X, type: "fs1x" });
    if (whole) payloads.push({ file: SYNP_SYSEX, type: "sysex" });
    else for (const file of [...synp.entries.keys()].filter((name) => DATA_SYSEX.test(name)).sort()) payloads.push({ file, type: "sysex" });
  }
  const loads: SynpLoad[] = [];
  for (const payload of payloads) {
    if (!system && isSystem(payload)) continue;
    const load = loads.find((l) => l.type === payload.type);
    if (load) load.files.push(payload);
    else loads.push({ type: payload.type, files: [payload] });
  }
  return loads;
}

/** Every payload in the order a reader tries them: each load's files, the loads in order (`loadsOf`), system settings too. */
export const payloadsOf = (synp: Pick<Synp, "meta" | "entries">): SynpPayload[] => loadsOf(synp, true).flatMap((load) => load.files);
