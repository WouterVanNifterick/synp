/**
 * synp in TypeScript: patches (`.synp`), packs' indexes and the catalog, as spec/format.md and spec/catalog.md say,
 * held to `conformance/`. Browser-safe; `nodeSqlite.ts`, Node's own SQLite as the catalog's `Sql`, is imported by its
 * own name.
 */

export * from './build';
export * from './categories';
export * from './meta';
export * from './packIndex';
export * from './query';
export * from './schema';
export { type CatalogStatement, sqlBlocks, statement } from './sql';
export * from './synp';
export * from './types';
export * from './vectors';
export * from './zip';
