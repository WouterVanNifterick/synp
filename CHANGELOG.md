# Changelog

## Unreleased

- Library interface, draft revision 2: [spec/library.md](spec/library.md), with 41 hand-written cases in
  `conformance/library/`.
- The C++ library (`synp/library.h`) and the `synp` command line pass revision 2's cases.
- SQLite 3.53.4 in `cpp/third_party/sqlite`, so a build needs no network.
- Library interface, draft revision 3: colour marks and junk, `step` through a list, `similar`, the `creator` facet;
  4 cases more. The suggested tag key `feature:`. [spec/browse.md](spec/browse.md): how a browser behaves.
- `@synp/core`: a typed client of the library (`library.ts`), over HTTP or `synp serve` (`nodeServe.ts`).
- The C++ library passes revision 3's cases. A library row's `key` is never empty: an entry with no key of its own
  answers `<patch key>#<entry>`. In a JSON config a source's `read` is a folder, and an `index`'s pack is read through
  `read`; 3 cases more.
- `export` of an index's pack: its files are the index's, read through `read`, and its `index.json` keeps the index's
  rows; 2 cases more.
- Library interface, draft revision 4: a query's `entries: "programs"` lists a bank's programs and no entry of a patch
  whose entries have parts (an FS1R performance's voices and its sequence), so a sound is one row; `search`, `step`,
  `similar`, `facets` and `tags` all take it, and their totals and counts leave those entries out. Catalog schema 3
  keeps an entry's part (`items.part`, a row's `part`), from `meta.contents` or the new `index.json` column `part`.
  12 catalog queries and 1 library case more.
- Library interface, draft revision 5: what is in several places is listed once. An `index.json` row may say what it
  holds (the column `content`, index revision 4), a patch's file content hash standing in where it does not; catalog
  schema 4 keeps it (`items.content`), folds rows that hold the same into one, never by name, and gives each row its
  `copies`. A group's row stays, so its variants stay in reach. `copiesOf` and the request `copies` list the places;
  `similar` leaves out an item's copies. 11 catalog queries more.
- Library interface, draft revision 6: the user's own names for the colour marks. `library-state.json` keeps them as
  the top-level `markNames` (format.md, 8); the write `markName` (`color`, `name`; trimmed, at most 32 characters, an
  empty name clears it) is a journal entry that `undo` takes back; `tags` answers them as `markNames`. 1 library case
  more.
- FSVR's proof-of-concept `.fsvr` zip (`"fsvr": 2` in `meta.json`) is no longer read: it never left its branch, and
  its files became `.synp` (format.md, 3.4 and 4.1). `.fsvr` is FSVR's XML preset only. The vector `fsvr-2` is now
  refused, and the meta case `older-members` keeps `author` and a category by name covered.
- `export` of a folder pack as a `.synpack` carries its cover, its `README.md` and its `items.json`, as format.md 7.2
  has a pack folder hold them; it left them out. 1 library case more.
- A `.synp`'s generated tags take what an adapter reads in its payload: the patch's from the adapter's first item when
  that is the only one or of the patch's kind, then `meta.analysis.tags` in a group the adapter gave none of; an entry
  of its `contents` takes the adapter's item in its place when the counts and kinds agree (library.md, section 4). So
  FSVR's FS1R adapter gives every `.synp` its `feature:` tags, and its own analysis wins over a file's clip tags.
- A `.synpack`'s rows take what an adapter reads in its patches' payloads the same way, the index's `generated`
  standing for each file's `meta.analysis.tags`; they had the index's alone, so FSVR's tags never reached a pack file.
- A `.synpack` in a writable source may be written (library.md 8.5): the reason `synpack` is gone, and a pack file
  with no `owner` is a third party's, read-only for `owner` until the user takes it over. A write does to its files
  what it does in a folder, and then writes the pack file again whole, with a new `index.json`, the old one to the
  trash; `undo` gives it back byte for byte. `renamePack` writes it as `<id>.synpack`, `removePack` puts it in the
  trash, a `move` across its edge copies the patch, and `createSection` in one is refused. Only the patches a write
  touches go on disk while it works: a save into a 129-patch, 16.7 MB pack takes about 1 s. A case's `tree` may
  check a zip's entries (`zip`). 3 library cases more, 1 changed.
