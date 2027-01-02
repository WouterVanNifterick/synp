# synp catalog, schema 8

The catalog is one SQLite database, `catalog.sqlite`, of every pack's patches and entries. It is made from the packs'
indexes ([format.md](format.md), section 7.4) and is never edited by hand or committed: delete it and it is made again
from the same packs. An app may put a pack in, or take one out, while it runs.

Every implementation runs the same SQL:

- [`sql/schema.sql`](../sql/schema.sql) makes the tables;
- [`sql/catalog.sql`](../sql/catalog.sql) holds the fixed statements, by name.

The database needs SQLite with FTS5 and the JSON functions (3.38 or later).

## 1. Tables

| Table | Holds |
| --- | --- |
| `meta` | `schema` (`8`) and `builder` (which app and version made it); an implementation MAY keep keys of its own there (FSVR keeps `stamp`), which other readers ignore |
| `packs` | one row per pack; its manifest as read in `json` |
| `files` | one row per file of a pack; `hash` is its SHA-256, `content` a patch's content hash (format.md, 3.5) |
| `items` | one row per patch and per entry |
| `tags` | one row per tag of an item: `source` is `creator`, `generated` or `user`; `key` is `''` for a plain tag |
| `links` | links between items |
| `items_words` (a view) | the words a search finds an item by |
| `items_fts` (FTS5) | the index of those words, keeping no text |
| `items_grams` (FTS5) | the index of every three characters in a row of those words (its trigrams), keeping no text |

**Ids.**
- A pack's id is its place among the packs, from 1.
- A file's id and an item's id are the pack's id × 2^24 plus a number under 2^24 that rises with their place in the
  pack. A catalog built in one go has the place itself, from 0. One that is kept current MAY leave room between the
  numbers, for files put in later (2.4).

So the items' ids are the order a list shows them in, and a pack's rows are one range of ids. A pack holds fewer than
2^24 files and fewer than 2^24 items.

**Lists in one column.** `packs.category`, `items.category` and `items.creators` hold arrays as text, one value per
line (`\n` between them), the first first. An empty list is NULL.

**Left out.**
- **An entry's key.** When an entry's key is its patch's key followed by `#<entry>`, the entry keeps no key of its own:
  `items.key` is NULL.
- **A head of one's own.** An item that stands for itself in a folded list has no `head`.
- **The section** is the file's (`files.section`), taken from the first item of that file.

**The packs' columns.** `flags` holds CLAP's flags as bits: 1 factory, 2 user, 4 demo. `writable` is 0 or 1. `root` is
where the pack sits: `packs`, `added`, `library` or `user`. `path` is its folder under that root, with `/` between
parts.

**An item's content.** `items.content` says what an item holds (format.md, 7.4): the index row's `content`, else, for
a patch, its file's content hash (`files.content`), else NULL. Items with the same content hold the same data, so a
folded list shows them once (3.3), wherever they are.

**An entry's part.** `items.part` is the part of its patch's sound an entry plays, from 1, as the patch's `contents` or
its index row gives it (format.md, sections 4 and 7.4). It is NULL for a patch, for a bank's program, and wherever the
value is not a whole number from 1.

**What loads.** `items.payload` lists the types of what an item loads, a line each: the index row's `payload`; else, for
an entry, its patch's; else, for a file that is no `.synp` or `.fsvr`, its `format`, with `syx` as `sysex`; else NULL,
not known.

**A program number.** `items.program` is the item's number in its bank, from 1 (format.md, 7.5): the index row's
`program`, else, for a `.synp`, the number its file name gives, or its place among the pack's `.synp` patches of its
kind where none of the pack's has one.

## 2. Building

### 2.1 A new catalog

Run `schema.sql` on an empty database, then `meta_put` twice: `('schema', '8')` and `('builder', <who>)`. Then put each
pack in, in order, at places 1, 2, 3 …

### 2.2 Putting a pack in

`putPack(pack, place)`. The input is a pack as `conformance/catalog/packs.json` holds them, the shape an `index.json`
gives:

1. **Check the place.** `place` must be a whole number from 1 with `place × 2^24` at most 2^53 − 1, and the pack must
   hold fewer than 2^24 files and items. Otherwise refuse.
2. **Take out** any pack of the same slug (2.3).
3. **Refuse a taken place.** If `pack_slug_at(place)` gives a slug, another pack is there: refuse.
4. **Work out the heads.** The members of a group are its items with a `group` and no `entry`, in pack order.
   - The group's head is the first member marked `primary`, else the first member.
   - Every other member's `head` is the head's id.
   - The head's `variants` is the number of members when there are more than one, else NULL.
