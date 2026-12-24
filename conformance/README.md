# Conformance cases

What every implementation of synp must answer for a set of inputs. The C++ and the TypeScript both run them all.

Each area has a `cases.json`: `{ "about": "…", "cases": [ … ] }`. Each case has a `name`, its input and `expect`.

| Area | Checks |
| --- | --- |
| `json/` | JSON written as JavaScript's `JSON.stringify` writes it |
| `tags/`, `keys/` | Tags split and joined; uids; `h:` keys |
| `meta/` | `meta.json` read and written back |
| `numbers/` | Bank and program numbers in names |
| `zip/` | Zip archives read, refused when damaged, written stored |
| `synp/` | Patches read, their loads, their content hash, written back |
| `catalog/` | The catalog's tables after building, and each query's answer |
| `library/` | The library interface: requests against a tree of files ([spec/library.md](../spec/library.md), section 14) |

## What counts as a pass

- JSON answers are compared as values, except `json/` and `meta/`'s `written`, which must match character for character.
- Problem lists: only their length counts. Refusals: any error counts; the message is not compared.
- Deflated writes: only their content hash counts, since two deflaters may pack the same entries differently.

## Where the answers come from

The inputs are written by hand. The answers are what the TypeScript gives: `npm run vectors -- ../conformance` in
`ts/` fills them in, and `git diff` shows any that changed. `library/` is the exception: it is written by hand, and
the C++ library is checked against it (`synp_library_conformance`, see [cpp/README.md](../cpp/README.md)).

Every SysEx message here is made up (`F0 7D …`). None of it comes from a synth maker's data.