- Catalog schema 5: a search word of three characters or more is found inside a word, so `gui` finds PickGuitar
  and `itar` 12stGuitar; a shorter word is still the start of a word (catalog.md 3.2). A new FTS5 table,
  `items_grams`, indexes the words by their trigrams (`detail = full`, so a word is its trigrams in a row), filled and
  emptied beside `items_fts` (`put_grams`, `remove_grams`, `grams_matching`). On a catalog of 232,301 items the new
  index is about 11.6 MB beside the 1.5 MB of the word index, builds in 0.4 s and answers a word in about 1 ms; there
  693 names held "guitar" inside a word that the search missed. 10 catalog queries more; none of the others changed.
- Riffs (format.md 3.6, 4; library.md 7, 8.2; browse.md 5, 8): a `.synp` may hold the phrase it is heard by, a
  Standard MIDI File (`riff.mid`, `riffs/*.mid`) made for that patch, its notes already on the channels its parts
  receive on, which a player sends once as it is. `meta.riffs` lists them, `[{ file, name, from }]`; a riff named by
  an id alone, as Montage's packs wrote them, is dropped with a problem. `get` with `riffs` answers each as its length
  and its channel messages timed in whole µs, by one rule for both implementations (`synp::readRiff`, `readRiff`). A
  save over a patch keeps its riffs. 17 riff vectors, 2 meta cases, a synp fixture and a library case more.
- A `categoryNative` facet (catalog.md 3.4, library.md `facets`): `category_native`, the synth's own category as
  written, counted with the category's condition left out, as `category`'s is. FSVR's 22 category rows count FS1R
  codes, which the shared words cannot give back: `category` names Rd and Pi both Winds. 3 catalog queries more,
  2 library steps more.
- Real dates in zips (format.md 3.2, 7.2): a writer dates a patch's entries with the time it writes them, on its own
  clock, in place of 1980-01-01 00:00; a reader reads them back (`modified`, `yyyy-mm-ddThh:mm:ss`). A `.synpack`'s
  patches keep their dates, and its other files take the newest. `synp::write`, `writeStored`, `writeSynp`,
  `writeSynpStored` and `saveSynp` take the time (now when not given). 1 zip case more; the synp cases are rewritten
  at their `writtenAt`.
- Closing a library no longer waits for a look through its sources to end (library.md 13): the look stops before the
  next file, or in the middle of putting a pack's rows in, that pack rolled back; the packs it put in are kept, and
  the next open reads the others. An app that closed during the first look of a large library waited for all of it,
  104 s and more in FS1x, 26 s of it for one pack of 126,695 items. A host's own SQLite needs its progress handler.
  `synp_library_close` holds it by the clock: 200 slow files, and a pack of 100,000 items closed in 80 ms of 2 s.
- Catalog schema 6: an index on `items.file` (`items_file`), so that taking a pack out no longer reads every item
  of the catalog once for each of the pack's files, which SQLite did to check that no item still named the file
  (catalog.md 2.3). On FS1x's library of 141 packs, 14,998 files and 233,364 items, reading every pack again took
  199.8 s and takes 13.7 s; in a copy of that catalog, `remove_files` took 174.7 s over all packs and takes 0.06 s.
  The index is 3.8 MB of a 47 MB catalog, a new catalog fills in the same 8 s, and SQLite's plan of every read is
  as it was. Both conformance runners check the plans of the statements that take a pack's rows out; 4 checks
  more.
- Banks and program numbers (format.md 7.5): a bank's number starts its folder's or file's name (`5 Live`; `Internal` is
  0), a patch's its file name (`005 LittleStrg.synp`), else its place counts. `bankNumber`, `programNumber` and
  `programNumbers` read them in both implementations; the catalog's `program` holds them, `packs` answers `bank`, and a
  save or an import into a bank numbers its new patches. 19 number vectors.
- What a load changes (format.md 3.1): a patch replaces what it holds and nothing else, a performance is saved whole,
  and system settings are left out of `loads` unless `system` asks for them. 2 synp fixtures more.
