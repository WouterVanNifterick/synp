/**
 * `meta.json` of a `.synp` patch (spec/format.md, section 4): what the payload cannot say. Read from this
 * format's version 1, older members (an `author`, a category by name) taken as this version's; written in the spec's
 * member order, with every member this reader has no name for after them, as it was read.
 */

export const SYNP_FORMAT = "synp";
export const SYNP_VERSION = 1;

export interface SynpPayload {
  /** The entry, `patch.syx`, `fs1x.json`, `data/voice-1.syx`. */
  file: string;
  /** `sysex`, `fs1x`, `vstpreset`, `clap-preset`, `fxp`, or another plugin's own. */
  type: string;
  /** What the file holds: `performance`, `voice`, `fseq`, `system`, `tuning`. */
  holds?: string[];
}

export interface SynpContent {
  /** `performance`, `voice`, `fseq`. */
  kind: string;
  name: string;
  /** The part it plays on, from 1. */
  part?: number;
  /** Its synth kind, where it is not the patch's: a part of an FS1x document. */
  synth?: string;
}

export interface SynpLink {
  rel: string;
  uid: string;
}

/** What a tool measured from a render of the patch (section 4): its `tags` are the patch's generated tags. */
export interface SynpAnalysis {
  version?: string | number;
  renderer?: string;
  descriptors?: Record<string, unknown>;
  tags?: string[];
  [member: string]: unknown;
}

/** A riff the patch holds (section 3.6): its entry, what it is called, where it came from. */
export interface SynpRiff {
  file: string;
  name?: string;
  from?: string;
  [member: string]: unknown;
}

export interface SynpMeta {
  format: typeof SYNP_FORMAT;
  /** 0 for FSVR's XML `.fsvr` and a zip with no `meta.json`, which this format grew from. */
  version: number;
  uid?: string;
  name: string;
  kind?: string;
  synth?: string;
  synths?: string[];
  plugin?: string;
  category?: string[];
  categoryNative?: string;
  creators?: string[];
  description?: string;
  created?: string;
  modified?: string;
  tags?: string[];
  flags?: string[];
  group?: string;
  variant?: string;
  primary?: boolean;
  payload?: SynpPayload[];
  contents?: SynpContent[];
  image?: string;
  imageCredit?: { what?: string; who?: string; licence?: string; url?: string };
  origin?: Record<string, unknown>;
  provenance?: Record<string, unknown>;
  licence?: string;
  links?: SynpLink[];
  analysis?: SynpAnalysis;
  riffs?: SynpRiff[];
  [member: string]: unknown;
}

/** The members in the order a writer puts them; any other member follows, in the order it was read. */
export const META_ORDER = [
  "format",
  "version",
  "uid",
  "name",
  "kind",
  "synth",
  "synths",
  "plugin",
  "category",
  "categoryNative",
  "creators",
  "description",
  "created",
  "modified",
  "tags",
  "flags",
  "group",
  "variant",
  "primary",
  "payload",
  "contents",
  "image",
  "imageCredit",
  "origin",
  "provenance",
  "licence",
  "links",
  "analysis",
  "knownFrom",
  "facts",
  "reference",
  "score",
  "steps",
  "riffs",
] as const;

const isRecord = (value: unknown): value is Record<string, unknown> => typeof value === "object" && value !== null && !Array.isArray(value);
const strings = (value: unknown): string[] | undefined =>
  Array.isArray(value) ? value.filter((v): v is string => typeof v === "string") : typeof value === "string" && value !== "" ? [value] : undefined;

/** A blank patch's metadata, for a file that has none. */
export function emptyMeta(name = ""): SynpMeta {
  return { format: SYNP_FORMAT, version: SYNP_VERSION, name };
}

/**
 * `meta.json` read. Older members become this format's: `author` the one creator, a category given as a word the
 * synth's own (`categoryNative`). A member of the wrong type is dropped and said. FSVR's proof-of-concept `meta.json`
 * (`"fsvr": 2` and no `format`) is refused, as any that is not a synp patch's.
 */
