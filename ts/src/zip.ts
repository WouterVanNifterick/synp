/**
 * Zip archives for synp (spec/format.md, sections 3.2 and 3.3): a patch, `.synp`, and a pack, `.synpack`. Browser-safe:
 * nothing here needs Node.
 *
 * Reading follows PKWARE's APPNOTE.TXT (6.3.x):
 * - 4.3.16 the end record (`PK 05 06`) is found by scanning back from the end of the file; a candidate is taken when
 *   its comment fits the file and the directory it points at ends before it, and an archive behind a stub is found from
 *   where its directory really ends;
 * - 4.3.12 the central directory is read, not the local headers, and 4.3.7 each local header only for the lengths of its
 *   own name and extra field;
 * - names are UTF-8 under flag bit 11, else IBM code page 437; `\` is a path separator; directories, `__MACOSX/` and
 *   paths with a segment starting with a dot are left out;
 * - `readZipEntries` checks each entry's size and CRC-32, holds the archive to limits before anything is inflated, and
 *   refuses rather than skips: a damaged patch is not a patch. Methods 0 and 8 only; no ZIP64, no split archives.
 *
 * Each entry's date is read (`modified`) and written as the zip keeps it, 4.4.6: a clock time with no zone, to two seconds.
 * Writing (`writeZip`) is deterministic: the entries in the order given, each dated with its `modified`, else 1980-01-01
 * 00:00, names in UTF-8 with the flag, stored unless the caller's `deflate` packs it. `deflateRaw` and `inflate` are the platform's
 * `CompressionStream` and `DecompressionStream`, in the page and in Node alike.
 */

const SIG_ZIP64_LOCATOR = 0x07064b50;
const SIG_CENTRAL = 0x02014b50;
const SIG_LOCAL = 0x04034b50;

const u16 = (b: Uint8Array, at: number): number => b[at] | (b[at + 1] << 8);
const u32 = (b: Uint8Array, at: number): number => (b[at] | (b[at + 1] << 8) | (b[at + 2] << 16) | (b[at + 3] << 24)) >>> 0;

/** IBM code page 437, bytes 0x80..0xFF (below 0x80 it is ASCII). */
const CP437_HIGH = [
  "ÇüéâäàåçêëèïîìÄÅ",
  "ÉæÆôöòûùÿÖÜ¢£¥₧ƒ",
  "áíóúñÑªº¿⌐¬½¼¡«»",
  "░▒▓│┤╡╢╖╕╣║╗╝╜╛┐",
  "└┴┬├─┼╞╟╚╔╩╦╠═╬╧",
  "╨╤╥╙╘╒╓╫╪┘┌█▄▌▐▀",
  "αßΓπΣσµτΦΘΩδ∞φε∩",
  "≡±≥≤⌠⌡÷≈°∙·√ⁿ²■ ",
].join("");

/** Bytes `from..to` as code page 437 text: ASCII below 0x80, the table above that. The disk-image names use it too. */
export function cp437(bytes: Uint8Array, from = 0, to = bytes.length): string {
  let s = "";
  for (let i = from; i < to; i++) {
    const b = bytes[i];
    s += b < 0x80 ? String.fromCharCode(b) : CP437_HIGH[b - 0x80];
  }
  return s;
}

/** Inflates a raw deflate stream or a gzip member; fails past `limit` output bytes, so a bomb costs `limit` and no more. */
export async function inflate(data: Uint8Array, format: "deflate-raw" | "gzip", limit: number): Promise<Uint8Array> {
  const stream = new DecompressionStream(format);
  const writer = stream.writable.getWriter();
  const reader = stream.readable.getReader();
  const written = writer.write(data as Uint8Array<ArrayBuffer>).then(() => writer.close());
  written.catch(() => undefined);
  const chunks: Uint8Array[] = [];
  let total = 0;
  try {
    for (;;) {
      const { done, value } = (await reader.read()) as { done: boolean; value?: Uint8Array };
      if (done) break;
      total += value!.length;
      if (total > limit) throw new Error(`inflates to more than ${limit} bytes`);
      chunks.push(value!);
    }
  } catch (cause) {
    reader.cancel().catch(() => undefined);
    throw cause;
  }
  // A copy of exactly the right size: the chunks may be views into a shared pool.
  const out = new Uint8Array(total);
  let at = 0;
  for (const chunk of chunks) {
    out.set(chunk, at);
    at += chunk.length;
  }
  return out;
}

