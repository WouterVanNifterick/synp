# Changelog

## Unreleased

- Library interface, draft revision 2: [spec/library.md](spec/library.md), with 21 hand-written cases in
  `conformance/library/`.
- SQLite 3.53.4 in `cpp/third_party/sqlite`, so a build needs no network.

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