5. **Work out the program numbers** of the `.synp` patches that have no `program` (section 1).
6. **In one transaction**, with `PRAGMA defer_foreign_keys = ON`, since a variant may come before its head:
   1. `put_pack` with the pack's columns:
      - `category` as lines;
      - `flags` as bits;
      - `items` is the number of items;
      - `json` is the pack's manifest as JSON (`null` for none).
   2. `put_file` for each file, at id `first + place in files`.
   3. `put_item` for each item, at id `first + place in items`:
      - `file` and `parent` become ids;
      - `key` is NULL as in section 1;
      - the lists become lines;
      - `is_primary` and `preview` are 0 or 1;
      - `part` is the item's when it is a whole number from 1, else NULL (section 1);
      - `content` is the item's when it is a string that is not empty; else, for an item with no `entry`, its file's
        `content` when that is one; else NULL (section 1);
      - `payload` is as section 1 says.
   4. `put_tag` for each of its creator tags, split as format.md section 5 splits them, with source `creator`; then
      for each of its generated tags, with source `generated`.
   5. `put_words(first, past)` and `put_grams(first, past)`.

   `first` is `place × 2^24`; `past` is `(place + 1) × 2^24`.

If anything fails, roll back.

### 2.3 Taking a pack out

`removePack(slug)`. If `pack_id(slug)` gives nothing, do nothing. Otherwise, in one transaction:

1. `remove_words(first, past)` and `remove_grams(first, past)`, **before** the rows the words come from are deleted;
2. `remove_tags`, `remove_links`, `remove_items` and `remove_files`, each on `(first, past)`;
3. `remove_pack(id)`.

SQLite checks, for each row it deletes, that no row still names it (`REFERENCES`). So each statement of step 2 needs
an index on the columns that name its rows, or it reads a whole table for every row it deletes: `tags_item`,
`links_item`, `items_parent`, `items_variants` and, from schema 6, `items_file`. Before that, `remove_files` read
every item of the catalog once for each file of the pack. `remove_pack` deletes one row, and reads `files` and
`items` once to check it.

### 2.4 Changing some files of a pack

A catalog that is kept current MAY put in again only the files of a pack that changed, in one transaction with
`PRAGMA defer_foreign_keys = ON`, so that a file saved in a pack of 10,000 costs about what it costs in a small one.
The rows are then those that taking the pack out and putting it in again would give, but for the numbers of their ids:

1. Take out the rows of each file that is gone or changed: 2.3's statements on the range of ids of the file's items,
   and `remove_files` on the file's.
2. Put in the rows of each file that is new or changed, as 2.2 does, at ids between those of the files before and after
   it. Where there is no room for them, take the whole pack out and put it in again, with room between its files.
3. Work out again the heads of the groups that items left or joined, and the program numbers that follow from the other
   patches of the pack (section 1).
4. Give the pack its new `stamp` and its number of `items`.

### 2.5 The user's tags

An item's words hold the user's tags (3.2), so to give an item other ones, in one transaction:

1. `remove_words(id, id + 1)` and `remove_grams(id, id + 1)`;
2. delete its rows of `tags` with source `user`, and put in the new ones;
3. `put_words(id, id + 1)` and `put_grams(id, id + 1)`.

### 2.6 Finishing

A builder MAY run `optimize` once all packs are in. A builder that writes a file SHOULD write it under a temporary
name and rename it into place.

## 3. Queries

A query is the text of a search box and the facets chosen:

| Member | |
| --- | --- |
| `text` | the search box's text (3.1) |
| `kind`, `synth`, `category`, `pack` | a facet's value; `category` is a shared category or a synth's own; `pack` is a slug |
| `root` | only packs of this root |
| `tags` | tags each row must have, as written (`character:Warm`, `stab`), of any source |
| `tagWords` | tag keys, such as `["insertion", "reverb"]`: a word of the text may be in the value of such a tag too (3.2) |
| `sort` | what the rows are sorted by, the first first (3.3) |
| `plays` | what the app can play: payload types, each alone (`fs1x`) or with a synth (`sysex:fs1r`). Without it, patches for every synth |
| `entries` | list entries too, not only patches: `true` every entry; `"programs"` the entries that are programs of their own, not the parts of one sound (3.2) |
| `keys` | only these keys (the starred ones) |

### 3.1 The text