export interface Eocd {
  /** Where the record starts. */
  at: number;
  entries: number;
  directorySize: number;
  directoryOffset: number;
  /** A ZIP64 locator in front and a saturated field: the real values are in the ZIP64 record. */
  zip64: boolean;
  /** Disk numbers other than 0: a split archive. */
  split: boolean;
}

/** The end record, found from the end of the file (4.3.16); undefined when there is none that fits. */
export function findEocd(b: Uint8Array): Eocd | undefined {
  if (b.length < 22) return undefined;
  const lowest = Math.max(0, b.length - 22 - 0xffff);
  for (let at = b.length - 22; at >= lowest; at--) {
    if (b[at] !== 0x50 || b[at + 1] !== 0x4b || b[at + 2] !== 5 || b[at + 3] !== 6) continue;
    if (at + 22 + u16(b, at + 20) > b.length) continue;
    const entries = u16(b, at + 10);
    const directorySize = u32(b, at + 12);
    const directoryOffset = u32(b, at + 16);
    const saturated = entries === 0xffff || directorySize === 0xffffffff || directoryOffset === 0xffffffff;
    const zip64 = saturated && at >= 20 && u32(b, at - 20) === SIG_ZIP64_LOCATOR;
    if (!zip64 && directoryOffset + directorySize > at) continue;
    return { at, entries, directorySize, directoryOffset, zip64, split: u16(b, at + 4) !== 0 || u16(b, at + 6) !== 0 };
  }
  return undefined;
}

export const looksLikeZip = (b: Uint8Array): boolean => (b.length >= 4 && u32(b, 0) === SIG_LOCAL) || findEocd(b) !== undefined;

/** An entry as the central directory lists it. */
export interface ZipDirectoryEntry {
  /** Normalised: `/` separators, no leading slash, no empty or `.` segments. */
  path: string;
  flags: number;
  method: number;
  compressed: number;
  size: number;
  /** The CRC-32 the directory records of the unpacked bytes. */
  crc: number;
  /** Offset of the local header in the file (after the stub shift). */
  offset: number;
  /** Its date and time, as `zipTime` gives them: `yyyy-mm-ddThh:mm:ss`. */
  modified: string;
}

/** The entries worth opening, in directory order. Throws when the directory is not where the EOCD says. */
export function readDirectory(b: Uint8Array, eocd: Eocd): ZipDirectoryEntry[] {
  if (eocd.entries === 0) return [];
  let start = eocd.directoryOffset;
  if (u32(b, start) !== SIG_CENTRAL) {
    // A stub in front of the archive: the directory ends where the EOCD begins.
    start = eocd.at - eocd.directorySize;
    if (start < 0 || u32(b, start) !== SIG_CENTRAL) throw new Error("the central directory is not where the end record says");
  }
  const shift = start - eocd.directoryOffset;
  const end = Math.min(start + eocd.directorySize, eocd.at);
  const damaged = (n: number): Error => new Error(`the central directory is damaged at entry ${n + 1} of ${eocd.entries}`);
  const entries: ZipDirectoryEntry[] = [];
  let at = start;
  for (let n = 0; n < eocd.entries; n++) {
    const head = at;
    if (head + 46 > end || u32(b, head) !== SIG_CENTRAL) throw damaged(n);
    const flags = u16(b, head + 8);
    const nameLength = u16(b, head + 28);
    at = head + 46 + nameLength + u16(b, head + 30) + u16(b, head + 32);
    if (at > end) throw damaged(n);
    const raw = flags & 0x800 ? new TextDecoder().decode(b.subarray(head + 46, head + 46 + nameLength)) : cp437(b, head + 46, head + 46 + nameLength);
    const slashed = raw.replace(/\\/g, "/");
    if (slashed.endsWith("/")) continue;
    const segments = slashed.split("/").filter((s) => s !== "" && s !== ".");
    if (segments.length === 0 || segments.some((s) => s === "__MACOSX" || s.startsWith("."))) continue;
    entries.push({
      path: segments.join("/"),
      flags,
      method: u16(b, head + 10),
      compressed: u32(b, head + 20),
      size: u32(b, head + 24),
      crc: u32(b, head + 16),
      offset: u32(b, head + 42) + shift,
      modified: zipTimeOf(u16(b, head + 14), u16(b, head + 12)),
    });
  }
  return entries;
}

/** The bytes of an entry as stored in the archive, found through its local header (4.3.7). */
export function storedBytes(b: Uint8Array, entry: ZipDirectoryEntry): Uint8Array {
  const at = entry.offset;
  if (at + 30 > b.length || u32(b, at) !== SIG_LOCAL) throw new Error("no local header where the directory says");
  const start = at + 30 + u16(b, at + 26) + u16(b, at + 28);
  const end = start + entry.compressed;
  if (end > b.length) throw new Error("the data runs past the end of the file");
  return b.subarray(start, end);
}


