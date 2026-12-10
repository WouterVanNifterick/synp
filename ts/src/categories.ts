/**
 * The shared categories of a patch (spec/format.md, section 6): MIDI 2.0's suggested program categories
 * (M2-107-UM, ProgramList, Appendix A), and how the FS1R's categories and the Montage's main categories map onto them.
 * A patch keeps its synth's own category beside these, in `categoryNative`.
 *
 * The FS1R's codes are the LCD's; the Montage's main categories are its own. FS1x's editor keeps the same lists for its
 * picker.
 */

/** MIDI 2.0's suggested program categories, in the specification's order. */
export const SYNP_CATEGORIES = [
  "Piano",
  "Keys",
  "Organ",
  "Guitar",
  "Bass",
  "Drums",
  "Percussion",
  "Vocal",
  "Strings",
  "Brass",
  "Winds",
  "Ensemble",
  "SynBass",
  "SynLead",
  "SynComp",
  "SynPad",
  "MFX",
  "SFX",
  "Other",
] as const;

export type SynpCategory = (typeof SYNP_CATEGORIES)[number];

export const isSynpCategory = (value: unknown): value is SynpCategory => typeof value === "string" && (SYNP_CATEGORIES as readonly string[]).includes(value);

/** The FS1R's category codes (`Catgry` 1..22) onto the shared categories. */
export const FS1R_CATEGORY_TO_SYNP: Readonly<Record<string, SynpCategory>> = {
  Pf: "Piano",
  Cp: "Percussion",
  Or: "Organ",
  Gt: "Guitar",
  Ba: "Bass",
  St: "Strings",
  En: "Ensemble",
  Br: "Brass",
  Rd: "Winds",
  Pi: "Winds",
  Ld: "SynLead",
  Pd: "SynPad",
  Fx: "MFX",
  Et: "Other",
  Pc: "Drums",
  Se: "SFX",
  Dr: "Drums",
  Sc: "SynComp",
  Vo: "Vocal",
  Co: "Ensemble",
  Wv: "Other",
  Sq: "Other",
};

/** The Montage's main categories (Part Main Category 1..16) onto the shared categories. */
export const MONTAGE_CATEGORY_TO_SYNP: Readonly<Record<string, SynpCategory>> = {
  Piano: "Piano",
  Keyboard: "Keys",
  Organ: "Organ",
  Guitar: "Guitar",
  Bass: "Bass",
  Strings: "Strings",
  Brass: "Brass",
  Woodwind: "Winds",
  "Syn Lead": "SynLead",
  "Pad/Choir": "SynPad",
  "Syn Comp": "SynComp",
  "Chromatic Perc": "Percussion",
  "Drum/Perc": "Drums",
  "Sound FX": "SFX",
  "Musical FX": "MFX",
  Ethnic: "Other",
};

/**
 * The shared category of a synth's own: an FS1R code (`Pd`), a Montage main category (`Pad/Choir`, or `Main/Sub`, the
 * main before its last slash), or a shared category already. Undefined for what maps onto none.
 */
export function synpCategoryOf(native: string | undefined): SynpCategory | undefined {
  if (!native) return undefined;
  if (isSynpCategory(native)) return native;
  const fs1r = FS1R_CATEGORY_TO_SYNP[native];
  if (fs1r) return fs1r;
  const montage = MONTAGE_CATEGORY_TO_SYNP[native];
  if (montage) return montage;
  // `Pad/Choir/Warm Pad`: the main category is the longest known prefix before a slash.
  for (let slash = native.lastIndexOf("/"); slash > 0; slash = native.lastIndexOf("/", slash - 1)) {
    const main = MONTAGE_CATEGORY_TO_SYNP[native.slice(0, slash)];
    if (main) return main;
  }
  return undefined;
}
