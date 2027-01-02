# @synp/core

synp in TypeScript, for the browser and Node.

It has no runtime dependencies: deflate is the platform's `CompressionStream`, hashes are WebCrypto's, and the catalog
runs on any SQLite with FTS5 through the four calls of `Sql` (`src/types.ts`). `@synp/core/nodeSqlite` gives Node's
`node:sqlite`; in a web page, wrap sqlite-wasm.

The package is TypeScript source: use it through a bundler (Vite, esbuild) or `tsx`.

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

| Module | |
| --- | --- |
| `synp.ts` | Patches: read (zip, folder, FSVR's XML `.fsvr`), write, content hash, loads |
| `meta.ts` | `meta.json`, tags, uids |
| `zip.ts` | Zip archives, read and written |
| `build.ts`, `query.ts` | Build a catalog; search it, with facets, tags and entries |
| `packIndex.ts` | A pack's `index.json` rows |
| `categories.ts` | The shared categories |
| `library.ts` | A client of the library: every request, answer and event typed, over HTTP or any JSON transport |
| `nodeServe.ts` | A transport to `synp serve` (the C++ library's command line), for Node |

```ts
import { LibraryClient, httpTransport } from '@synp/core';

const library = new LibraryClient(httpTransport('/@library/call'));
const { rows } = await library.call({ op: 'search', query: { text: 'warm pad' } });
const next = await library.call({ op: 'step', query: { text: 'warm pad' }, key: rows[0].key });
```

## Test

```sh
npm install
npm test                             # every case in ../conformance; SYNP_CLI=<synp> also talks to synp serve
npm run gen-sql                      # after a change to ../sql
npm run vectors -- ../conformance    # fill in the answers of new cases
```
