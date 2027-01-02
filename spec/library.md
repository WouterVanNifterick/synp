# synp library, interface version 1 (draft)

This document defines the **library**: the part of synp an app opens and talks to. The library finds the packs in the
folders an app gives it, indexes them into the catalog ([catalog.md](catalog.md)), keeps the user's state, and makes
every change to the files: saves, moves, copies, removals, history, undo, and the management tools. An app asks it for
these through one interface of JSON requests and answers, and knows nothing of how they are done.

The files it reads and writes are those of [format.md](format.md). "MUST", "SHOULD" and "MAY" are used as in RFC 2119.

This is a draft. Revision 2 took in FSVR's review of the first (47 points, 2026-12-10), and the C++ implementation
passes its cases. Revision 3 adds what a browser needs ([browse.md](browse.md)): colour marks and junk (8.4), stepping
through a list (7.1), similar items (7.2) and the `creator` facet. Revision 4 lists a bank's programs without the parts
of one sound, a query's `entries: "programs"` (catalog.md 3.2, on catalog schema 3). Revision 5 lists what is in
several places once, by what it holds and never by its name (catalog.md 3.3, schema 4), and adds `copies`. Revision 6 adds `markName`, the user's own names for the colour marks (8.4). Revision 7 adds
bank and program numbers (format.md 7.5), what an app can play (`plays`, catalog.md 3.2), an earlier version read
without restoring it (`get`'s `version`), and bounds what the history and the trash keep (8.3, 8.5). Revision 8 adds
analysers, which work out tags by playing a patch or in any way the app has (11.2). Revision 9 gives a pack's cover
(`pack`'s `cover`) and lists a copy of a pack beside it (3.2). Revision 10 reads a built-in pack's `pack.json` and
`items.json` (3.1). Revision 11 lists in `packs` what the last look could not take,
gives `search`'s rows their tags (`tags`), and counts an item in each of its categories (catalog.md 3.4). Revision 12 sorts a query's rows (`sort`) and looks for its words in the
tags it names (`tagWords`). It becomes version 1 when the C++ implementation passes
all of `conformance/library/` and two apps use it.

## 1. What an app gives and what it gets

```
app ──config──▶ library ◀──requests── the app's browser (a web page over a bridge, a native UI, a console)
     sources        │    ──answers, events──▶
     adapters       ├─ finds packs, reads patches, keeps the catalog current
     services       ├─ keeps library-state.json (stars, ratings, the user's tags)
                    ├─ writes: save, move, copy, remove, history, trash, journal (undo)
                    └─ management: bulk edits, rename, validate, dedupe, import, export
```

| The app gives | |
| --- | --- |
| **Sources** (section 2) | The folders that hold packs, and which of them the user may change |
| **Adapters** (section 11) | For each synth, what only the app knows about its data: what a raw file holds, how a name is written inside its SysEx. All optional |
| **Analysers** (section 11) | Functions that work out tags reading does not tell, such as how a patch sounds. Optional |
| **Services** (section 11) | Fetching from the network. Optional |

The app keeps: its UI; loading a patch into its engine or onto the instrument; converting between synths; its own
numbering and grouping of what the library lists (an app MAY import through its own writes, with `createPack` and a
`batch` of `save`s); moving its own older state into the library once (it reads its old stars and sends `star`).

## 2. The config

A library is opened with a config. In a program it is the binding's own structure (section 13); on the command line
it is a JSON file:

```json
{ "format": "synp-library", "version": 1,
  "userData": "C:/Users/me/AppData/Roaming/FS1x/library",
  "builder": "fs1x 1.4.0",
  "sources": [
    { "id": "user", "label": "My library", "path": "C:/Users/me/Documents/FSVR/Library", "root": "user",
      "writable": true, "ignore": ["Deleted"] },
    { "id": "factory", "label": "Factory", "root": "library", "index": ["factory.index.json"] },
    { "id": "added", "label": "Added packs", "path": "C:/Users/me/AppData/Roaming/FS1x/packs", "root": "added",
      "prefix": "" } ] }
```

| Member | |
| --- | --- |
| `userData` | the library's own folder (2.1), on a local disk. Required |
| `builder` | the catalog's `builder` (catalog.md, section 1) |
| `history` | how many earlier versions of a patch are kept (8.3); default 20 |
| `journal` | how many journal entries are kept (section 9); default 500 |
| `watch` | how often, in milliseconds, the library looks at its sources by itself (section 5); default 1000; 0 never |
| `raw` | the extensions of raw patch files, in lower case, without the dot; adapters add theirs (11.1). Default `["syx"]` |
| `sources` | in the order the library lists them |
| `analysers` | tables of what each analyser answers (11.2); a program gives functions |
| `test` | for conformance only: `{ "now": <ms since 1970>, "random": "<hex>" }`. The clock stays at `now`. The random part of each uid takes, in turn, the bytes the hex digits of `random` spell, from the start again when they run out. So a run's answers are the same each time |

A **source**:

| Member | |
| --- | --- |
| `id` | lower-case letters, digits and hyphens; unique among the sources |
| `label` | what a browser calls it |
| `path` | its folder |
| `root` | the catalog's `root` for its packs: `packs`, `added`, `library` or `user` |
| `writable` | whether the user may change its packs (3.4); default false |
| `layout` | `packs` (default): each folder and pack file in it is a pack (3.1). `pack`: the folder itself is one pack |
| `reserved` | names of folders in it that are not the user's packs: listed read-only, never written, and no new pack may take them |
| `ignore` | names of files and folders at its top that are not listed at all, as names starting with `.` are not |
| `prefix` | put before a pack's id to make its slug; default `<id>/`. `""` where ids are unique by the app's own rule |
| `index` | `index.json` documents (format.md, 7.4) describing packs of this source whose files the library cannot read alone. In a program, their bytes; in a JSON config, their paths |
| `files` | for a source with no `path`: the names of its files, read through `read` and the adapters as files on disk are |
| `read` | in a program, the app's reader for a file of this source that is not on disk, called on the library's thread; in a JSON config, a folder that a file of the source is read from by its name. A name that would leave the folder (`..`, an absolute path) is not read. A file named in `files` is read by that name; a file of an `index`'s pack, by the path the index gives it |

A source with no `path` is read-only, and is described by its `index`, its `files` or both.

**Paths.** In a JSON config, a relative path (`userData`, a source's `path`, an `index`, a `read` folder) is read from
the config file's folder. In a program, a relative path is read from the working directory as it is when the library
opens. From then on the library holds every path absolute, so the working directory may change while it runs.

### 2.1 The library's own folder

| File | |
| --- | --- |
| `catalog-<schema>.sqlite` | the catalog (section 5): `catalog-8.sqlite` for catalog.md's schema 8. A library never changes a catalog of another schema, so two versions of an app keep a catalog each |
| `library-state.json` | the user's state (format.md, section 8) |
| `library-journal.jsonl` | the journal (section 9) |
| `library.lock` | the lock between processes (2.2) |
| `analysis.sqlite` | what the analysers answered (11.2) |
| `cache/` | what the library worked out for files it may not write, by content hash and the adapter's `id` and `version` |

### 2.2 Several processes, and several opens in one

**In one process** there is one library for a `userData`. Opening it again, as each instance of a plug-in in a host
does, gives the library already open, counted, and closing it lets go of one count. The config of the first open holds,
so the functions in it must not need the instance that gave them.

**Between processes**, several MAY open one library at once: an app, its plug-in in a host, its command line.

- **The lock.** `library.lock` is locked by the operating system (`LockFileEx`, `flock`), so a process that ends
  without letting go lets go. A write holds it while it changes files, the state or the journal. It waits for it for up
  to 10 seconds, then answers `io` and changes nothing; when the library closes it is answered `closed` at once.
  A long write, such as an import, takes it for one file at a time and is still one journal entry.
- **Read, then change.** Under the lock, a write reads `library-state.json` and the journal again and changes what it
  read, never writing back an older copy of its own. A state or journal file that is there and cannot be read is not
  taken for an empty one: the write tries again for up to 2 seconds, then answers `io` and changes nothing.
- **A damaged state file**, one that is no state file, is kept under the first free name of
  `library-state.damaged-<n>.json` when the library next writes the state, which is then what the library last read.
- **The catalog** is opened in WAL mode with a busy timeout, and changed in place, a pack at a time, in a transaction
  each. It is never replaced by another file: on Windows a file another process has open cannot be replaced. Inside a
  pack's transaction the pack's stamp is read again, so two processes that both saw a change put the pack in once.
- **A catalog in use or damaged** does not keep a library from opening, as all it holds can be made again. One that
  another connection writes in is read as it stands, and what has to go in waits for a next look. One that is damaged is
  made empty in place (SQLite's `SQLITE_DBCONFIG_RESET_DATABASE`, then `VACUUM`) and filled again: when it does not
  open, or when `PRAGMA quick_check` finds it broken. A library SHOULD check each time it opens, beside the reads, which
  do not wait: 300,000 items take a second. A write waits until the catalog is checked and whole. What was filled again
  is told with `changed`, `why: refresh`. One that cannot be read or emptied within
  a second, as when another program has it for itself, is done without: the library keeps a catalog in memory until the
  next open. The same holds for `analysis.sqlite`, whose answers are then worked out again.
- **State and journal go together.** A write that changed the state and cannot write its journal entry puts the state back
  before it answers `io`.
- **Seeing each other's writes.** A library looks at its sources and at `library-state.json` every `watch` milliseconds
  (section 5), and so sees what another process wrote. That process may have put a pack in the catalog already: a
  pack whose stamp is not the one of this library's look before is told as changed too.
- **One journal.** The journal is the library's, not a process's: `undo` in one process undoes the newest write,
  whichever process made it. A browser shows what `journal` says it will undo.

## 3. Packs

### 3.1 Finding them

In a source of layout `packs`, looked through when the library opens and at each look (section 5):

- **A folder** is a pack. Its manifest is its `pack.json`, else its `collection.json`, else FSVR's `bank.json`, read as
  schema 2 (format.md, 7.1). A folder with none has a manifest made from its name: `title` its name, `id` derived from
  it (3.2).
- **A folder in a source's `files`** is a pack, built into the app. Its manifest, its `items.json` and its cover are read
  as a folder's are, through the source's `read`; `files` need not name them.
- **A `.synpack`**, and a `.fs1xpack` (its older name), is a pack: its files are its entries (format.md, 7.2), and a
  write to it writes the whole file again (8.5).
- **The source's loose patches**, the raw files and the `.synp` and `.fsvr` patches at its top, exploded ones among
  them, are one pack when there are any (3.2).
- **Not listed:** names starting with `.` (so `.synp-trash/` and `.synp-history/`), and the source's `ignore`.
- **Reserved folders** are packs like the others, read-only (3.4).

Inside a pack:

- every folder is a section, listed even when it is empty, except an exploded patch (format.md, section 3), which is
  one patch;
- a `pack.json` in a section is not read: packs do not nest;
- a pack file inside a pack is not a patch, and is listed in the look's `problems`;
- links (symbolic links, junctions) are not followed, and folders are looked into 16 deep at most.

A **patch** in a pack is a `.synp` (a zip, or an exploded folder), a `.fsvr` (format.md, 3.4), or a raw file: a file
whose extension is in `raw`, or that the pack's `items.json`, an `index` or a source's `files` names. Any other file (a
cover, a README, a clip) is not a patch.

**Order.** A source's packs are listed with its loose patches' pack first, then by name. Inside a pack, sections and
patches are listed by name, as format.md 7.5 compares names: 2 before 10. A listing is stable: the same files give the
same order every time.

### 3.2 Ids and slugs

- **A derived id** is the name with A to Z made lower case, each run of characters other than `a`–`z` and `0`–`9`
  made one `-`, and no `-` at either end; `pack` when nothing is left.
- **Two of one id.** When two packs of a source derive the same id, or their manifests give it, as a pack and a copy of
  it do, the later in listing order takes `<id>-2`, then `<id>-3` and so on, past every id the source's manifests give.
- **The loose patches' pack** has the source's id, and the slug of the source's `prefix` without its `/` (or the
  source's id when `prefix` is `""`). Its title is the source's label.
- **A slug** is the source's `prefix` followed by the pack's id. A slug never holds `:`.
- **A clash.** Two packs that still have one slug are an error of the library's files: the second pack is left out,
  and the look lists it in `problems`.

### 3.3 What a look answers

Each look (the first, a `refresh`, or one by `watch`) works out `changed`, the slugs of the packs put in again or
taken out. `problems` lists, each as `{ pack, path, problem }`, everything the library could not take as the packs now
stand, not only what this look found: a damaged file, a clash, a pack file in a pack, a duplicate uid (section 4). `refresh`
answers both, and `packs` the `problems` of the last look, looking at nothing.

### 3.4 Which packs may change

A pack may change when all of these hold; otherwise it is read-only, for the first reason that fails:

| Reason | Holds when |
| --- | --- |
| `source` | its source is `writable` |
| `reserved` | its folder is not one of the source's `reserved` |
| `owner` | its manifest's `owner` is `own`, or it has none and is not a pack file: a pack file with none is a third party's, as the catalog lists it |
| `factory` | its manifest's `flags` do not hold `factory` |

A write to a read-only pack is refused with error `read-only` and that reason (6.2). Two writes are let through:

- `editPack` may set `owner` to `own` on a pack read-only only for `owner`, and nothing else in the same request: the
  user takes the pack over;
- the user's state (8.4) is not a write to a pack: a read-only pack's items can be starred, rated and tagged.

## 4. Items

The items of a pack are its patches and their entries (format.md, section 1), worked out in this order, the first that
applies:

1. **An `index`** of the source that describes this pack: its rows, as they are.
2. **A pack file's `index.json`**, the one of a `.synpack`. A folder's `index.json` is not read: its files are.
   Where an adapter reads the payload of a patch the pack file holds, its rows take their generated tags as in 3,
   the index's `generated` of a row standing for its file's `meta.analysis.tags`, and an entry the index gives kind
   `patch`, the default, giving no kind.
3. **Each patch's own:**
   - a `.synp` or `.fsvr`: its `meta.json` (name, kind, synth, category, creators, tags, group, variant, primary) and
     an entry for each of its `contents`; where it has no `contents` and an adapter reads its payload, the adapter's
     entries. Its generated tags are the ones an adapter that reads its payload gives the patch (its first item, when
     that is the only one or of the patch's kind), then those of `meta.analysis.tags` in a group (the part before `:`)
     the adapter gave none of, so that what the app reads in the data wins over what a file says. An entry of its
     `contents` takes the adapter's tags of the item in its place when the adapter lists as many items, of the same
     kinds;
   - a raw file: what the pack's `items.json` says of it and of `<file>#<n>`, over what the adapter that claims the
     file gives (11.1);
   - a raw file neither describes: one item, named after the file without its extension, of kind `file`.

**One item.** A raw file whose adapter gives one item lists as that item, a patch with no entries.

**Keys** are format.md's (section 2), in this order:

| An item | Its key |
| --- | --- |
| a `.synp` with a uid, and its entries | `u:<uid>`, `u:<uid>/<n>` |
| an entry an adapter gives the bytes of (of a raw file, or of a `.synp` or `.fsvr` with no uid) | `h:<hash>` of those bytes |
| a raw file that is one item, from an adapter | its item's `h:` key |
| a raw file that no adapter reads | `h:<hash>` of the whole file's bytes; its entries from `items.json`, `<that key>#<n>` |
| a `.synp` or `.fsvr` with no uid | `pack:<slug>:<path>`; its entries without an adapter `pack:<slug>:<path>#<n>` |
| a row of an `index` | the key it gives, an app's own keys among them |

A `pack:` key names the pack by its slug, so that two sources' packs of one id do not share keys.

**Duplicate uids.** Two `.synp` files with one uid (one copied outside the library) are listed so: the first in
listing order keeps `u:<uid>`; a later one is keyed as a `.synp` with no uid, and the look lists it in `problems`.
`validate` with `fix` gives it a uid of its own.

**Keys that change.** A write can give an item a new key: a patch saved with a uid where it had none, a moved file's
`pack:` key, a raw file's `h:` key when its bytes change. The library then carries what the user's state held under
the old key over to the new one, and lists both in the change's `keys` (8.1):

- it **moves** the state when no other item still has the old key;
- it **copies** it when another does, as an `h:` key's other copies do: a star stays on the same voice in every other
  bank.

**Keys that name several items.** An `h:` key is shared by every copy of the same bytes. A request that acts on files
(`remove`, `move`, `copy`, `duplicate`, `export`, `save` with `replace`, `restore`) takes either `keys`, each naming one
file, or `items`, each `{ pack, path }`. A key that names several files is refused with `ambiguous`, which lists them.

## 5. The catalog

The library keeps one catalog in its folder (2.1), built as catalog.md says, with the packs at places in the order of
the sources and of the packs in each.

- **Stamps.** Each pack has a stamp, kept in `packs.stamp`: a hash of its files' paths, sizes and times, of the `id`
  and `version` of each adapter (11.1) and of the `key` and `version` of each analyser (11.2), since what they say is
  part of the rows; of an `index`, its own `stamp`. A library may take sizes and times from a folder's listing, which on
  Windows lacks what was written through another hard link to a file until the file is opened in that folder.
- **Looks.** When the library opens, every `watch` milliseconds, and at each `refresh`, it looks at its sources. It
  puts in again every pack whose stamp changed, takes out every pack that is gone, and puts the new ones in at the first
  free places. A new pack's place is chosen inside the transaction that puts it in. Of a pack whose files alone
  changed, it MAY read and put in again those files only (catalog.md 2.4). Requests that keep coming do not put a look
  off; one that takes longer than `watch` leaves as long for requests before the next. A read that comes while the
  library looks by itself SHOULD be answered between two files. While files move between packs a key may then answer
  `not-found` for a moment, so an app keeps its selection until the next `changed`. A look that changed something sends
  `changed` with `why: refresh`; one that found another process's state sends it with `why: state`, and `packs` and
  `keys` empty.
- **After a write**, the catalog has what the write changed before its answer is given. A library SHOULD read only the
  files the write names, and not look through its sources again: what others changed is for the next look. So that it
  finds that, the stamp a library then gives the pack MUST hold the other files, `pack.json` and `items.json` among them,
  as they were when it read them, not as they are on disk by now.
- **A file that could not be read**, as when another program holds it, is in the look's `problems` (3.3). Each look
  after that tries it, and puts its pack in again once it can be read, though its stamp is the same.
  A file inside an exploded patch is not tried again until its stamp changes, or a `refresh` with `force`.
- **The user's tags** go into `tags` with source `user`, from the state, on every item that has the key, and are put in
  again when the state changes, also when it was a write that read what another process wrote in it.
- **Ready.** Until the first look at every source is done, answers to reads come from the catalog as it stands and say
  `"ready": false`. The library sends `ready` when it is done (section 12).

## 6. Requests and answers

A request is a JSON object with `op` and the op's members, and MAY have an `id`, which the answer repeats:

```json
{ "id": 7, "op": "star", "keys": ["u:01JF6Y8Q4ZKQ7M0F3V9X2B5C1D"], "on": true }
{ "id": 7, "ok": { "change": { "state": [ { "key": "u:01JF6Y8Q4ZKQ7M0F3V9X2B5C1D", "member": "star", "from": false, "to": true } ] } } }
```

- **One at a time.** A library answers requests in the order they came, one at a time, so a read sees every write
  asked for before it. Only `analyse` (11.2) lets the requests after it go first.
- **Bytes** travel as base64 (RFC 4648, with padding), in members named `bytes`, except through a binding that passes
  them as they are (section 13).
- **Places** in requests and answers are a pack's slug and a path in the pack, with `/` between parts. Answers also
  give `file` (and for a pack `dir`), the absolute path on disk, where there is one.
- **Answers grow.** A reader of an answer ignores members it does not know; a later version adds members, never
  changes one.

### 6.1 The answer

Either `{ "ok": { … } }`, always an object, or `{ "error": { "code", "message", … } }`.

### 6.2 Errors

| `code` | |
| --- | --- |
| `bad-request` | a member missing or of the wrong type; `message` names it |
| `unknown-op` | an `op` this library does not know |
| `unsupported` | an op this version names but this library does not do yet |
| `not-found` | a key, a pack, a path or a version that is not there; `key`, `pack` or `path` names it |
| `not-in-view` | `step` from a key that is not among its query's results; `key` names it |
| `ambiguous` | a key that names several files where one is needed; `items` lists them |
| `read-only` | a write to a pack that may not change; `reason` is one of 3.4's, `pack` names it |
| `exists` | a pack id, a section or a path that is taken, where the request asked not to make it unique |
| `conflict` | `ifContent` did not match (8.1); or an undo would put back over a file that changed since, or at a path taken since (section 9); `path` names it |
| `no-adapter` | the op needs an adapter call that no adapter for the kind gives; `kind` and `call` name them |
| `no-service` | the op needs a service the app did not give; `service` names it |
| `gone` | an undo or redo whose entry left the journal, or whose files were emptied from the trash |
| `limits` | more than the library takes at once: an import of more than 2,000 files, a patch over format.md's limits |
| `io` | the disk refused, after retrying for up to 2 seconds where another process held the file; `message` says what the system said |
| `closed` | the library was closed while the request waited, or while its `refresh` looked through the sources (section 13) |
| `bad-riff` | not an error answer: a riff of `get`'s `riffs` that the patch does not hold, or that is no MIDI file (7) |

## 7. Reads

| `op` | Members | `ok` |
| --- | --- | --- |
| `search` | `query`, `offset`, `limit` (at most 10,000), `fold` (default true), `tags` (bool) | `total`, `rows`, `ready` |
| `facets` | `query`, `facets` (any of `kind`, `synth`, `category`, `categoryNative`, `pack`, `creator`) | a member for each facet asked, an array of `{ value, count }` |
| `tags` | `query`, `limit` (default 200) | `tags`: `{ source, key, value, count }`; `markNames`: the user's names for colours (8.4) |
| `packs` | | `packs`: `{ slug, id, source, root, title, bank, items, writable, reason, stamp, dir, file }`; `problems`: what the last look could not take (3.3); `bank` is its number, 0 for `Internal`, null for none (format.md 7.5); `dir` is a folder's, `file` a pack file's |
| `pack` | `pack`, `cover` (bool) | `pack`: the manifest as read, its `sections` (paths, the empty ones too), its counts, `writable`, `reason`, `dir`; with `cover`, `cover`: `{ file, bytes }`, where the pack has one (format.md 7.1) |
| `group` | `pack`, `group` | `rows`: the patches of a group, in place order |
| `entries` | `key` | `rows`: a patch's entries, in place order |
| `copies` | `key` | `rows`: the items that hold what the key's item holds, itself among them, in place order (catalog.md 3.5) |
| `get` | `key`, or `keys` (several); `file` (bool), `loads` (bool), `system` (bool), `riffs` (bool); `version` | for one key, as below; for `keys`, `items`, one for each key in the order given, a key not found as `{ "key", "error" }` |
| `history` | `key` | `versions`: `{ n, modified, size, content }`, newest first (8.3) |
| `diff` | `a`, `b`: each `{ key, version }` (`version` optional) | `meta`: `{ member, a, b }` for each member that differs; `entries`: `{ name, a, b }` with `size` and `sha256` each; `params` when an adapter gives them (11.1) |
| `step` | `query`, `fold` (default true), `key`, `by` (default 1) | `key`, `row`, `place`, `total` (7.1) |
| `similar` | `key`, `query` (optional), `fold` (default true), `limit` (default 50) | `rows`, most alike first, each with its `score` (7.2) |

`get` gives, for a key: `row`, `pack`, `path`, `entry`, `file`; `meta` for a `.synp`; with `loads`, each load's `type`,
`files` and `bytes` (format.md, 3.1), the system settings a patch holds only with `system`; with `file`, the patch
file's `bytes` (an exploded patch zipped, stored). With `version`, one of `history`'s, `meta`, `loads`, `riffs` and
`bytes` are that version's, so that an app can play it and change nothing; one that is not held is refused with
`not-found`.

With `riffs`, `get` also gives `riffs`: for a `.synp`, not one of its entries, each riff its `meta.riffs` lists, in
that order, as `{ name, file, from, length, events }` (`name` and `from` where the meta gives them). `length` is in
µs, and `events` are `[µs, status, data…]`, read as format.md 3.6 says. A riff whose file the patch does not hold, or
that is no MIDI file, is `{ name, file, from, error }`, its `error` `{ code: "bad-riff", message }`. Any other item
answers `riffs: []`. An app plays the first riff with no `error`.

A `query` is catalog.md's (section 3), its `entries` `true`, `false` or `"programs"` and its `sort` only what can be
sorted by (any other value is refused with `bad-request`). `search` and `step` take its `sort`; the other requests have
orders of their own. It has members more, which the library turns into conditions on keys:

| Member | |
| --- | --- |
| `starred` | only the items the user starred |
| `rating` | only the items the user rated this many stars or more |
| `userTags` | the user's tags each item must have |
| `marks` | only the items the user marked with one of these colours (8.4) |
| `junk` | `hide` (the default): no item the user marked as junk; `show`: those too; `only`: only those |

Every query takes `junk` as `hide` unless it says otherwise, in `search`, `facets`, `tags`, `step` and `similar` alike:
junk is not listed until the user asks for it. Each of them takes `entries` alike too, so that with `"programs"` a
sound's parts are in no total, count or step.

With `tags`, each of `search`'s rows has `tags`, an array of `{ source, key, value }`: the creator's (`creator`), without
those the user hid (8.4), and the `generated` ones. The user's own are in `userTags`, with or without it.

The `creator` facet counts each creator of an item (`items.creators`, a line each) as written, as catalog.md 3.4
counts the others.

Each row is catalog.md's, its `part` (null for none), `content` (null for none) and `copies` among its members, with the user's `star` (false when not),
`rating` (0 when none), `userTags` (`[]` when none), `mark` (0 when none) and `junk` (false when not) always present. A
row's `key` is never empty: an entry that keeps no key of its own (catalog.md, section 1) is given its patch's key
followed by `#<entry>`, the key a request names it by.

### 7.1 Stepping

`step` is what a browser's previous and next buttons do: it moves through the rows of a query, in the order `search`
gives them (catalog.md 3.3), so a client need not hold the whole list.

- The answer's `key` is that of the row `by` places after `key` (before it, when `by` is negative), with that `row`.
  Past either end, `key`, `row` and `place` are null: stepping stops at the ends.
- `place` is the answer's row's place among the results, from 0, and `total` their number. `by: 0` answers the place
  of `key` itself, which a browser shows ("12 of 40") and uses to tell whether it can step.
- A `key` that is not among the results, such as a variant folded into its group's row or a part that
  `entries: "programs"` leaves out, is refused with `not-in-view`. A browser then steps through the patch's pack or
  bank instead (`query: { "pack": … }`).

### 7.2 Similar

`similar` lists the items most like one, by what is known of how each sounds and what it uses:

- **The score** of an item is twice the number of `character:` and `feature:` tags it shares with `key`'s item (format.md,
  section 5; of the creator's and the generated tags, not the user's; values compared with case ignored), plus 1 when
  their first categories are the same, plus 1 when their synths are the same.
- **Listed** are the items that meet `query` and share at least one such tag; `key`'s item, the items that hold what
  it holds and the other items of its group are left out. The rows are folded as `search` folds them (a group's row,
  and the row copies fold into, takes its best score), by score, most first, then by id; the first `limit` of
  them.
- A later version also weighs `meta.analysis.descriptors`, where both items have them.

## 8. Writes

### 8.1 What every write does

- **Only writable packs.** Every file a write touches is in a pack that may change (3.4).
- **`dryRun`.** A write with `"dryRun": true` works out its change and answers it, and touches nothing.
- **The change.** Every write answers `change`. Paths in `files` are in the pack; `to` for the trash and the history
  is a path in the source:

  ```json
  { "files": [ { "do": "write", "pack": "user/pads", "path": "Glass.synp", "content": "…", "size": 2412 },
               { "do": "history", "pack": "user/pads", "path": "Glass.synp", "to": ".synp-history/01JF…/3.synp" },
               { "do": "move", "pack": "user/pads", "path": "Old.synp", "toPack": "user/leads", "toPath": "Old.synp" },
               { "do": "trash", "pack": "user/pads", "path": "Gone.synp", "to": ".synp-trash/12/pads/Gone.synp" },
               { "do": "mkdir", "pack": "user/pads", "path": "Warm" } ],
    "meta":  [ { "key": "u:01JF…", "member": "creators", "from": ["A"], "to": ["B"] } ],
    "state": [ { "key": "u:01JF…", "member": "star", "from": false, "to": true } ],
    "keys":  [ { "from": "pack:user/pads:Glass.synp", "to": "u:01JF…" } ],
    "packs": ["user/pads"],
    "journal": 12 }
  ```

- **`ifContent`.** A write to one patch MAY give the content it expects the file to have: a `.synp`'s content hash
  (format.md, 3.5), a raw file's SHA-256. If the file's differs, the write is refused with `conflict`, so a browser does
  not overwrite what another changed.
- **Whole or nothing.** A file is written under a temporary name starting with `.` in its folder, and renamed into
  place, retrying for up to 2 seconds while another process holds the file. A write that fails part way puts back what
  it had done and answers the error.
- **Never lost.** The library never deletes a file of a pack. What a write replaces or removes goes to the source's
  trash, `<source>/.synp-trash/<journal id>/<path in the source>`. Only `emptyTrash` deletes, when the user asks, and
  a write to a pack file, that file's older copy (8.5).
- **Unchanged is not written.** A write first makes what the file would hold with the dates it holds now (`created`,
  `modified`). If that is what the file holds (the same content for a patch, the same bytes for a JSON file), nothing
  is written: its `files` entry has `"do": "same"`, and the dates stay. Otherwise it is written, with `modified` today.
- **Uids.** A `.synp` the library writes that has no uid, or whose uid another file of the library has, is given a new
  one (section 4, keys that change).
- **No renames of the library's own.** A file keeps its name through every write unless the request gives a new `path`.
  The library makes a name only for a new file the request gives no path for (8.2).
- **Journal.** Every write that changes something is a journal entry (section 9), and its id is `change.journal`.

**File names.** Where the library makes a file name from a patch's name or a pack's title:

- the characters a file system refuses (`< > : " / \ | ? *` and controls) become `_`, and dots and spaces at the end
  go;
- a name Windows keeps for a device (`CON`, `PRN`, `AUX`, `NUL`, `COM1`–`COM9`, `LPT1`–`LPT9`, with any extension)
  takes `_` after it;
- an empty name becomes `Untitled`;
- a name is cut to 100 characters, before its extension;
- a name taken in its folder, compared with A to Z folded, takes ` 2`, ` 3` … before its extension.

### 8.2 The writes

Every write takes `dryRun`. Those on one patch take `ifContent`.

| `op` | Members | What it does |
| --- | --- | --- |
| `save` | `pack`, `section`, `path`, `replace` or `item`, `meta`, `payloads`, `media` | Writes a `.synp`. `payloads` are `{ file, type, holds, bytes }` (`patch.syx`, `data/voice-1.syx`, `fs1x.json`, …), written as `meta.payload` lists them; `media` are `{ file, bytes }`. With `replace` (a key) or `item` (`{ pack, path }`) of a `.synp` in a writable pack, it writes over that patch, keeping its `uid` and `created`, at its path unless `path` gives another. Otherwise it makes a new patch with a new uid at `path`, else at `<name>.synp` in `section` (the pack's top when none), its name made as 8.1 says, with a program number before it where format.md 7.5 gives a new patch one. A new patch's `created` and `modified` are today's date in UTC (`yyyy-mm-dd`). Over a patch, its riffs stay: a `meta` with no `riffs` keeps the patch's `meta.riffs`, and a riff file that the riffs name and `media` does not give is taken from the patch as it was; `"riffs": []` drops them. Answers `key`, `pack`, `path`, `content`, `written` |
| `put` | `pack`, `section`, `files`: `{ path, bytes }`, `unique` (default true) | Puts files into a pack as they are, raw files or `.synp` made elsewhere, but for a `.synp`'s uid (8.1). A taken path is made unique, or with `"unique": false` refused with `exists` |
| `describe` | `pack`, `path`, `item`, `entries` | Writes what an app knows of a raw file into the pack's `items.json`: `item` for `<file>`, `entries` for `<file>#<n>`, each any members of format.md section 4. An app that reads a raw file the library cannot sends this once, and the file lists as it describes |
| `editPatch` | `key` or `item`, `set`, `remove` | Changes members of a patch's `meta.json` (not `format`, `version`, `uid`, `payload`); for a raw file, of its `items.json` members. A `name` or `category` goes through the adapter's `apply` (11.1) where there is one, so the payload says the same; `meta.json` takes what `apply` answers |
| `createPack` | `source`, `id`, `manifest` | Makes a folder with a `pack.json` of schema 2: `owner` `own`, a new `uid`, the `manifest` members given. Refused with `exists` for an id taken in the source or `reserved` |
| `editPack` | `pack`, `set`, `remove`, `cover` (`{ file, bytes }`) | Changes members of `pack.json` (written as format.md 7.1 orders them; a folder that had none gets one, with a new `uid`), and writes the cover. A new `id` is refused: that is `renamePack` |
| `renamePack` | `pack`, `id`, `title` | Renames the pack's folder to `id`, a pack file to `<id>.synpack`, and gives `pack.json` that id (and the title, if given). Its slug changes, and with it every `pack:` key under it (section 4) |
| `removePack` | `pack` | The pack's folder, or its pack file, goes to the trash |
| `copyPack` | `pack`, `source`, `id` | Copies any pack, a pack file's too, into a writable source as the user's own: `owner` `own`, a new pack `uid`; the patches keep their uids, which then name two files until the copies are given new ones (`validate` with `fix`) |
| `createSection` | `pack`, `path` | Makes an empty folder in the pack |
| `renameSection` | `pack`, `path`, `to` | Renames a folder of the pack; the `pack:` keys under it change |
| `removeSection` | `pack`, `path` | The folder and what it holds go to the trash |
| `move` | `keys` or `items`; `to`: `{ pack, section, path }` | Moves the files of these patches: to `path` (one file only), else into `section` under their names. Uids go with them. Between volumes, a copy and then the trash. An entry alone is refused with `bad-request` |
| `copy` | `keys` or `items`; `to` | Copies them. A copied `.synp` takes a new uid, `created` today and a link `derived-from` the original's uid; a raw file is copied as it is |
| `duplicate` | `keys` or `items` | A copy beside each, named as 8.1 makes a taken name unique |
| `remove` | `keys` or `items` | Their files go to the trash. An entry alone is refused with `bad-request` |
| `restore` | `key` or `item`, `version` | Puts an earlier version back as a save does: the current one goes to history |
| `emptyTrash` | `before` (a journal id, optional) | Deletes the trash of those journal entries. Their undo answers `gone` after. Answers `deleted`, their ids, and `size`, the bytes it freed: with `dryRun`, what a browser's button shows |
| `refresh` | `force` | Looks at every source now (section 5); with `force`, puts every pack in again. Answers `changed` and `problems` (3.3). Not a journal entry |
| `batch` | `requests` | Runs writes in order as one: one change, one journal entry, all done or none. A request in it may not be a `batch`, `undo`, `redo` or `emptyTrash`. Answers `results` (each request's `ok`) and the one `change`; an error answers the failing request's place, from 0, as `at` |

### 8.3 History

Before a write replaces a `.synp` of a writable pack (a save, `restore`, `editPatch`), the file as it was goes to
`<source>/.synp-history/<uid>/<n>.synp`, stored, an exploded patch zipped. `n` counts up from 1 and is never used
again: the next is one more than the highest held. History follows the uid, wherever the patch moves in its source.

As many are kept as the config's `history`: the oldest held, the patch as it was before its first change, and the newest
others (with a `history` of 1, the newest). The rest are deleted. `history` lists them, with `modified` from each version's `meta.json`; `diff` compares any two; `restore` puts one back.

### 8.4 The user's state

| `op` | Members | |
| --- | --- | --- |
| `star` | `keys`, `on` | |
| `rate` | `keys`, `rating` (0 to 5; 0 clears it) | |
| `tag` | `keys`, `add`, `remove` | the user's own tags |
| `hide` | `keys`, `tags`, `on` | creator tags the user does not want to see |
| `mark` | `keys`, `color` (1 to 7; 0 clears it) | a colour mark, the user's way to group items (spec/browse.md names the colours) |
| `junk` | `keys`, `on` | items the user does not want listed: a soft delete, which removes no file |
| `markName` | `color` (1 to 7), `name` | the user's own name for a colour (`markNames`, format.md, section 8); no `keys`, it is not an item's |

`markName` keeps `name` trimmed of the spaces at either end; an empty one removes the colour's name, so that it has
its standard name again. A name of more than 32 characters (counted as code points, after trimming) is refused with
`bad-request` (not trimmed to fit), as is a `color` that is not 1 to 7 or a `name` that is not a string. Setting the name a colour has is no
change and no journal entry. Its change lists one `state` entry, `{ "member": "markName", "color", "from", "to" }`,
the names as they were and are (`""` for none), with no `key`; `undo` puts the old name back. The `changed` event
for it has `why` `"state"` and no `keys`.

The names are read in the answer of `tags` (section 7): its `markNames` is an object from a colour's number as a
string to the user's name for it, with an entry for each colour that has one, and `{}` when none has. It does not
depend on the request's `query`.

These change `library-state.json` (format.md, section 8), never a pack, and are journal entries like the writes. A key
no item has is taken as given: the state outlives packs.

### 8.5 A pack file

A write to a pack file (a `.synpack`, a `.fs1xpack`) is done on its files as on a folder's, and then the pack file is
written again whole:

- **Its files.** For the time of the write, the pack's entries under the folder it starts in, its `index.json` aside,
  are the files of a folder in `<source>/.synp-work/`, which no look lists (3.1). The write does to them what it does
  in a folder: the same paths, names, uids, history and `change.files`, each in the pack. An answer's `file` for a
  patch in it is the pack file, as a read gives it (6), never a path in the work folder.
- **Written again.** When the write is done, the pack file is made of those files as a writer makes one (format.md,
  7.2): every file of them, each `.synp` exploded, under a folder named by the pack's id, with an `index.json` made as
  `export` makes one. It keeps its name, but for `renamePack`. The work folder is then deleted.
- **Whole or nothing.** The new pack file is written under a temporary name beside it and renamed over it (8.1), so a
  reader never sees half of one. The pack file as it was goes to the trash, as a file a write replaces does.
- **One older copy.** A pack file is large, and each write replaces all of it. So the trash keeps only the copy the last
  write put there: the write deletes the copies earlier writes left of that file, whose undo then answers `gone`. What
  the user removed stays until `emptyTrash`: a pack file (`removePack`), and each patch a write took out of one, in
  `<source>/.synp-trash/<journal id>/<the pack file's name without its extension>/`.
- **The journal.** The entry keeps the pack file's own operations, the old file to the trash and the new one written,
  and the history versions the write made (8.3); `undo` turns those back, so the pack file is again byte for byte what
  it was. `change.files` lists the operations on the patches, as for a folder.
- **Across its edge.** A `move` into a pack file or out of one copies the patch, and the file outside it goes to the
  trash or is written, as in a folder; a patch moved out is a zipped `.synp`.
- **No empty folders.** A zip holds files: `createSection` in a pack file is refused with `bad-request`, and a section a
  write leaves empty is gone when the pack file is written again. A patch saved into a section that is not there makes
  it.

## 9. The journal

`library-journal.jsonl` holds a line for each entry: `{ "id", "at", "request", "change", "undoes" }`, `id` counting up
from 1, `at` an ISO 8601 time. The request is kept with each `bytes` member replaced by the SHA-256 of its bytes: what
an undo needs is in the change, the trash and the history. The newest `journal` entries are kept; older lines go, and
undoing them answers `gone`.

| `op` | Members | |
| --- | --- | --- |
| `undo` | | Undoes the newest write that is not undone, passing over the entries of undos: the files it replaced or removed come back from the trash and the history, the files it wrote go to the trash, the state goes back. It is an entry of its own, with `undoes` the entry it undid. Refused with `conflict` when a file it wrote has changed since, or a path it would put a file back at is taken |
| `redo` | | Undoes the newest undo, while nothing was written after it, so the write is done again |
| `journal` | `limit` (default 50) | `entries`: `{ id, at, op, summary, undone }`, newest first |

So `save`, `undo`, `undo` undoes the save and then the write before it; `save`, `undo`, `redo` leaves the save done.

## 10. Management

These act on many items at once. Each takes `dryRun`, answers a `change` and is one journal entry.

| `op` | Members | What it does |
| --- | --- | --- |
| `bulk` | `keys` or `query`; `set` (`creators`, `category`, …), `addTags`, `removeTags` | In a writable pack, edits each patch as `editPatch` does. In a read-only pack, tags go to the user's own (`tag`) and anything else is not done: listed in `skipped` with its reason |
| `rename` | `keys`; `names`, or `find` and `replace` (a regular expression when `regex` is true); `paths` | Renames each patch as `editPatch` with `name` does, through the adapter's `apply`. Files keep their names unless `paths` gives new ones |
| `validate` | `pack` or `keys`; `fix` | Lists `problems`, `{ key, path, problem, fix }`: a damaged file, `meta.json` problems, a missing or duplicate uid, `kind` against what the adapter sniffs, `contents` against what the adapter reads. With `fix`, writes the fixes |
| `dedupe` | `pack` or none | `groups` of items that hold the same: the same `content`, or the same `h:` key. Removes nothing |
| `import` | `pack`, `section`; `files` (`{ name, bytes }`) or `paths`; `as` (`raw` or `synp`) | Brings files in, one patch file each. `raw` puts them as they are. `synp` makes a `.synp` of each patch an adapter finds in them, named and numbered as `save` does, the original kept in its `origin`; a file no adapter claims is listed in `skipped` with `no-adapter` |
| `export` | `keys`, `items` or `pack`; `to`: `synpack` or `bank`; `kind` | `synpack`: the pack or the patches as a `.synpack` (format.md, 7.2), answered as `bytes`; a folder pack's goes with its cover, its `README.md` and its `items.json`, and no other file of its own. An index's pack is its index's files, read through its source's `read` (2), and its `index.json` lists the index's rows; a source with no `read` answers `not-found`. `bank`: the patches as one bank file through the adapter's `toBank` |

**Later versions** define `normalize` (levels), `feed`, `install`, `update` and `uninstall`. A library of this version
answers them `unsupported`. `feed`, `install` and `update` will ask a server as [download.md](download.md) says.

## 11. Adapters, analysers and services

### 11.1 Adapters

An adapter is what an app knows about one synth's data, given to the library by kind. It has an `id` and a `version`,
which change when what it reads changes, so that the library reads its files again (section 5). Every call is
optional; an op that needs a call no adapter gives is refused with `no-adapter`.

| Call | Takes | Gives |
| --- | --- | --- |
| `extensions` | | the raw extensions it reads (added to `raw`) |
| `sniff` | a file's name and bytes | whether it reads it, and its `kind` and `synth` |
| `contents` | a raw file's bytes, or a patch's payload | its items: for each, `name`, `kind`, `synth`, `category`, `categoryNative`, `program`, the generated tags it reads from the data (format.md, section 5: `feature:fseq`), the bytes its `h:` key hashes, and `loads` where more than those bytes loads it: a performance of a dump, with the dump's voices it plays |
| `split` | a patch's SysEx | the files of format.md 3.1 (`data/performance.syx`, `data/voice-1.syx` …), with `holds` |
| `apply` | a patch's payloads; `name`, `category` | the payloads with the name and category written in them, and the `name` and `category` as written (a name cut to the instrument's length, a category it has) |
| `params` | a payload | `{ path, label, value, display }` for each parameter, for `diff` |
| `toBank` | payloads of one kind | one bank file of the instrument's |
| `levels`, `applyGain` | a payload; a gain in dB | for `normalize` (a later version) |

An adapter is the app's code, under the app's licence; synp holds only the interface it implements.

### 11.2 Analysers

An adapter says what it reads in a patch. An **analyser** works out what reading does not tell, by playing the patch or
in any other way, and fills one tag key with it: the analyser of `character` gives `character:Bright`. The app gives the
function; the library finds the patches, reads them, calls it and keeps the answers.

| Member | |
| --- | --- |
| `key` | the tag key it fills |
| `version` | another one when it would answer otherwise |
| the function | takes an item: its `key`, `kind` and `synth`, and its `loads`, each a `type` and `bytes`. Gives the key's values, none where there is nothing to say |

A JSON config gives a table in place of the function, the values by the item's key:
`"analysers": [{ "key": "character", "version": "1", "values": { "u:01JF…": ["Bright"] } }]`.

| `op` | Members | What it does |
| --- | --- | --- |
| `analyse` | `query`, `limit` (default 1) | Works out, for `limit` of the items `query` finds that some analyser has not answered for yet, what the analysers say. Answers `done`, how many that were, and `left`, how many still wait |

- **Again until done.** An app asks again until `left` is 0, showing how far it is, and stops by not asking.
- **Beside the rest.** The functions are called on a thread of their own, for one request at a time, and the library
  answers other requests meanwhile.
- **Which items.** Patches, and with the query's `entries` the entries in them and in banks; not the row of a bank or of
  a file no adapter reads. Items that hold the same are one.
- **Kept** in `analysis.sqlite`, by what the item holds (its `content`, else its `h:` key, else its patch's `content` and
  its place in it) and the analyser's `key` and `version`. So the answers outlive the catalog, a copy is not worked out
  again, and a patch that changed is.
- **Listed** as generated tags. An item's values take the place of the tags of the same key that an adapter or the file
  gives; an answer with none leaves those. A `changed` event with `why: analyse` says so.
- With no analyser given, `analyse` is refused with `no-service`.

**Character.** The library brings an analyser of `character` (C++: `synp/character.h`), which needs one thing of the app:
a function that plays an item's note and gives the sound. It takes C4 at velocity 100, held for 2 seconds:

| Value | When |
| --- | --- |
| `Bright`, `Dark` | the root mean square of the sound's frequencies is 1,400 Hz or more, 400 Hz or less |
| `Fast`, `Slow` | from the first millisecond within 40 dB of the loudest, to the first within 3 dB of the loudest of the half second after it, takes 1 ms or less, 50 ms or more |

### 11.3 Services

| Service | Takes | Gives |
| --- | --- | --- |
| `fetch` | a URL | bytes: for the feed (a later version; [download.md](download.md)) |

## 12. Events

A library sends events through the binding, apart from answers:

| `event` | Members | |
| --- | --- | --- |
| `indexing` | `done`, `total` | while it looks through the sources |
| `ready` | | the first look is done |
| `changed` | `packs`, `keys`, `why` (`write`, `refresh`, `state`, `analyse`) | something a browser shows changed |
| `progress` | `id`, `done`, `total` | for a long request, by its `id` |

## 13. Bindings

**C++** (`cpp/include/synp/library.h`). Requests, answers and events are `synp::json::Value`s, whose `bytes` members
hold bytes as they are; the JSON text form, with base64, is for the command line and for bridges.

```cpp
synp::LibraryConfig config;                      // section 2; a source's index as bytes, its read as a function
config.adapters.push_back(std::make_shared<MyFs1rAdapter>());
config.analysers.push_back(synp::characterAnalyser(playNote, "my engine 1.4"));
std::string err;
auto lib = synp::Library::open(config, err);     // the library already open for config.userData, if there is one
lib->call(request, [](synp::json::Value answer) { … });   // answered on the library's thread
synp::json::Value answer = lib->callNow(request);         // waits
lib->onEvent([](const synp::json::Value& event) { … });
```

- **Threads.** The library has its own thread, on which it answers, calls `read`, the adapters and the services, and
  sends events, one for the analysers, and one that checks the catalog when it opens (2.2). `callNow` MUST NOT be called on that thread (from an answer or an event),
  where it would wait for itself. An app never calls the library from its audio thread.
- **Closing.** When the last open lets go, the requests still waiting are answered `closed`. A look through the
  sources that is under way, the library's own or a `refresh`, ends there: before the next file it would read, or in
  the middle of putting a pack's rows into the catalog, which then holds that pack as it did before. Closing waits for
  the file being read, for a write being made and for the item an analyser works on, never for the rest of the look. The
  packs the look put in stay in the catalog, the user's tags on them, and the next open reads the others; a `refresh`
  ended this way is answered `closed`.

**TypeScript** (`@synp/core/library`): the type of every request, answer and event, and a client over any transport
that carries JSON text: `client.call({ op: 'search', query })` gives a promise of the answer.

**The command line** (`synp`):

- `synp --library config.json <op> [request JSON]` answers one request.
- `synp serve --library config.json` reads one request a line from its input and writes each answer and event as a
  line, an answer with its request's `id`.

An app's bridge (a web view's native functions, an HTTP route) carries the same JSON text.

## 14. Conformance

`conformance/library/cases.json` holds cases of the shape:

```json
{ "name": "save twice writes once",
  "sources": [ { "id": "user", "root": "user", "writable": true } ],
  "tree": { "user/pads/pack.json": { "json": { "schema": 2, "id": "pads", "title": "Pads" } },
            "user/pads/Glass.synp": { "from": "../synp/voice.synp" } },
  "steps": [
    { "request": { "op": "refresh" }, "expect": { "ok": {} } },
    { "request": { "op": "save", "pack": "user/pads", "replace": "u:01JF6Y8Q4ZKQ7M0F3V9X2B5C1D", "…": "…" },
      "expect": { "ok": { "written": false } } } ] }
```

- **The tree.** A runner makes a new folder for each case, a folder in it for each source (`<folder>/<source id>`,
  given as the source's `path`) and `<folder>/userData` for `userData`, and writes the `tree`'s files, by their paths
  from `<folder>`: `json` written as JSON, `text` as UTF-8, `hex` as bytes, or `from` a file of the conformance
  vectors, by its path from `library/`.
- **The config** is the case's `sources` (a `read` folder as the case gives it, so from `<folder>`), with `"watch": 0`
  and `"test": { "now": 1765400000000, "random": "0123456789abcdef" }` unless the case gives its own. So the first uid
  a case makes is `01KC50MDG004HMASW9NF6YY093`, the second `01KC50MDG08NKRKAYDXW0J6HB7`, and today is 2025-12-10.
- **Steps.** A step's `outside` names files another program writes first, given as the `tree`'s are. Then each `request`
  is sent with `callNow`, in order, and its answer must match `expect`:
  - every member `expect` gives must be in the answer, equal, recursively; members the answer has besides are allowed;
  - an array must have as many elements as `expect`'s, each matching the one at its place in the same way;
  - an `error`'s `message` is not compared;
  - `{ "endsWith": "<text>" }` matches a string that ends with the text, a `\` read as `/`: an absolute path, such as
    `file`, by its end.
- **After a step,** `tree` names files that must be there: with `from`, `hex` or `text`, holding those bytes; with
  `json`, JSON that matches it as an answer matches `expect`; with `zip`, a zip whose entries, by their names, are
  checked in the same way, an entry given as `{ "absent": true }` being one it must not hold, and an entry's `modified`
  its date as a zip reader reads it (format.md 3.2), the library's clock being UTC's under `test`. `absent` names files
  that must not be there, and
  `treeHash: "start"` asks that the sources' files, those under `.synp-trash/` aside, be byte for byte what they were
  before the first step. Folders count only through their files.

A runner SHOULD run the cases both in the program and through `synp serve`, and SHOULD also open two libraries on one
`userData` in the same runner, the closest it comes to two processes.
