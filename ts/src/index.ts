/**
 * synp in TypeScript: patches (`.synp`), packs' indexes and the catalog, as spec/format.md and spec/catalog.md say,
 * held to `conformance/`, and a client of the library (spec/library.md). Browser-safe; `nodeSqlite.ts`, Node's own
 * SQLite as the catalog's `Sql`, and `nodeServe.ts`, a transport to `synp serve`, are imported by their own names.
 */

export * from './build';
export * from './categories';
export * from './library';
export * from './meta';
export * from './numbers';
export * from './packIndex';
export * from './query';
export * from './riff';
export * from './schema';
export { type CatalogStatement, sqlBlocks, statement } from './sql';
export * from './synp';
export * from './types';
export * from './vectors';
export * from './zip';
