# @synp/core

synp in TypeScript, for the browser and Node.

It has no runtime dependencies: deflate is the platform's `CompressionStream`, hashes are WebCrypto's, and the catalog
runs on any SQLite with FTS5 through the four calls of `Sql` (`src/types.ts`). `@synp/core/nodeSqlite` gives Node's
`node:sqlite`; in a web page, wrap sqlite-wasm.

The package is TypeScript source: use it through a bundler (Vite, esbuild) or `tsx`.

| Module | |
| --- | --- |
| `synp.ts` | Patches: read (zip, folder, FSVR's `.fsvr`), write, content hash, loads |
| `meta.ts` | `meta.json`, tags, uids |
| `zip.ts` | Zip archives, read and written |
| `build.ts`, `query.ts` | Build a catalog; search it, with facets, tags and entries |
| `packIndex.ts` | A pack's `index.json` rows |
| `categories.ts` | The shared categories |

## Test

```sh
npm install
npm test                             # every case in ../conformance
npm run gen-sql                      # after a change to ../sql
npm run vectors -- ../conformance    # fill in the answers of new cases
```