/** What is wrong with an archive, in words for the person who chose it. */
export class ZipError extends Error {}

const CRC = Uint32Array.from({ length: 256 }, (_, n) => {
  let c = n;
  for (let k = 0; k < 8; k += 1) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
  return c >>> 0;
});

/** The CRC-32 a zip archive keeps of each entry. */
export function crc32(bytes: Uint8Array): number {
  let c = 0xffffffff;
  for (const byte of bytes) c = CRC[(c ^ byte) & 0xff] ^ (c >>> 8);
  return (c ^ 0xffffffff) >>> 0;
}

export interface ZipFileEntry {
  /** The entry's path, `/` between folders. */
  name: string;
  data: Uint8Array;
  /**
   * When it was written, `yyyy-mm-ddThh:mm:ss`, as the clock where it was written showed it (a zip holds no zone). A
   * read entry has it; one written without it is dated 1980-01-01 00:00.
   */
  modified?: string;
}

const two = (n: number): string => String(n).padStart(2, "0");

/** The zip's zero: 1980-01-01 00:00, the first time a zip can hold. */
export const ZIP_TIME_ZERO = "1980-01-01T00:00:00";

/** A DOS date and time (APPNOTE 4.4.6) as `yyyy-mm-ddThh:mm:ss`, the fields as they are. */
export function zipTimeOf(date: number, time: number): string {
  return `${1980 + (date >> 9)}-${two((date >> 5) & 15)}-${two(date & 31)}T${two(time >> 11)}:${two((time >> 5) & 63)}:${two((time & 31) * 2)}`;
}

/** The time `when` (else now) on this machine's clock, as `yyyy-mm-ddThh:mm:ss`: the time a writer dates its entries. */
export function zipTime(when: Date = new Date()): string {
  return `${when.getFullYear()}-${two(when.getMonth() + 1)}-${two(when.getDate())}T${two(when.getHours())}:${two(when.getMinutes())}:${two(when.getSeconds())}`;
}

/**
 * `yyyy-mm-ddThh:mm:ss` as a DOS date (high 16 bits) and time (low 16): seconds rounded down to even. A time a zip cannot
 * hold, before 1980 or after 2107, or not in that form, is the zip's zero.
 */
export function dosTime(modified: string | undefined): number {
  const m = /^(\d{4})-(\d{2})-(\d{2})T(\d{2}):(\d{2}):(\d{2})$/.exec(modified ?? "");
  if (!m) return ZERO_DOS;
  const [year, month, day, hour, minute, second] = m.slice(1).map(Number);
  if (year < 1980 || year > 2107 || month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 59) return ZERO_DOS;
  return ((((year - 1980) << 9) | (month << 5) | day) * 0x10000 + ((hour << 11) | (minute << 5) | (second >> 1))) >>> 0;
}

/** 1980-01-01 00:00 as a DOS date and time. */
const ZERO_DOS = ((0 << 9) | (1 << 5) | 1) * 0x10000;

export interface ZipLimits {
  /** Entries at most, folders not counted. */
  files: number;
  /** Bytes at most, all entries unpacked. */
  bytes: number;
}

/** The paths an archive lists, without unpacking anything; undefined when the bytes are no zip archive. */
export function zipEntryNames(bytes: Uint8Array): string[] | undefined {
  const eocd = findEocd(bytes);
  if (!eocd || eocd.zip64 || eocd.split) return undefined;
  try {
    return readDirectory(bytes, eocd).map((entry) => entry.path);
  } catch {
    return undefined;
  }
}

