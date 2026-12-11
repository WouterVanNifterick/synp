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
