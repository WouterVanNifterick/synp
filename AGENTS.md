# AGENTS.md

What a coding agent needs to work on synp.

## What this is

A patch format (`.synp`, `.synpack`), a SQLite catalog over it, and two implementations that must behave the same:
C++ in `cpp/` and TypeScript in `ts/`. `spec/` says what is right; `conformance/` checks it.

## Where things are

| Path | What |
| --- | --- |
| `spec/format.md` | Patches, packs, `meta.json`, tags, keys. Normative |
| `spec/catalog.md` | The catalog's tables and queries. Normative |
| `spec/library.md` | The library interface: JSON requests for finding, searching, saving, undo. A draft |
| `spec/browse.md` | How a browser behaves: the patch bar, quick and full forms, views, marks. A draft |
| `spec/download.md` | How a program gets packs and patches from a server. A draft, not implemented |
| `sql/` | `schema.sql` and `catalog.sql`, run as is by both implementations |
| `conformance/<area>/cases.json` | Inputs and the answers every implementation must give |
| `ts/src/` | TypeScript; `index.ts` exports everything. The reference implementation |
| `cpp/include/synp/`, `cpp/src/` | C++17 |
| `cpp/third_party/sqlite/` | SQLite 3.53.4 as released. Never edit |

## Build and test

TypeScript, Node 22.13 or later:

```sh
cd ts
npm install
npm test
```

C++, CMake 3.21 or later:

```sh
cmake -B build -S cpp -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release
```

Both must pass every case.

## Rules

- **Spec first.** A change to the format changes `spec/`, `conformance/`, `ts/` and `cpp/` together.
- **When the two disagree, the spec decides.** If the spec is silent, fix the spec before the code.
- **Generated files are not edited by hand:**
  - `ts/src/sql.gen.ts`: `npm run gen-sql` in `ts/`, after a change to `sql/`;
  - `cpp/src/unicode_tables.h`: `node tools/unicode_tables.mjs` in `cpp/`;
  - the answers in `conformance/*/cases.json`: `npm run vectors -- ../conformance` in `ts/`, after adding a case's
    input. `conformance/library/` is the exception: it is written by hand.
- **No synth maker's data.** Test SysEx is made up (`F0 7D …`).
- **Apps keep a copy** of this repository with a `SYNP.stamp`. Never edit a copy: change it here.

## Commits

Small, one line, at most about 70 characters, saying what the commit does: `Add cover image to catalog rows`.