The text is cut into tokens, from the left: a run of characters between two double quotes (`"…"`), or else a run of
characters that are not space. Space is what JavaScript's `\s` matches: Unicode's White_Space, and U+FEFF. One double
quote at the start of a token and one at its end are dropped, so quotes keep a value with spaces in one token; a quote
inside a token (`glass"pad`) is part of it, and an unclosed quote begins a token of non-space characters as any other
character does. Each token is then taken by the first rule that fits:

| Token | Means |
| --- | --- |
| `#<c>` (not quoted) | category `c` |
| `@<s>` (not quoted) | synth `s`, in lower case |
| `<key>:<value>`, with the colon neither first nor last | `kind:` (value in lower case), `synth:` (value in lower case), `pack:`, `creator:`, `cat:` or `category:`; `tag:<t>` a creator tag; `mytag:<t>` a user tag; any other key, a tag of any source |
| anything else | words: the token cut at every character that is neither a letter nor a number |

A tag given as `<key>:<value>` has its key in lower case.

- **Letters and numbers.** Unicode's general categories L and N (JavaScript's `\p{L}` and `\p{N}`), as Unicode 16.0
  has them: `²`, `½` and `Ⅻ` are numbers.
- **Lower case.** Unicode's full default lower-casing, JavaScript's `toLowerCase`, with its rule for a final sigma: `İ`
  gives `i̇`, and a `Σ` that ends a word gives `ς`.
- **The query's own members.** `kind` and `synth` are taken as given, not lower-cased. The keys of the tags in `tags`
  are lower-cased as the text's are.

### 3.2 Conditions

All conditions must hold:

