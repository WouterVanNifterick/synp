# synp

**One patch library for synths and plug-ins.**

synp is a file format for synth patches and packs, a catalog that searches all of them at once, and code in C++ and
TypeScript to read, write and search them. Any plug-in, editor or web page can use it.

![FSVR browsing a pack through synp](docs/fsvr-browser.png)

## What it does

- **Patches.** A `.synp` file is a zip: `meta.json` says what the patch is; the rest is what the synth loads.
- **Packs.** A folder or a `.synpack` of patches, with a title, author and cover.
- **Search.** One SQLite catalog lists every patch, and every voice inside a bank, across all packs: full-text search,
  filters, tags and facets.
- **Anywhere.** C++17 for plug-ins and native apps, TypeScript for the browser and Node. One spec and one test suite
  keep the two identical.

```mermaid
flowchart LR
  app["Your app<br/>plug-in · editor · web page"] -- "search · load · save" --> synp["synp<br/>C++ or TypeScript"]
  synp --> packs[("Packs<br/>.synp · .synpack · .syx")]
  synp --> catalog[("Catalog<br/>SQLite")]
```

## A pack and a patch

```text
Greatest Pads/            a pack: a folder, or one .synpack file
├── pack.json             title, author, cover, licence
├── cover.jpg
└── Warm Pad.synp         a patch: a zip
    ├── meta.json         name, synth, kind, category, tags, creators
    ├── patch.syx         what the synth loads
    └── preview.ogg       a clip to audition (optional)
```

## Use it from C++

```cmake
add_subdirectory(synp/cpp)
target_link_libraries(my_app PRIVATE synp::synp synp::catalog)
```

```cpp
#include <synp/query.h>
#include <synp/synp.h>

std::string err;

// Read a patch: what it is, and what the synth loads.
synp::Patch patch;
if (synp::read(fileBytes, patch, err)) {
    std::cout << patch.text("name") << '\n';
    sendToSynth(synp::sysex(patch));
}

// Search every pack at once.
synp::Catalog catalog;
if (catalog.open("catalog.sqlite", err)) {
    synp::CatalogQuery query;
    query.text = "warm pad";
    for (const synp::CatalogRow& row : catalog.search(query).rows)
        std::cout << row.name << " · " << row.packTitle << '\n';
}
```

C++17 and the standard library. SQLite comes with it; to use your own, set `SYNP_SQLITE_TARGET`.
More in [cpp/](cpp/README.md).

## Use it from TypeScript

```ts
import { readFile } from 'node:fs/promises';
import { DatabaseSync } from 'node:sqlite';
import { loadsOf, readSynp, search } from '@synp/core';
import { nodeSql } from '@synp/core/nodeSqlite';

// Read a patch: what it is, and what the synth loads.
const patch = await readSynp(await readFile('Warm Pad.synp'));
console.log(patch.meta.name, patch.meta.synth, patch.meta.tags);
for (const load of loadsOf(patch))
  for (const { file } of load.files) sendToSynth(patch.entries.get(file)!);

// Search every pack at once.
const sql = nodeSql(new DatabaseSync('catalog.sqlite'));
const { rows, total } = search(sql, { text: 'warm pad' });
for (const row of rows) console.log(row.name, '·', row.packTitle);
```

No runtime dependencies. In a web page, give it sqlite-wasm instead of `node:sqlite`. More in [ts/](ts/README.md).

## What is here

| Folder | |
| --- | --- |
| [spec/](spec) | The format, the catalog, and drafts of the library interface, how a browser behaves and downloads |
| [sql/](sql) | The catalog's SQL, run as is by both implementations |
| [cpp/](cpp) | The C++17 implementation, with SQLite |
| [ts/](ts) | The TypeScript implementation, `@synp/core` |
| [conformance/](conformance) | The test cases both implementations pass |

## Status

The format and the catalog are at revision 2, and both implementations pass every test case. The library interface
([spec/library.md](spec/library.md)), which finds packs, keeps the catalog current and handles stars, saves, history and
undo, is a draft with a C++ implementation and a `synp` command line. [spec/browse.md](spec/browse.md) says how a
browser built on it behaves. [spec/download.md](spec/download.md) says how a program gets packs from a server; nothing
implements it yet.

synp is used by FS1x and [FSVR](https://github.com/WouterVanNifterick/FSVR).

## License

Code: [MIT](LICENSE). Spec and docs: [CC BY 4.0](LICENSE-spec). SQLite: public domain.
