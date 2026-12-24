/** The numbers MIDI selects banks and patches by, which their names start with (spec/format.md, section 7.5). */

/** A bank's number, from the name of its folder or file without the extension: 0 for `Internal`, null for none. */
export function bankNumber(name: string): number | null {
  if (name === 'Internal') return 0;
  const number = Number(/^\d{1,3}(?= |$)/.exec(name)?.[0] ?? 0);
  return number >= 1 && number <= 127 ? number : null;
}

/** The program number a `.synp`'s file name gives, from 1; null for none. */
export function programNumber(path: string): number | null {
  const name = path.slice(path.lastIndexOf('/') + 1);
  return Number(/^(\d{3})(?: |\.synp$)/i.exec(name)?.[1] ?? 0) || null;
}

/** The program numbers of a bank's `.synp` patches: those of their names or, when none has one, their places among their kind. */
export function programNumbers(patches: readonly { path: string; kind: string }[]): (number | null)[] {
  const named = patches.map(({ path }) => programNumber(path));
  if (named.some((number) => number !== null)) return named;
  const counts = new Map<string, number>();
  return patches.map(({ kind }) => {
    const place = (counts.get(kind) ?? 0) + 1;
    counts.set(kind, place);
    return place;
  });
}
