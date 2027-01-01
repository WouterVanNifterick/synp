# synp browser, version 1 (draft)

How a browser of synp patches behaves, so that a user finds the same things in every app that uses synp. It says what
a browser does, not how it looks: each app draws its own. Everything it shows comes from the library
([library.md](library.md)). "SHOULD" and "MAY" are used as in RFC 2119.

It follows a survey of about thirty plug-in preset browsers (2026-12): what made a patch quick to find, and what got in
the way.

## 1. The patch bar

The bar that shows the loaded patch.

- **The name** is the largest text. Below or beside it, smaller: where the patch is from (pack or bank) and its place
  ("12 of 40", from `step` with `by: 0`).
- **◀ ▶** sit side by side, to the right of the name, each at least 32 px square at 100 % scale. They are not stacked
  ▲▼, and not one on each side of the name: a hand steps both ways without moving.
- **What they step through** is the view the patch was picked from: the browser's search, filters and folder at that
  moment (`step`, library.md 7.1). A patch that was not picked from a view, or one `step` answers `not-in-view` for,
  steps through its pack or bank. At an end the button is disabled; stepping does not wrap.
- **Clicking the name** opens the quick browser (2).

## 2. Two forms

- **Quick.** Opens at once under the name, with the search focused, as tall as the window allows. Typing filters the
  list; ↑↓ move; Enter loads and closes; Esc or a click outside closes. An expand button opens the full form with the
  same search.
- **Full.** The whole window, or a large part of it: folders and views (3), the list (4) and the info panel (5).
- **Both remember.** Reopened, a form shows the same search, folder, cursor and scroll.

## 3. Folders and views

- **Folders** are the library as it is: sources, their packs, a pack's sections; a bank file and its entries. A pack or
  bank is one clear thing, with its title, cover or accent colour (format.md 7.1), creators and count. Choosing it
  shows its banner above the list.
- **Views** are virtual folders, each a query: Starred, each colour mark (6), and by category, character, feature,
  creator and synth, each value with its count (`facets`, `tags`); Junk last.
- **One click.** A folder or a view is a condition of the query; the search narrows within it. There are no nested
  popup menus: one click shows a folder's contents in the list.

## 4. The list

- **It fills its space.** No empty space beside a list that scrolls, and no fixed number of rows. Rows are dense,
  about 20 px.
- **A row** shows the star, the colour mark, the program number, the name (the largest), the category, and smaller and
  muted, the pack or bank. A list of banks shows each one's number in a narrow column of its own: `5 | Live`,
  `Int | Internal`. Hovering a number shows what MIDI selects it by: "MSB 5, program 12".
- **The mouse.** A click moves the cursor to a row and, with audition on, plays it; the loaded patch stays loaded. A
  double click loads it. An app that cannot play a patch without loading it loads on a click. A click on the star only
  changes the star.
- **Program numbers.** The library counts from 1. The list shows the number as the synth itself does: the V50's first is
  00.
- **Other synths.** A patch the app cannot play is not listed (`plays`, catalog.md 3.2) until the user turns on "Show
  other synths". It is never an error.
- **Variants** fold into their group's row (`fold`), with their count; opening the row shows them.
- **Copies** fold too: a sound that is in several banks or packs, with the same data, is one row (`fold`, catalog.md
  3.3), with its count (`copies`). Two sounds of one name and other data are two rows.
- **A sound once.** The list asks with `entries: "programs"`: a bank's programs are rows of their own, so a search
  finds a program inside a bank (`rom1a brass`), and a performance is one row, its parts' voices listed only when the
  patch is opened as a folder (`entries`).
- **Live.** The list follows each key typed; there is no search button.

## 5. Info

For the patch under the cursor (`get`):

- the name, and where it is: source › pack › section;
- where else it is, when it has copies (`copies`), each place a way to open it;
- creators;
- the description, with how to play it;
- category, the creator's tags, and apart from them the generated `character:` and `feature:` tags (format.md,
  section 5);
- controller mappings, where the patch has them;
- the riff (format.md 3.6), played by a Play button and by a key (section 8);
- the preview (`preview.ogg`, played by that key where the patch has no riff) and the image;
- created and modified.

## 6. Marking

All three are the user's (`library-state.json`): they work on read-only packs too, and `undo` takes them back.

- **One star** (`star`). An app MAY also show `rating`.
- **Colour marks** (`mark`), to group patches the user's own way: 1 red, 2 orange, 3 yellow, 4 green, 5 cyan, 6 blue,
  7 purple, drawn as a dot. Each colour is a view. The user may give each colour a name of their own (`markName`,
  kept in `markNames`, read with `tags`), so that a colour is a category of theirs: wherever an app shows a colour's
  name (a menu, a filter, a tooltip), it shows the user's name for it when there is one.
- **Junk** (`junk`): hidden everywhere until the user turns on "Show junk", where junk rows are drawn faded. Nothing
  is deleted.

## 7. Search and filters

- **The search box** takes the catalog's text (catalog.md 3.1): words, `#category`, `@synth`, `key:value`.
- **Filters** for category, character (Bright, Dark, Slow, Fast …) and feature (mono, poly, fseq, formant …), with the
  counts of `facets` and `tags`. A filter with no items left is dimmed, so the row does not move; an app that shows all
  categories in one row MAY hide the empty ones, but never the one that is chosen.
- **Similar.** Any patch offers "Similar", which shows `similar`'s rows (library.md 7.2) as a view.

## 8. Keys

| Key | Does |
| --- | --- |
| ↑ ↓ | move the cursor; with audition on, the patch under it plays |
| Enter | load |
| Space; in a plug-in Alt+A | play the patch's riff, else its preview; again, stop it |
| Esc | clear the search, then close |

A plug-in leaves Space to its host, which usually starts and stops playback with it.

An app gives ◀ and ▶ keys of its own choosing, which work outside text fields.

## 9. Versions, variants, banks and trash

- **A version** is an older state of the same patch. Save makes one by itself when something changed (library.md 8.3).
  "Versions" in a patch's menu lists them with their dates: a click plays one and changes no file (`get` with
  `version`), "Restore" makes it the patch again.
- **A variant** is another sound that belongs with this one, kept on purpose: "Save as Variant". Dropping a patch on
  another makes it a variant of that one, "Remove from Group" takes it out. An action on a closed group is on all its
  variants, and says how many; in an open group it is on one.
- **Numbers.** A bank's number and a patch's are changed from its menu, which renames the folder or the file
  (format.md 7.5).
- **Empty Trash** is a button that shows how much it frees (`emptyTrash` with `dryRun`).

## 10. What a browser does not do

- Reach a patch through nested popup menus.
- Leave empty space beside a list that scrolls.
- Put ◀ and ▶ far apart, or make them small.
- Make the user press a button to search.

## 11. What a small app may leave out

An app for one synth MAY have one form in place of two, and MAY leave out colour marks, junk, `rating`, variants,
versions, Similar, the character filters and the trash. What it leaves out does no harm: it keeps the marks, junk and
variants other apps set, hides junk, and folds variants as `fold` does. It always has the search, the star, the category
filters, where a sound is from, and undo.