- What an app can play: `index.json` has the column `payload` (revision 5) and the catalog, schema 7, `items.payload`,
  the types of what a patch loads; the query member `plays` lists only what an app takes. 5 catalog queries more.
- Library interface, draft revision 7: `get` with `version` reads an earlier version without restoring it; the history
  keeps the first version and the newest others; the trash keeps only the last copy of a pack file that is written
  again, and what was removed from it; `emptyTrash` answers `size`. 5 library cases more, 7 changed.
- Library interface, draft revision 8: analysers (library.md 11.2). An app gives a function that works out one tag key's
  values for a patch, the op `analyse` calls it for a few patches at a time beside other requests, and the answers are
  kept and listed as generated tags. C++ brings one, `synp/character.h`: Bright, Dark, Fast and Slow from the sound of a
  note the app's engine plays. An adapter's item can give `loads`, what loads it where that is more than its own bytes.
  2 library cases and the test `library-analyse` more.
- Library interface, draft revision 9: `pack` with `cover` gives the pack's cover. A pack whose manifest gives an id
  another has, such as a copy of it, is listed under `<id>-2` and no longer left out. `editPack` gives a folder without a
  `pack.json` a `uid`. 2 library cases more.
- Names sort with 2 before 10 (format.md 7.5), in a listing and where two patches have one number: `compareNames`. 3
  number cases and 1 library case more.