/** The files of a zip archive, in the order its directory lists them, each checked against its size and CRC-32. */
export async function readZipEntries(bytes: Uint8Array, limits: ZipLimits): Promise<ZipFileEntry[]> {
  const eocd = findEocd(bytes);
  if (!eocd) throw new ZipError("not a zip archive, or one cut short");
  if (eocd.zip64) throw new ZipError("a ZIP64 archive, which this format never needs");
  if (eocd.split) throw new ZipError("a split archive, which this format never is");
  let directory;
  try {
    directory = readDirectory(bytes, eocd);
  } catch (cause) {
    throw new ZipError(cause instanceof Error ? cause.message : String(cause));
  }
  if (directory.length > limits.files) throw new ZipError(`more than ${limits.files.toLocaleString("en")} files`);
  const total = directory.reduce((sum, entry) => sum + entry.size, 0);
  if (total > limits.bytes) throw new ZipError(`more than ${Math.round(limits.bytes / 2 ** 20)} MB unpacked`);
  const out: ZipFileEntry[] = [];
  for (const entry of directory) {
    if (entry.flags & 1) throw new ZipError(`${entry.path}: encrypted`);
    if (entry.method !== 0 && entry.method !== 8) throw new ZipError(`${entry.path}: packed by method ${entry.method}, which this reader does not know`);
    let data: Uint8Array;
    try {
      const stored = storedBytes(bytes, entry);
      if (entry.method === 0) data = stored.slice();
      else if (entry.size === 0) data = new Uint8Array(0);
      else data = await inflate(stored, "deflate-raw", entry.size);
    } catch (cause) {
      throw new ZipError(`${entry.path}: damaged (${cause instanceof Error ? cause.message : String(cause)})`);
    }
    if (data.length !== entry.size) throw new ZipError(`${entry.path}: damaged (${data.length} bytes where the directory says ${entry.size})`);
    if (crc32(data) !== entry.crc) throw new ZipError(`${entry.path}: damaged (its checksum does not match)`);
    out.push({ name: entry.path, data, modified: entry.modified });
  }
  return out;
}

const UTF8_FLAG = 0x0800;

/**
 * A zip archive of the entries, in the order given, each dated with its `modified` (else 1980-01-01 00:00). `deflate` may
 * pack an entry (raw deflate, as `node:zlib`'s `deflateRawSync` gives it); an entry it returns nothing for is stored.
 */
export function writeZip(entries: readonly ZipFileEntry[], deflate?: (entry: ZipFileEntry) => Uint8Array | undefined): Uint8Array {
  if (entries.length > 0xffff) throw new ZipError("more than 65,535 entries, which needs ZIP64");
  const encoder = new TextEncoder();
  const parts: Uint8Array[] = [];
  const central: Uint8Array[] = [];
  let offset = 0;
  for (const entry of entries) {
    const name = encoder.encode(entry.name);
    const packed = deflate?.(entry);
    const body = packed ?? entry.data;
    const method = packed ? 8 : 0;
    const crc = crc32(entry.data);
    const dos = dosTime(entry.modified);

    const local = new Uint8Array(30);
    const l = new DataView(local.buffer);
    l.setUint32(0, 0x04034b50, true);
    l.setUint16(4, 20, true);
    l.setUint16(6, UTF8_FLAG, true);
    l.setUint16(8, method, true);
    l.setUint16(10, dos & 0xffff, true);
    l.setUint16(12, dos >>> 16, true);
    l.setUint32(14, crc, true);
    l.setUint32(18, body.length, true);
    l.setUint32(22, entry.data.length, true);
    l.setUint16(26, name.length, true);
    parts.push(local, name, body);

    const record = new Uint8Array(46);
    const r = new DataView(record.buffer);
    r.setUint32(0, 0x02014b50, true);
    r.setUint16(4, 20, true);
    r.setUint16(6, 20, true);
    r.setUint16(8, UTF8_FLAG, true);
    r.setUint16(10, method, true);
    r.setUint16(12, dos & 0xffff, true);
    r.setUint16(14, dos >>> 16, true);
    r.setUint32(16, crc, true);
    r.setUint32(20, body.length, true);
    r.setUint32(24, entry.data.length, true);
    r.setUint16(28, name.length, true);
    r.setUint32(42, offset, true);
    central.push(record, name);
    offset += local.length + name.length + body.length;
  }
  const directorySize = central.reduce((sum, part) => sum + part.length, 0);
  const end = new Uint8Array(22);
  const e = new DataView(end.buffer);
  e.setUint32(0, 0x06054b50, true);
  e.setUint16(8, entries.length, true);
  e.setUint16(10, entries.length, true);
  e.setUint32(12, directorySize, true);
  e.setUint32(16, offset, true);

  const out = new Uint8Array(offset + directorySize + end.length);
  let at = 0;
  for (const part of [...parts, ...central, end]) {
    out.set(part, at);
    at += part.length;
  }
  return out;
}

/** Raw deflate (RFC 1951), as a zip packs an entry by method 8. Browser-safe: `CompressionStream`, in Node too. */
export async function deflateRaw(data: Uint8Array): Promise<Uint8Array> {
  const stream = new Blob([data as Uint8Array<ArrayBuffer>]).stream().pipeThrough(new CompressionStream("deflate-raw"));
  return new Uint8Array(await new Response(stream).arrayBuffer());
}