export function parseMeta(text: string): { meta: SynpMeta; problems: string[] } {
  const problems: string[] = [];
  let raw: unknown;
  try {
    raw = JSON.parse(text);
  } catch (cause) {
    throw new Error(`meta.json is not JSON: ${cause instanceof Error ? cause.message : String(cause)}`);
  }
  if (!isRecord(raw)) throw new Error("meta.json is not a JSON object");
  const meta: Record<string, unknown> = { ...raw };

  if (meta.format !== SYNP_FORMAT) throw new Error(`meta.json is not a synp patch's (format ${JSON.stringify(meta.format)})`);
  if (typeof meta.version !== "number") meta.version = 0;
  if (typeof meta.version === "number" && meta.version > SYNP_VERSION) problems.push(`meta.json version ${meta.version}, newer than this reader's ${SYNP_VERSION}`);

  for (const old of ["author", "creator"]) {
    const value = meta[old];
    if (value === undefined) continue;
    if (meta.creators === undefined) meta.creators = strings(value) ?? [];
    delete meta[old];
  }
  if (typeof meta.category === "string") {
    if (meta.category !== "" && meta.categoryNative === undefined) meta.categoryNative = meta.category;
    delete meta.category;
  }

  if (typeof meta.name !== "string") {
    if (meta.name !== undefined) problems.push("name is not text");
    meta.name = "";
  }
  for (const key of ["category", "creators", "tags", "flags", "synths"] as const) {
    if (meta[key] === undefined) continue;
    const list = Array.isArray(meta[key]) ? (meta[key] as unknown[]) : undefined;
    if (!list || list.some((v) => typeof v !== "string")) {
      problems.push(`${key} is not a list of text`);
      const kept = strings(meta[key]);
      if (kept) meta[key] = kept;
      else delete meta[key];
    }
  }
  for (const key of ["uid", "kind", "synth", "plugin", "categoryNative", "description", "created", "modified", "group", "variant", "image", "licence"] as const) {
    if (meta[key] !== undefined && typeof meta[key] !== "string") {
      problems.push(`${key} is not text`);
      delete meta[key];
    }
  }
  if (meta.primary !== undefined && typeof meta.primary !== "boolean") {
    problems.push("primary is not true or false");
    delete meta.primary;
  }
  if (meta.payload !== undefined) {
    const list = Array.isArray(meta.payload) ? meta.payload : [];
    const kept = list.filter((p): p is SynpPayload => isRecord(p) && typeof p.file === "string" && typeof p.type === "string");
    if (kept.length !== list.length || !Array.isArray(meta.payload)) problems.push("payload has entries without a file and a type");
    meta.payload = kept;
  }
  if (meta.riffs !== undefined) {
    // A riff named by an id alone, an older form, cannot be played (section 4.1).
    const list = Array.isArray(meta.riffs) ? meta.riffs : [];
    const kept = list.filter((r): r is SynpRiff => isRecord(r) && typeof r.file === "string");
    if (kept.length !== list.length || !Array.isArray(meta.riffs)) problems.push("riffs has entries without a file");
    meta.riffs = kept;
  }
  if (meta.analysis !== undefined && !isRecord(meta.analysis)) {
    problems.push("analysis is not an object");
    delete meta.analysis;
  }
  return { meta: meta as SynpMeta, problems };
}

/** The patch's generated tags: the strings of `meta.analysis.tags`, anything else there passed over (section 4.1). */
export const generatedTagsOf = (meta: Pick<SynpMeta, "analysis">): string[] =>
  Array.isArray(meta.analysis?.tags) ? meta.analysis.tags.filter((t): t is string => typeof t === "string") : [];

/** `meta.json` as written: the spec's order, unknown members after, two spaces, one line feed at the end. */
export function metaJson(meta: SynpMeta): string {
  // No prototype, and own members asked for by name: a member called `constructor`, `toString` or `__proto__` is kept as
  // any other (FSVR found `key in out` dropping them, 2026-12-10).
  const out = Object.create(null) as Record<string, unknown>;
  out.format = SYNP_FORMAT;
  out.version = SYNP_VERSION;
  for (const key of META_ORDER) {
    if (key === "format" || key === "version") continue;
    if (meta[key] !== undefined) out[key] = meta[key];
  }
  for (const [key, value] of Object.entries(meta)) {
    if (!Object.prototype.hasOwnProperty.call(out, key) && value !== undefined) out[key] = value;
  }
  return `${JSON.stringify(out, null, 2)}\n`;
}

/** A tag split at its first colon: `character:Warm` is key `character`, value `Warm`; a plain word has key `""`. */
export function parseTag(tag: string): { key: string; value: string } {
  const at = tag.indexOf(":");
  if (at <= 0) return { key: "", value: tag.trim() };
  return { key: tag.slice(0, at).trim().toLowerCase(), value: tag.slice(at + 1).trim() };
}

/** A tag from its key and value, the inverse of `parseTag`. */
export const tagOf = (key: string, value: string): string => (key === "" ? value : `${key.toLowerCase()}:${value}`);

const CROCKFORD = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

/** A ULID: 48 bits of the time in milliseconds, then 80 random bits, in 26 characters of Crockford's base 32. */
export function newUid(now: number = Date.now(), random: Uint8Array = crypto.getRandomValues(new Uint8Array(10))): string {
  let time = "";
  let t = Math.max(0, Math.floor(now));
  for (let i = 0; i < 10; i += 1) {
    time = CROCKFORD[t % 32] + time;
    t = Math.floor(t / 32);
  }
  let out = "";
  let value = 0;
  let bits = 0;
  for (const byte of random.subarray(0, 10)) {
    value = (value << 8) | byte;
    bits += 8;
    while (bits >= 5) {
      bits -= 5;
      out += CROCKFORD[(value >> bits) & 31];
    }
    value &= (1 << bits) - 1;
  }
  return time + out;
}

/** Whether a string is a ULID as `newUid` makes them. */
export const isUid = (value: string): boolean => /^[0-9A-HJKMNP-TV-Z]{26}$/.test(value);