| Condition | Holds when |
| --- | --- |
| **Patches only** | `entry IS NULL`, unless `entries` is set |
| **Programs**, with `entries: "programs"` | the item is a patch, or its patch has no entry with a `part`. A patch whose entries have parts is one sound: none of its entries is a row, neither the voices of its parts nor what else it holds with them (an FS1R performance's sequence). A bank's entries have none, and stay rows of their own |
| **Words**, patches only | for each word, the item's id is among the ids that word gives (below) |
| **Words**, with `entries` (`true` or `"programs"`) | for each word, the item or its parent is among the ids that word gives. So `rom1a brass` gives the brass voices of the bank ROM1A |
| **Kind, synth** | each kind from the text and the query's `kind` equals `items.kind`; likewise for synth |
| **Category** | for each category, `category_native` equals it (case ignored), or one of the item's category lines does (case ignored) |
| **Pack** | for each pack, the item is in the pack of that slug |
| **Root** | the item's pack has that root |
| **Creator** | for each creator, it is a part of the item's creators text (case ignored) |
| **Tag** | for each tag, the item has a tag of that key with that value (value case ignored), of the source asked for, or of any source |
| **Plays** | one of the query's `plays` is one of the item's payload types, and its synth, if it names one, is the item's. An item whose `payload` is NULL holds too: it is not known that the app cannot play it |
| **Keys** | the item's id is among the ids of the keys (3.5) |

**An item's words** are `items_words`: its name, its creators and its group; for a patch, its pack's title and its
section; its category lines and `category_native`; its tags, the value of a generated one and the key and value of a
creator's or a user's. So `warm` finds what was measured as `character:Warm`, `pad` a sound of category SynPad, and a
word of the user's own tags what they put it on.

**The ids a word gives.** A word is a part of the item's words wherever it stands, or the start of one of them when
it is short:

- **Three characters or more** (code points, as the word is after lower-casing): `grams_matching` for the word quoted,
  `"gui"`. So `gui` finds PickGuitar and Guiro, and `itar` finds 12stGuitar. A word of three characters or more is
  never searched as the start of a word alone.
- **One or two characters**: `words_matching` for the word quoted and searched as a prefix, `"ep"*`, as a word's start.
  So `ep` finds EP Soft and not Deep.

With `tagWords`, a word also gives the ids of the items that have a tag of one of those keys, of any source, whose
value holds the word anywhere or, for a word of one or two characters, holds it at its start or after a character that
is neither `0` to `9` nor `A` to `Z`. Each word is looked for on its own, so `flanger hall` finds an item tagged
`insertion:Flanger` and `reverb:Hall1`. The keys are lower-cased as the text's are, and case is ignored as SQLite does
(below).

A `"` inside a word is doubled; the text's rules (3.1) leave none in one. Both indexes fold case and drop diacritics
(`unicode61` with `remove_diacritics 2`, `trigram` with `remove_diacritics 1`), so `cafe` finds Café.

**Case ignored** is SQLite's: `lower()` and `COLLATE NOCASE`, which fold A to Z and nothing else. So `Émile` does not
match `émile`, in either implementation.

### 3.3 Results and the fold

A query's results are ids: first those of the rows named by the text, then the others, each in ascending order; or, with
`sort`, in the order it gives.

- **Sorted.** `sort` lists what to sort by: `name`, `category` (the first), `creator` (the first), `kind`, `synth`,
  `pack` (its title), or `tag:<key>`, the value of the row's first tag of that key, of any source. A `-` before one
  sorts it the other way round. Rows alike in the first are sorted by the second and so on, and rows alike in all of
  them are in ascending order of id. Values compare as names do (format.md, 7.5: 2 before 10, either case), except that
  nothing is taken off as an extension and values that differ only in case or in leading zeros are alike. A row without
  a value comes after those with one, either way round. Anything else in `sort` is passed over. The sort is of the rows
  the fold below leaves, so it does not change which they are.

- **Named by the text.** The text has words (3.1), and the words of the row's name, cut as the text's are, are the same
  words in the same order, all in lower case. So `m-opera` and `M Opera` both give the voice M-Opera before Opera
  Mix. The text's categories, synths and tags do not count (`M-Opera @dx7`), a letter's diacritics do (`cafe` finds Café
  and does not name it), and a name that holds more than the words is one of the others.
- **The row's own name** counts, as the list shows it: not its patch's or its pack's, nor that of a member or a copy the
  fold below leaves out. So the order says nothing of which rows there are, and `total` is the same.

Which rows there are:

- **Unfolded.** Every item that meets the conditions, once.
- **Folded** (the default). A group whose items match gives one row:
  - its head when the head matches;
  - otherwise the matching member with the least id.

  An item with no head and no group stands for itself. So a row is always an item the query asked for: under `@dx7`,
  the DX7 variant of a group whose primary is an FS1R patch.

  Then rows whose items have the same `content` (not NULL) are one, since they hold the same data:
  - a row of a group, one whose item has a `head` or `variants`, always stays, so that its variants stay in reach;
  - every other row with the content of such a row goes;
  - of the rows with a content that no such row has, the one with the least id stays and the others go.

  So a voice that is in five banks is one row, the first bank's, and the voice of the same name with other data in a
  sixth bank is a row of its own.

`total` is the number of results. A page is `offset` and `limit` (at most 10,000) into them. A row's columns are those
of the `rows` fragment, read for the page's ids. Its `copies` is the number of items in the catalog with its content,
itself among them, whether the query matches them or not; 1 when its content is NULL.

### 3.4 Facets and tags

- **Facets.** A facet counts, for each of its values, the items that meet every condition except the facet's own:
  `GROUP BY` the value, most first, then by value.
  - `kind` and `synth` count their column.
  - `category` counts an item once under each of its category lines, so that its counts can add up to more than the
    items: a pad that is also a lead is found by both, and counted by both.
  - `categoryNative` counts `category_native`, the synth's own category as written (an FS1R's `Gt`). Its own
    condition is the category's, as `category`'s is, since a query's `category` matches either (3.2).
  - `pack` counts the pack's slug.

  NULL values are not counted.
- **Tag counts.** These count the distinct items for each `(source, key, value)` among the items that meet every
  condition: most first, then by key and value, at most a limit (200 unless asked).

### 3.5 Other reads

| Read | Gives |
| --- | --- |
| `idsOfKeys(keys)` | the ids of the keys the catalog has, in the order given. A key is first looked up as an item's own key; otherwise `<patch key>#<n>` is the entry `n` of that patch that keeps no key of its own. `n` is decimal digits, leading zeros allowed: `#01` is entry 1 |
| `groupItems(pack, group)` | the patches of a group, in id order |
| `entriesOf(key)` | the entries of a patch, in id order |
| `copiesOf(key)` | the items with the content of the key's item, in id order, itself among them; only itself when its content is NULL; none for a key the catalog lacks |
| `listPacks` | the packs in id order (`list_packs`) |
| `packStamps` | each pack's slug and stamp, in id order (`pack_stamps`) |

## 4. Conformance

`conformance/catalog/` holds packs, the catalog built from them, and queries with their results. An implementation
builds the catalog from `packs.json` and MUST give the same table rows and the same answer to every query.

Both implementations also ask SQLite for its plan of each statement of 2.3's step 2 (`EXPLAIN QUERY PLAN`), which
MUST read no table from end to end.