- Library interface, draft revision 10: a pack built into the app (a folder in a source's `files`) has its `pack.json`
  and `items.json` read through the source's `read`, as its cover was, so it can say who made it and its patches.
  1 library case more.
- `search` and `step` give the rows named by the text first (catalog.md 3.3): a row whose name has the text's words and
  no others, in their order. In id order alone the voice M-Opera was the last of 276 rows for `M-Opera`. `hitsOf` keeps
  id order, and the new `resultsOf` is search's. `similar` breaks a tie by id, as it did. In FS1x's library of
  211,457 rows `bass` takes 41 ms where it took 29, and `s`, 90,142 rows, 264 ms where it took 202. 8 catalog queries
  and 1 library case more.
- A look takes its files' sizes and times from their folders' listings, where it asked each file. On Windows, with a
  look a second, an idle library of 1,000 files took 2.2 s of processor time in 10 s and takes 0.2 s, one of 10,000 took
  5 to 6 s and takes 1.6 to 1.9 s; a star there took 2.5 to 3.5 s and takes 0.25 s. The stamps are as they were,
  but a file written through another hard link to it is noticed once a program opens it in its folder: until then
  Windows lists its old size and time.
- The user's stars no longer go lost beside other programs (library.md 2.2). A `library-state.json` or journal that
  another program held for a moment was taken for an empty one, and the next write saved that; now a write waits up to 2
  seconds and then answers `io`, and a damaged state file is kept as `library-state.damaged-<n>.json`. A file that could
  not be read during a look comes back once it can, except one inside an exploded patch: that needs a `refresh` with
  `force`. What another process writes, its stars too, is told with `changed`, as the spec said. The test
  `library-shared` holds files open and runs a second process.
- Library interface, draft revision 11: `packs` answers `problems`, what the last look could not take, which only
  `refresh` gave, by looking again. A browser can show a pack file that does not open when it opens its list. 1 library
  step more.
- `search` with `tags` gives each row the creator's and the generated tags, without those the user hid. Without it an
  answer is as it was. 1 library case more.
- The `category` facet counts an item under each of its categories (catalog.md 3.4), as a search for one finds it. It
  counted only the first, so a pad that is also a lead was found under Lead and not in its count. An app whose sounds
  have one category each sees no change. 1 catalog query changed.
- browse.md: what a click and a double click do, program numbers as the synth shows them, when an empty filter may be
  hidden, and what an app for one synth may leave out (section 11).
- A write costs about the same in a large pack as in a small one: the library reads and puts in only the files it changed
  (catalog.md 2.4), and does not look through its sources again. A sound saved in a folder of 1,000 takes 20 ms instead
  of 140, in one of 10,000 50 ms instead of 2.2 s; 32 saves at 10,000 take 1.6 s instead of 76. The same for a change
  made outside the library. Ids may leave room between files, in a catalog that is kept current. New: the test
  `library-same` compares the catalog after random writes with one built afresh, and `synp_library_speed` measures.
- The user's tags are on every item with the key, where they were on one of them only. 1 library case more.
- A search word also finds a sound by its categories, the shared ones and the synth's own, by the values of its
  generated tags (`mono`, `Warm`) and by the user's tags (catalog.md 2.5 and 3.2). `pad` finds what is in SynPad.
  So the same search finds more than it did, which users will notice: where the app's adapter or analysers give such
  tags, `dark`, `fast`, `poly` or `formant` lists every sound that has the tag, where it listed those named so.
  Catalog schema 8: only the view `items_words` changed. 3 catalog queries and 1 library case more.
- What stands in a library's way no longer stops it (library.md, 2.2 and 5). A write waits 10 seconds at most for another
  process's lock, and closing does not wait for it at all. A catalog another connection holds does not keep the library
  from opening (it took 10 seconds and failed), and a damaged one is made again in place. A write that answers `io`
  because its journal entry cannot be written leaves nothing in `library-state.json`. The library's own looks go on
  while requests keep coming. New: the test `library-stuck`.
- `export` takes `items`, as the other requests that act on files do, so that a sound another pack has too can be taken
  out. 3 library steps more.
- What another program changed in a pack just before the library wrote to that pack is found by the next look. A change
  to `pack.json`, `items.json`, an exploded patch or a loose patch at a source's top was missed for good, since a write
  costs the same in every pack. Tags another version of synp wrote are searched too when a write read them first. A save
  among 10,000 loose patches takes 45 ms, as it did in a folder, instead of 2.3 s. A step of a library case may say what
  another program writes before it (`outside`). 2 library cases more; `library-same` mixes such changes with writes.
- The check for a damaged catalog, about a second in one of 300,000 items, no longer keeps an opening library from
  answering: it runs beside the reads, a write waits for it, and a catalog it finds damaged is made again at once.
- A search no longer waits for a look the library makes by itself. Beside a look a second at 10,000 files the slowest
  took 66 to 77 ms and takes 6 to 8. The look itself takes 18 ms instead of 66: names are made ready for sorting once,
  not for each comparison (new: `sortKey`), and ASCII names are compared without a copy.
- Exporting many patches, and looking at a `.synpack` of many, takes time in step with their number, not with its square:
  10,000 patches are exported in 5 seconds instead of 26 by `keys` and 48 by `items`, and such a pack is put in the
  catalog in 2 seconds instead of 16.
- A patch whose place is between two that were saved one after the other goes in alone too. There was no room between
  them, so its whole pack was put in again: 2.6 seconds at 10,000 patches, now 57 ms.
- A catalog damaged in the index of its table `meta` is made again too. The library took the table for missing, failed to
  make it, and did not open.
- library.md: an app keeps its selection until the next `changed` when a key is not found during a look (section 5).
- [spec/download.md](spec/download.md), a draft: how a program gets packs and patches from a server, for any app and
  any synth. Nothing implements it yet.
- Library interface, draft revision 12: a query's `sort` orders `search` and `step` by name, category, creator, kind,
  synth, pack or a tag (catalog.md 3.3), and its `tagWords` looks for the text's words in the tags it names too (3.2), so
  `flanger hall` finds what is tagged `insertion:Flanger` and `reverb:Hall1`. Those two and `variation` are suggested
  keys (format.md 5). `orderKey` is what any text sorts by. 22 catalog queries and 2 library cases more.

## Revision 2, 2026-12-10

- Entries are deflated, except media. A patch's content hash covers its entry names and unpacked bytes, and a patch
  whose content is unchanged is never rewritten.
- Loads by type, in `payload` order. SysEx may be split into `data/*.syx`.
- Exploded patches: a `<name>.synp/` folder is a patch. A `.synpack` holds its patches exploded.
- `meta.analysis` and generated tags. `index.json` gains `content` and `generated`.
- Catalog schema 2. The query text's rules spelled out: Unicode 16.0 letters and numbers, case folded A to Z.

## Revision 1, 2026-12-10

- `.synp` with `meta.json` version 1, `pack.json` schema 2, `index.json` version 1, `library-state.json` version 1,
  catalog schema 1.
