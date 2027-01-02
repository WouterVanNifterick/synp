# synp format, revision 2

This document defines how synth patches, packs of patches and their metadata are stored:

- the patch file `.synp`;
- its `meta.json`;
- tags, categories and keys;
- the pack (`pack.json`, `items.json`, `index.json`, `.synpack`);
- the user's own state.

The catalog that lists them is in [catalog.md](catalog.md).

"MUST", "SHOULD" and "MAY" are used as in RFC 2119. An implementation conforms when it passes the vectors in
[`conformance/`](../conformance/README.md).

## 1. The model

```
library ── pack ── section (a folder) ── patch (.synp, or a raw file) ── entry (a voice in a performance or a bank)
                                            └─ group: the variants of one sound, one of them primary
```

- **Library.** Every pack an app can see.
- **Pack.** A folder with a manifest (`pack.json`), or that folder zipped as a `.synpack`. It is CLAP's *soundpack*.
  Its folders are **sections**.
- **Patch.** One thing to load. Either a `.synp`, or a **raw file** in a format the app already reads (`.syx`, a
  synth's own format). Raw files are never rewritten; metadata for them comes from the pack's `items.json` (section 7.3).
- **Entry.** What a patch holds that can be loaded alone: the voices and the sequence of a performance, the 32 voices
  of a bank. Each is listed as an item of its own, so "every voice in every pack" is one query. Its place in the file,
  from 0, is CLAP's `load_key`.
- **Group.** The variants of one sound inside one pack. One of them is **primary**: choosing the group loads it, and it
  carries what the variants share (facts, image, description).

## 2. Keys

Every item has a key. Everything a user keeps about an item (a star, a rating, their tags) hangs on its key.

| Key | Names | Lasts |
| --- | --- | --- |
| `u:<uid>` | a `.synp` | through renames, moves and edits: the uid is written into `meta.json` once |
| `u:<uid>/<n>` | the n-th entry a `.synp` holds (`meta.contents`, from 0) | as long as the patch's contents keep their order |
| `h:<hash>` | an entry of a raw file, or a raw file no reader lists the entries of: the first 16 lower-case hex digits of the SHA-256 of its bytes | as long as its bytes |
| `pack:<id>:<path>`, `pack:<id>:<path>#<n>` | a patch of a pack that has no uids yet, by its path in the pack, and its n-th entry. In a library of several sources, `<id>` is the pack's slug ([library.md](library.md), section 4) | as long as its path |

- **uid.** A ULID: 26 characters of Crockford's base 32 (`0-9`, `A-Z` without `I`, `L`, `O`, `U`).
  - The first 10 characters are the time in milliseconds since 1970, most significant first.
  - The other 16 are 80 random bits, taken 5 at a time from the first byte on.
- **`h:` keys.** One is shared by every copy of the same bytes, so a star on a voice stars it in every bank that holds
  it. Which bytes an entry hashes is the synth's own rule. For a DX7 voice inside a 32-voice bank, it is the voice as a
  single-voice dump.
- **App keys.** An app MAY have keys of its own for the files of its own library (`<kind>:<id>`, `<kind>:<id>#<n>`).

## 3. The patch file, `.synp`

A `.synp` is a zip, or a folder named `<name>.synp` that holds the same entries ("exploded"). A folder whose name ends
in `.synp` and that holds `meta.json` or `patch.syx` is a patch, never a section of a pack, on disk and
inside a `.synpack` alike. A reader takes an exploded patch as it takes the zip.

| Entry | |
| --- | --- |
| `meta.json` | required, except in an older file (section 3.4): what the payload cannot say (section 4) |
| `patch.syx` | the SysEx that loads the patch on the instrument, in the order it is sent. An FS1R performance is the performance, then the voice of each part addressed to its part, then the sequence. A DX7 voice is its ACED, then its VCED |
| `data/*.syx` | the same SysEx split by what each file holds (section 3.1), in place of `patch.syx` |
| `fs1x.json` | the FS1x editor's document, for what SysEx cannot hold |
| another payload | another plug-in's state in that plug-in's own format (`state.vstpreset`, `state.clap-preset`, `state.fxp`) |
| `riff.mid`, `riffs/*.mid` | a riff: the phrase the patch is heard by, a MIDI file (section 3.6) |
| `preview.ogg` | a clip of the patch played (Opus); generated |
| `preview.png` | the clip's spectrum strip; generated |
| `image.jpg`, `image.png`, `image.webp` | a picture |
| `thumb.webp` | the picture, at most 256 pixels on its longer side; generated |

### 3.1 What loads

`meta.payload` lists the payloads; each has a `type`. The payloads of one type are one load, sent in the order listed.
A reader takes the first type it can load, in the order the types first appear, and ignores the rest; a writer lists
the richest first. So the FS1x editor loads `fs1x.json` where FSVR sends the SysEx of the same patch.

A patch holds its SysEx as `patch.syx` or as `data/*.syx`, never both. A reader that finds both ignores every
`data/*.syx`, listed or not.

Without `payload`, or when none of the files it lists is in the patch, the loads are, in this order:

1. type `fs1x`: `fs1x.json`;
2. type `sysex`: `patch.syx`, or else every `data/*.syx` in name order.

A writer MUST write `payload`.

**Split SysEx.** A writer of a patch that holds more than one thing (a performance and the voices of its parts, a voice
and its sequence) SHOULD write the SysEx as `data/*.syx`, one file for each thing, so that a person or a tool sees what
the patch holds without parsing it:

| File | Holds |
| --- | --- |
| `data/system.syx` | system settings |
| `data/tuning.syx` | a microtuning |
| `data/performance.syx` | the performance (a multi, a combination) |
| `data/voice.syx` | the voice of a patch of one voice |
| `data/voice-<n>.syx` | the voice of part `n`, from 1 |
| `data/fseq.syx` | a formant sequence, or another sequence the synth keeps with the patch |

A file holds every message of its thing, in the order they are sent: a DX7 voice its ACED, then its VCED. A thing the
table does not name gets a file named for it. Each payload's `holds` names what its file holds. A patch of one thing MAY
keep it as `patch.syx`.

**What a load changes.** A load replaces what the patch holds and leaves the rest of the instrument as it was:

- a performance: itself, the voices of its parts and its sequence;
- a voice: the part the user chose, and with a sequence of its own also the sequence, which then plays that part;
- a sequence: only the sequence.

**System settings** are the user's, not the sound's. A patch MAY hold them, in a payload of their own (`holds` is
`["system"]`, or without `holds` the file `data/system.syx`). A load leaves them out unless the user asks for them.

**A performance is whole.** A writer MUST save a performance with every voice its parts play and the sequence it plays,
the synth's factory ones too, so that it sounds the same wherever it is loaded.

### 3.2 How it is written

- **Compressed.** Entries SHOULD be deflated (method 8). A writer stores (method 0):
  - media (`.ogg`, `.jpg`, `.jpeg`, `.png`, `.webp`), which deflate does not make smaller;
  - an entry whose deflated form is not smaller than it.

  A writer MAY store every entry. Stored, the same patch written at the same time gives the same bytes in every
  implementation.
- **Dated when written.** A writer dates every entry of a patch with the time it writes it, to the second, as the
  clock where it runs shows it: a zip keeps a date and a time of day with no zone (APPNOTE 4.4.6), its seconds rounded
  down to even. Since a writer does not rewrite a patch whose content would not change (**Stable**, below), the date
  is when the patch last changed. A reader reads the date back. A time a zip cannot hold, before 1980 or after 2107,
  is written as 1980-01-01 00:00, the zip's zero.
- **Name order.** Entries go in name order, sorted by UTF-16 code unit, with `meta.json` among them.
- **UTF-8 names.** Names are UTF-8, with the zip's UTF-8 flag (bit 11).
- **Kept.** What a writer does not know is written back as it was: other entries, and the members of `meta.json` it has
  no name for.
- **Stable.** A writer MUST NOT rewrite a patch whose content (3.5) would not change. So saving twice changes nothing on
  disk, whichever implementation saves, though two deflaters may pack the same content differently.

A writer is deterministic: the same entries written at the same time always give it the same bytes. The exact layout of
each record is pinned by the vectors in `conformance/zip/`; the vectors in `conformance/synp/` are rewritten at the
time their `writtenAt` gives.

### 3.3 Limits

A reader MUST refuse rather than skip:

| Refused | |
| --- | --- |
| Size | more than 4,096 entries, or more than 64 MiB unpacked |
| Archive kind | encrypted entries, ZIP64, split archives |
| Unknown method | any method but 0 (stored) and 8 (deflate) |
| Damage | an entry whose length or CRC-32 does not match its directory record |

A damaged patch is not a patch.

### 3.4 Older files

A reader SHOULD also take these as `.synp` version 0:

- **FSVR's `.fsvr` preset:** XML, `<fsvr version="1" type="…"><name/><category/><sysex encoding="base64"/></fsvr>`.
- **A zip with `patch.syx` and no `meta.json`:** a version 0 patch with an empty name.

FSVR's proof of concept also wrote `.fsvr` as a zip of `meta.json`, with `"fsvr": 2` and no `format`, and
`patch.syx`. It never left its branch, and its files became `.synp`. A reader refuses one, as it refuses any `meta.json`
that is not a synp patch's (section 4.1).

### 3.5 Content

A patch's content is its entries' names and unpacked bytes, `meta.json` among them. Its hash is the SHA-256, in
lower-case hex, of one line for each entry, in name order (3.2):

```
<SHA-256 of the entry's unpacked bytes, in lower-case hex> <entry name>\n
```

Two patches with the same hash hold the same, however either is packed. A writer compares hashes to tell whether a save
changes anything (3.2); `index.json` keeps each patch's (7.4).

### 3.6 Riffs

A riff is a phrase of MIDI that the patch is heard by: what a browser plays when the user asks to hear the patch. It is
a Standard MIDI File in the patch, listed in `meta.riffs` (section 4). The first listed is the one an app plays.

- **Made for this patch.** Its channel messages play the patch as it loads: each on the channel that the part meant to
  hear it receives on, with the synth's basic channel taken as channel 1. A player sends them as they are.
- **Nothing that changes the patch.** A riff holds notes, controllers, pitch bend and aftertouch. It holds no program
  change, bank select, SysEx, or anything else that would change the patch or the synth. A reader leaves out program
  changes and bank selects (controllers 0 and 32) where a riff holds them.
- **Once.** A player plays a riff once, from its start to its end. When it stops, early or at the end, it lets go of
  every note still held and of the sustain pedal.
- **The file.** Format 0 or 1, its division in ticks per quarter note. A file of format 2, or whose division is in
  SMPTE frames, is refused.

**Reading.** A reader gives a riff as its channel messages, each with its time in µs, and as its length (library.md's
`get` answers both; `conformance/riff/` gives the exact answers):

1. **Tracks.** The `MTrk` chunks are read in turn, as many as the header says; a chunk of any other type is passed
   over. A file that ends before its last track does is refused, and so is one that is not a MIDI file: no `MThd`, a
   data byte of `80` or above, a status byte that cannot start an event in a track (`F1` to `F6`, `F8` to `FE`), a tempo of 0.
2. **Events.** Running status is read. SysEx (`F0`, `F7`) and meta events are left out, and end running status. A
   tempo (meta `51`) goes into the tempo map. End of Track (meta `2F`) ends its track; a track without one ends at its
   last event.
3. **Time.** The time of tick *t*, in µs, is ⌊N / ppq⌋, where N is the sum, over the stretches of the tempo map
   before *t*, of each stretch's ticks times its µs a quarter note. The tempo is 500,000 µs a quarter note until the
   first tempo event. A tempo event, in any track, holds from its tick; of several at one tick, the last in track
   order, then in its track's order, holds. N is an integer; a riff whose N would pass 2^53 is refused.
4. **Order.** The channel messages of every track are merged by tick, then by track, then by their place in the
   track. A note-on of velocity 0 stays as it is.
5. **Length.** The time of the latest end of a track.

## 4. `meta.json`

One JSON object. It is written with its members in the order of this table, unknown members after them in the order
they were read, indented by two spaces, with one line feed at the end.

All JSON in this format is read as JavaScript's `JSON.parse` reads it and written as its `JSON.stringify` writes it
(`conformance/json/`):

- **Strings and numbers.** Escapes and number forms are JavaScript's.
- **A repeated member.** It keeps its first place and its last value.
- **Member order.** The members of every object are written in JavaScript's order. Members whose names are array
  indices (digits without a leading zero, below 2^32 − 1) come first, in ascending order, and then the others in the
  order they were read. This holds for `meta.json` too, so a member named `"2"` is written before `format`. Writers
  SHOULD NOT give members such names.

| Member | |
| --- | --- |
| `format`, `version` | `"synp"`, `1` |
| `uid` | the patch's ULID (section 2) |
| `name` | as the instrument shows it, where it has a name |
| `kind` | `performance`, `voice`, `fseq`, `song`, `kit` |
| `synth` | the synth it plays on: `fs1r`, `fs1x`, `dx7`, `v50`, `anx` … |
| `synths` | the synths of its parts, when there are several |
| `plugin` | for another plug-in's state: its CLAP or VST3 id |
| `category` | the shared categories (section 6), an array, the main one first |
| `categoryNative` | the synth's own category, as the synth names it (an FS1R code `Pd`, a Montage `Main/Sub`) |
| `creators` | the people who made it, an array (CLAP's `creators`) |
| `description` | a few sentences |
| `created`, `modified` | `yyyy-mm-dd`, or a full ISO 8601 time |
| `tags` | the creator's tags (section 5) |
| `flags` | CLAP's: `factory`, `user`, `demo`. A favourite is the user's, kept in their state (section 8) |
| `group`, `variant`, `primary` | the sound it is a variant of (an id unique in its pack), what sets it apart from the other variants, in a few words, and whether it is the variant loaded for the group |
| `payload` | `[{ "file", "type", "holds" }]`: what loads (section 3.1). `type` is `sysex`, `fs1x`, `vstpreset`, `clap-preset`, `fxp` or a plug-in's own; `holds` lists what the file holds: `performance`, `voice`, `fseq`, `system`, `tuning` |
| `contents` | `[{ "kind", "name", "part", "synth" }]`: the entries the payload holds, in order, so that an index lists them without reading the payload. `part` counts from 1; `synth` is given where it is not the patch's. Entries with a `part` are the parts of one sound: a patch that has any is that sound, and a list shows it as one row (catalog.md, 3.2). A bank's entries, its programs, have none |
| `image`, `imageCredit` | the picture's entry name, and `{ what, who, licence, url }` |
| `origin` | where the sound is known from: `{ instrument, maker, year, file, imported }` |
| `provenance` | how it was made: `{ made, from, owner, cleared, notes }` |
| `licence` | what a user may do with it |
| `links` | `[{ "rel", "uid" }]`, with `rel` one of `variant-of`, `translation-of`, `remake-of`, `derived-from`; the other patch may be in this pack or another |
| `analysis` | what a tool measured from a render of the patch: `{ "version", "renderer", "descriptors", "tags" }`. `tags` are generated tags (section 5) |
| `knownFrom`, `facts`, `reference`, `score`, `steps` | sound-pack members; an implementation that does not know them keeps them as unknown members |
| `riffs` | `[{ "file", "name", "from" }]`: the patch's riffs (section 3.6), the one an app plays first. `file` is the riff's entry; `name` what it is called; `from` where it came from, such as an id in the riff library of the tool that made it (`own/keys`) |

A patch that is not primary leaves out what its group's primary says: `facts`, `knownFrom`, `image`, and `description`
when it is the same. An index takes these from the primary.

### 4.1 Reading

A reader takes what it can and says what it could not (the vectors in `conformance/meta/` give the exact problems):

- **Not a patch.** A `meta.json` that is not a JSON object, or whose `format` is not `synp` (after the older forms
  below), is refused.
- **No usable version.** A `version` that is not a number is read as 0. A version above the reader's is read, with a
  problem.
- **Wrong types.** A member of the wrong type is dropped, with a problem:
  - `name` becomes `""`;
  - from a list, only its strings are kept;
  - a string where a list belongs becomes a list of one.
- **Payloads without a file and a type** are dropped from `payload`.
- **Riffs without a file** are dropped from `riffs`, with a problem: an older form named a riff by an id alone, which
  an app without that tool's riff library cannot play. A `riffs` that is not a list is read as an empty one.
- **An `analysis` that is not an object** is dropped, with a problem. Its `tags` are the strings of its `tags` list; a
  reader ignores anything else there.
- **Older forms:**
  - `author` and `creator` become `creators` when there is none;
  - `category` given as a string becomes `categoryNative`.

### 4.2 Writing

A writer writes `format` and `version` as its own and every other member as it was read. It writes nothing for a member
it does not have.

## 5. Tags

A tag is a string.

- **Plain word** (`stab`, `bright`): a tag as MIDI 2.0's program list and CLAP's *features* have them.
- **`key:value`** (`character:Warm`, `era:1992`): split at the first colon, the key in lower case, the value as written,
  both trimmed. A tag whose only colon is its first character is a plain word. A key may repeat.

A `key:value` tag maps to CLAP's `extra_info`, and to a VST3 attribute where the key is one of VST3's.

**Suggested keys.** A browser offers these; a validator does not enforce them.

| Key | Values |
| --- | --- |
| `instrument` | VST3's `MusicalInstrument`, `\|` between levels: `Synth Lead\|Analog`, `Piano\|A. Piano` |
| `style` | VST3's `MusicalStyle`: `Electronica/Dance`, `Ambient/ChillOut`, `Pop` … |
| `character` | VST3's `MusicalCharacter`: `Analog`, `Digital`, `Bright`, `Dark`, `Warm`, `Percussive`, `Moving`, `Long Release` …; also `Slow` and `Fast`, how soon it sounds |
| `insertion`, `variation`, `reverb` | the type of the effect there, as the synth names it: `Flanger`, `Hall1` |
| `feature` | what the patch uses, read from it: `mono`, `poly`, `fseq`, `formant`, `arp`, `sequence` … |
| `era` | a year or a decade: `1983`, `1990s` |
| `song`, `artist` | where the sound is known from |
| `fit` | the analyser a fitted patch came from |
| `engine` | for a sound one of several engines made |

**Generated tags.** A tool that measures a render of a patch (how fast it starts, how bright it is) writes the
`character:` tags it derives into `meta.analysis.tags`, apart from the creator's; a tool that reads the patch itself
(whether it plays mono, whether it uses a sequence) writes `feature:` tags there. They are written as the creator's are
(`character:Bright`, `feature:mono`). A browser shows them apart from the others and lets the user hide them.

**The creator's tags and the user's.**
- **Creator's tags.** These are `meta.json`'s `tags` (and `pack.json`'s for the pack). They travel with the file, and a
  browser does not edit them in a pack that is not the user's own.
- **User's tags.** These are kept in the user's state (section 8), by item key, never in a pack's files. So a pack
  update keeps them, and a read-only pack can be tagged.
- **Saving in the user's own pack.** Saving a patch there writes the user's tags into it as the creator's, since the
  user made it.

## 6. Categories

`category` takes MIDI 2.0's suggested program categories (M2-107-UM, ProgramList, Appendix A), in this order:

Piano, Keys, Organ, Guitar, Bass, Drums, Percussion, Vocal, Strings, Brass, Winds, Ensemble, SynBass, SynLead, SynComp,
SynPad, MFX, SFX, Other.

A patch keeps its synth's own category in `categoryNative`. The FS1R's categories and the Montage's main categories
map onto the shared ones:

| FS1R | | Montage | Shared |
| --- | --- | --- | --- |
| Pf | Piano | Piano | Piano |
| | | Keyboard | Keys |
| Cp | Chromatic Percussion | Chromatic Perc | Percussion |
| Or | Organ | Organ | Organ |
| Gt | Guitar | Guitar | Guitar |
| Ba | Bass | Bass | Bass |
| St | Strings/Orchestral | Strings | Strings |
| En | Ensemble | | Ensemble |
| Co | Combination | | Ensemble |
| Br | Brass | Brass | Brass |
| Rd | Reed | Woodwind | Winds |
| Pi | Pipe | | Winds |
| Ld | Synth Lead | Syn Lead | SynLead |
| Pd | Synth Pad | Pad/Choir | SynPad |
| Sc | Synth Comping | Syn Comp | SynComp |
| Fx | Synth Sound Effects | Musical FX | MFX |
| Se | Sound Effects | Sound FX | SFX |
| Dr | Drums | Drum/Perc | Drums |
| Pc | Percussive | | Drums |
| Vo | Vocal | | Vocal |
| Et | Ethnic | Ethnic | Other |
| Wv | Material Wave | | Other |
| Sq | Sequence | | Other |

## 7. Packs

### 7.1 `pack.json`, schema 2

| Member | |
| --- | --- |
| `schema` | `2`. A `pack.json` of schema 1 and an older `collection.json` are read as earlier versions |
| `id` | the folder's name: lower-case letters, digits, hyphens |
| `uid` | a ULID, given once |
| `title`, `subtitle`, `description` | |
| `vendor` | who publishes it (CLAP's soundpack `vendor`; schema 1's `creator`) |
| `creators` | the people who made it |
| `homepage` | a web address |
| `image` | the cover's file name. Without it, `cover.jpg`, `cover.png`, `cover.webp` and `cover.svg` are looked for |
| `accent` | `#rrggbb` |
| `category`, `tags` | the pack's own, as in sections 5 and 6 |
| `version`, `released` | `released` is `yyyy-mm-dd` |
| `flags` | CLAP's: `factory`, `user`, `demo` |
| `owner` | `own`, `third-party` or `yamaha` |
| `licence` | |
| `commerce` | `{ status: free \| paid \| not-for-sale \| unreleased, price, url }` |
| `status` | `idea`, `collecting`, `in-progress`, `released` |
| `origin` | where it came from: `{ file, imported, tool, notes }` |
| `include` | paths elsewhere in the library a curated pack lists |
| `links` | `[{ "rel", "pack" }]`, with `rel` one of `variants-of`, `translations-of`, `remakes-of`, `companion` |
| `make` | the commands that make it again |

### 7.2 What a pack folder holds

```
<id>/
  pack.json                the manifest (7.1)
  cover.jpg                its cover
  README.md                about it
  <group>/<name>.synp      the patches; any folders, which are sections
  items.json               metadata for the raw files it holds (7.3)
  index.json               generated (7.4)
```

A pack may hold raw files beside `.synp` patches or instead of them: a folder of `.syx` banks is a pack of raw files.

**`.synpack`.** A `.synpack` is the pack folder zipped, with its `index.json`.
- **Where the pack starts.** Its `pack.json` is at the top of the zip, or in the one folder at its top.
- **Patches exploded.** A writer puts each patch in exploded, as `<path>/<name>.synp/` and the entries under it, so the
  pack is one zip deep and every `meta.json` is read without opening another zip. A reader MUST also take a patch kept
  in it as a `.synp` zip.
- **Written as a patch is.** Its entries are packed and ordered as a patch's are (3.2).
- **Dated as its files are.** A patch's entries keep the dates they have in the patch, so each patch shows when it last
  changed; a patch written for the pack (exploded on disk, or saved into it) is dated when it is written (3.2). Every
  other entry (`pack.json`, `index.json`, a cover, a raw file) is dated with the newest of the patches' dates, or when
  the pack is written if none has one but the zip's zero.
- **Limits.** At most 65,535 entries, since it is never ZIP64.

### 7.3 `items.json`

Metadata for the raw files of a pack, which are never rewritten:

```json
{ "Brass.syx": { "creators": ["…"], "tags": ["era:1983"] },
  "Brass.syx#3": { "name": "Brass 4", "category": ["Brass"], "tags": ["character:Bright"] } }
```

- `<file>` applies to the file and every entry of it.
- `<file>#<n>` applies to its n-th entry, from 0.
- Any member of section 4 that makes sense for an entry may be given.

### 7.4 `index.json`

Generated, and shipped in a `.synpack`. It lets a host list a pack without opening its patches:

```json
{ "format": "synpack-index", "version": 1, "stamp": "…", "pack": { "…": "pack.json as read, with counts" },
  "files": [["Brass.syx", "syx", 4104, "<sha-256>", null]],
  "columns": ["key","file","entry","parent","section","name","kind","synth","category","categoryNative",
              "creators","tags","group","variant","primary","program","flags","preview","generated","part","content",
              "payload"],
  "items": [["h:3f…", 0, 3, null, "", "Brass 4", "voice", "dx7", ["Brass"], null, [], ["era:1983"], null, null, 0, 4, 0, 0, [], null,
             "dx7:5c0e…", ["sysex"]]] }
```

- **Rows.** A row carries what a list shows and filters on. It never carries facts, steps or descriptions; those are
  read from the patch when it is opened.
- **`files`.** `[path, format, size, sha256, content]`.
  - `format` is the extension in lower case.
  - `content` is a patch's content hash (3.5), and null for a file that is not a patch.
  - An exploded patch is one file: its folder's path, format `synp`, its size the sum of its entries' and `sha256` null.
  - A reader takes revision 1's four members with `content` null.
- **Columns of a row:**
  - `file` is a file's place in `files`;
  - `entry` is the place in that file, or null for the whole file;
  - `parent` is the row of the patch an entry is part of;
  - `generated` lists its generated tags (section 5): a `.synp`'s are its `meta.analysis.tags`;
  - `part` is the part of its patch's sound an entry plays, from 1, as `contents` gives it (section 4); null for a
    patch and for a bank's program;
  - `content` says what a patch or an entry holds, as a string, or null where the writer cannot say. Two rows with the
    same `content` hold the same data, so a list shows them once (catalog.md, 3.3). A writer derives it from all the
    data the row loads, its name among them where the data keeps one, and never from where the row is: not its file,
    its folder, its place in a bank or its pack. Writers may derive it differently, so two rows that hold the same may
    still differ in `content`; a writer SHOULD give the same `content` to the same data in any of the formats it reads
    (a voice in a bank and the same voice alone in a file). A missing `content` is null;
  - `program` is the program number (7.5), from 1, where the row's data gives it: a voice's place in a bank. A writer
    leaves it null for a `.synp`, whose file name says it;
  - `payload` lists the types of what a patch loads, in the order of its loads (3.1): `["fs1x", "sysex"]`. With the
    row's `synth` it tells an app whether it can play the patch. Null for an entry, which has its patch's;
  - `flags` holds CLAP's flags as bits (1 factory, 2 user, 4 demo);
  - `primary` and `preview` are 0 or 1.
- **`stamp`.** A hash of what the index lists, so that a reader tells a changed pack by it alone.
- **New columns.** A reader takes the columns by name from `columns`, so a later version MAY add columns.

### 7.5 Banks and program numbers

A pack is a **bank**: MIDI selects it by its number, and a patch in it by a program number. So is a raw bank file that
is in no pack. Every app gives the same patch for the same numbers. The numbers are in the names, so that a user sees
them and changes them by renaming.

- **A bank's number** starts the name of its folder or file: `5 Live`, `5 Rave Stabs.synpack`. It is 1 to 3 digits,
  then a space or the end of the name, and is 1 to 127. Any other name has no number.
- **`Internal`.** The bank of this name is number 0, the instrument's own internal memory: for an FS1R, the
  performances, voices and sequences it calls Int. A performance that plays an internal voice or sequence it does not
  hold takes it from there.
- **A patch's program number** starts the name of its `.synp`: `005 LittleStrg.synp`. It is 3 digits, then a space or
  the end of the name, and is 1 to 999. In a bank where no `.synp` has a number, the place of each counts, from 1. In a
  bank where some have one, the others have none.
- **Each kind apart.** Performances, voices and sequences are numbered each on their own.
- **By name.** Names are compared without their extension, with A to Z folded to lower case and each run of digits
  padded with zeros to 20, so `Pad 2` comes before `Pad 10`. Where they are still equal, the whole names are compared
  as they are. Both by UTF-16 code unit.
- **A number twice.** The first patch by name has it. The variants of a group that are for different synths SHOULD
  share one number, so that each app gives the one it can play.
- **MIDI.** Bank select MSB is the bank's number, LSB the next 128 programs: LSB 0 has 1 to 128, LSB 1 has 129 to 256.
  An app for an instrument with bank selects of its own keeps those: an FS1R's MSB 63 stays its internal memory and its
  preset banks. A program change to a bank or a program that is not there does nothing.
- **New patches.** A new patch in an empty bank or in one with numbers gets the first free number, in one without
  numbers none. Giving a patch a number that is taken swaps the two.

A group stays in one bank: a variant saved to another bank is a patch of its own, with a link to the first
(`variant-of`). So is a patch converted for another synth (`translation-of`), unless it is saved in the same bank,
where it is a variant.

## 8. The user's state

What a user keeps about items lives in one file, `library-state.json`, in the app's folder of user data. It is not in
the catalog, so a rebuild loses nothing, and not in the packs, so a pack update loses nothing.

```json
{ "format": "synp-state", "version": 1,
  "items": { "u:01JF…": { "star": true, "rating": 4, "tags": ["live", "set:gig-2027"], "hidden": ["era:1992"],
                          "mark": 3 },
             "h:3f2a…": { "junk": true } },
  "markNames": { "3": "Leads" } }
```

- `rating` runs from 0 to 5.
- `hidden` names creator tags the user does not want to see.
- `mark` is a colour, 1 to 7 ([browse.md](browse.md) names them); none when missing.
- `junk` marks an item the user does not want listed. A browser lists it only when asked; no file is removed.
- `markNames` gives colours names of the user's own, so that a colour works as a category of theirs: an object from a
  colour's number as a string (`"1"` to `"7"`) to its name, a string of 1 to 32 characters with no space at either
  end. A colour with no entry has its standard name ([browse.md](browse.md)). An entry for any other key, or with
  another kind of value, is not a name: a reader passes it over. It belongs to the user, not to an item, so it is a
  top-level member beside `items`. A reader keeps members it does not know, and a writer that does not know
  `markNames` keeps it with them.
- A browser loads the user's tags into the catalog's `tags` with source `user`.

## 9. Versions

| What | Version now | An older one |
| --- | --- | --- |
| `meta.json` | `version` 1 | is read (section 4.1) |
| `pack.json` | `schema` 2 | is read |
| `index.json` | `version` 1; revision 2 added `content` to `files` and the column `generated`, revision 3 the column `part`, revision 4 the column `content`, revision 5 the column `payload` | is read: a missing member or column is empty |
| `library-state.json` | `version` 1 | |

Revision 2 changed no version number: a reader of revision 1 already reads deflated entries, keeps members it does not
know and takes columns by name. A reader reads a newer `meta.json`, keeps what it does not know, and says so. Changes to this document are listed in
[CHANGELOG.md](../CHANGELOG.md).
