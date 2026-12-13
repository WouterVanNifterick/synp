/**
 * A patch's riff (spec/format.md, section 3.6): a Standard MIDI File, read as the channel messages a player sends, each
 * timed in µs from the start. The C++ `synp::readRiff` reads it the same way; `conformance/riff/` holds both to it.
 */

import type { SynpMeta } from './meta';

/** One channel message: its time in µs from the riff's start, then its status and data bytes. */
export type RiffEvent = [us: number, ...bytes: number[]];

export interface RiffPlay {
  /** µs: the latest end of a track. */
  length: number;
  /** By tick, then track, then place in the track. */
  events: RiffEvent[];
}

/** Past this, N (format.md 3.6, step 3) is refused. */
const MOST_N = 2 ** 53;
/** µs a quarter note before the first tempo event. */
const TEMPO = 500_000;

interface Placed {
  tick: number;
  track: number;
  place: number;
}
const before = (a: Placed, b: Placed): number => a.tick - b.tick || a.track - b.track || a.place - b.place;

/** ⌊n / d⌋ for integers up to 2^53, exact where a division of doubles may round up to the next whole number. */
function floorDiv(n: number, d: number): number {
  let q = Math.floor(n / d);
  if (q * d > n) q -= 1;
  else if ((q + 1) * d <= n) q += 1;
  return q;
}

/** A MIDI file of format 0 or 1 as format.md 3.6 reads it; throws, saying why, for a file that is not one. */
export function readRiff(smf: Uint8Array): RiffPlay {
  const be = (at: number, n: number): number => {
    let v = 0;
    for (let i = 0; i < n; i++) v = v * 256 + smf[at + i]!;
    return v;
  };
  const tag = (at: number, name: string): boolean => [...name].every((c, i) => smf[at + i] === c.charCodeAt(0));
  if (smf.length < 14 || !tag(0, 'MThd')) throw new Error('not a MIDI file: it does not start with MThd');
  const headerLength = be(4, 4);
  if (headerLength < 6 || headerLength > smf.length - 8) throw new Error('not a MIDI file: its header is cut off');
  const format = be(8, 2), tracks = be(10, 2), ppq = be(12, 2);
  if (format > 1) throw new Error(`a MIDI file of format ${format} is no riff`);
  if (ppq & 0x8000) throw new Error("a division in SMPTE frames is no riff's");
  if (ppq === 0) throw new Error('not a MIDI file: a division of 0 ticks');

  const tempi: (Placed & { us: number })[] = [];
  const messages: (Placed & { bytes: number[] })[] = [];
  let endTick = 0;
  let at = 8 + headerLength;
  for (let t = 0; t < tracks; ) {
    const which = `track ${t + 1}`;
    if (smf.length - at < 8) throw new Error(`the file ends before ${which}`);
    const length = be(at + 4, 4);
    const isTrack = tag(at, 'MTrk');
    if (smf.length - at - 8 < length) throw new Error(isTrack ? `${which} is cut off` : `a chunk before ${which} is cut off`);
    if (!isTrack) {
      at += 8 + length;
      continue;
    }
    const end = at + 8 + length;
    let p = at + 8;
    const cut = (): never => {
      throw new Error(`${which} is cut off`);
    };
    const byte = (): number => (p < end ? smf[p++]! : cut());
    const number = (): number => {
      let v = 0;
      for (let i = 0; i < 4; i++) {
        const c = byte();
        v = v * 128 + (c & 0x7f);
        if (!(c & 0x80)) return v;
      }
      return cut();
    };
    let tick = 0;
    let running = 0;
    let place = 0;
    while (p < end) {
      tick += number();
      let status = byte();
      if (status === 0xff) {
        const type = byte();
        const n = number();
        if (end - p < n) cut();
        if (type === 0x51 && n === 3) {
          const us = be(p, 3);
          if (us === 0) throw new Error(`not a MIDI file: a tempo of 0 in ${which}`);
          tempi.push({ tick, track: t, place: place++, us });
        }
        p += n;
        running = 0;
        if (type === 0x2f) break;
        continue;
      }
      if (status === 0xf0 || status === 0xf7) {
        const n = number();
        if (end - p < n) cut();
        p += n;
        running = 0;
        continue;
      }
      if (status >= 0xf0) throw new Error(`not a MIDI file: status byte ${status} in ${which}`);
      let first: number;
      if (status < 0x80) {
        if (!running) throw new Error(`not a MIDI file: a data byte with no status in ${which}`);
        first = status;
        status = running;
      } else {
        running = status;
        first = byte();
      }
      const kind = status & 0xf0;
      const bytes = kind === 0xc0 || kind === 0xd0 ? [status, first] : [status, first, byte()];
      if (bytes.slice(1).some((b) => b >= 0x80)) throw new Error(`not a MIDI file: a data byte of 80 or above in ${which}`);
      const placed = place++;
      // Nothing that changes the patch: a program change, a bank select (controllers 0 and 32).
      if (kind === 0xc0 || (kind === 0xb0 && (first === 0 || first === 32))) continue;
      messages.push({ tick, track: t, place: placed, bytes });
    }
    endTick = Math.max(endTick, tick);
    at += 8 + length;
    t++;
  }

  // The tempo map: from each tempo event's tick, N so far and the tempo that holds.
  tempi.sort(before);
  const map = [{ tick: 0, n: 0, us: TEMPO }];
  for (const e of tempi) {
    const last = map[map.length - 1]!;
    const ticks = e.tick - last.tick;
    if (ticks > floorDiv(MOST_N - last.n, last.us)) throw new Error('too long a riff');
    map.push({ tick: e.tick, n: last.n + ticks * last.us, us: e.us });
  }
  const timeOf = (tick: number): number => {
    let s = map[0]!;
    for (const x of map) if (x.tick <= tick) s = x;
    const ticks = tick - s.tick;
    if (ticks > floorDiv(MOST_N - s.n, s.us)) throw new Error('too long a riff');
    return floorDiv(s.n + ticks * s.us, ppq);
  };

  messages.sort(before);
  return { length: timeOf(endTick), events: messages.map((m) => [timeOf(m.tick), ...m.bytes] as RiffEvent) };
}

/** A riff as `get` answers it (library.md 7): its events, or why it cannot be played. */
export interface RiffAnswer {
  name?: unknown;
  file: string;
  from?: unknown;
  length?: number;
  events?: RiffEvent[];
  error?: { code: 'bad-riff'; message: string };
}

/** The riffs a patch's `meta.riffs` lists, in its order, read from its entries. */
export function riffAnswers(meta: Pick<SynpMeta, 'riffs'>, entries: ReadonlyMap<string, Uint8Array>): RiffAnswer[] {
  if (!Array.isArray(meta.riffs)) return [];
  return meta.riffs.flatMap((given): RiffAnswer[] => {
    if (typeof given !== 'object' || given === null || typeof given.file !== 'string') return [];
    const one: RiffAnswer = { ...(given.name !== undefined ? { name: given.name } : {}), file: given.file, ...(given.from !== undefined ? { from: given.from } : {}) };
    const data = entries.get(given.file);
    if (!data) return [{ ...one, error: { code: 'bad-riff', message: `the patch holds no ${given.file}` } }];
    try {
      return [{ ...one, ...readRiff(data) }];
    } catch (e) {
      return [{ ...one, error: { code: 'bad-riff', message: (e as Error).message } }];
    }
  });
}
