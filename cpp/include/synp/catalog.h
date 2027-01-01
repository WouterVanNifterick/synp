// SPDX-License-Identifier: MIT
// synp/catalog.h - the patch library's catalog, catalog.sqlite: packs and their items as the tables of
// spec/catalog.md (schema 8), written with synp's own SQL (sql/schema.sql and the named statements of
// sql/catalog.sql, built in), so that every implementation's catalog is made by the same statements. A host gives
// the rows: its own library's, or packs as an index.json gives them (test/conformance.cpp). query.h reads it.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

struct sqlite3;

namespace synp {

constexpr int kCatalogSchema = 8;

// An item as the catalog keeps it: a patch file, a bank, one patch of a bank, or an entry of a patch.
struct CatalogItem {
    std::string key;
    int file = 0;          // its file's place in the pack
    int entry = -1;        // its place in its file, -1 for the whole file
    int parent = -1;       // the place of the patch or bank it is in, -1 for none
    std::string name, kind, synth;
    std::vector<std::string> category;   // the shared categories, the main one first
    std::string categoryNative;
    std::vector<std::string> creators, tags;   // tags: the creator's, as written
    std::vector<std::string> generated;        // the tags a tool made: a .synp's meta.analysis.tags
    std::string group, variant;
    bool primary = false;
    int program = -1;      // -1 for none
    int flags = 0;         // CLAP's, as bits: 1 factory, 2 user, 4 demo
    bool preview = false;
    int part = -1;         // the part of its patch's sound an entry plays, from 1; -1 for none (a patch, a program)
    std::string content;   // what it holds (spec/format.md, 7.4), the same for its copies; "" for not known
    std::vector<std::string> payload;   // the types of what it loads (fs1x, sysex); empty for an entry and for not known
};

// A file of a pack. An exploded patch is one: its folder's path, format synp, its entries' sizes summed, no hash.
struct CatalogFile {
    std::string path, section, format;
    int64_t size = -1;     // -1 for none
    std::string hash;      // "" for none
    std::string content;   // a patch's content hash (synp::content), "" for a file that is no patch
};

struct CatalogPack {
    std::string slug, uid, root, path, title, vendor, owner, status, image, json = "null";
    std::vector<std::string> category, flags;
    bool writable = false;
    std::string stamp;     // what the pack lists, as one value; "" to have it worked out from the rows
    std::vector<CatalogFile> files;
    std::vector<CatalogItem> items;
};

// A catalog's rows: what writing it takes.
struct CatalogData {
    std::string builder;   // the app that made it ("FSVR 0.8.5"), in the catalog's meta
    std::string stamp;     // what it was made of, kept in meta as "stamp" when not ""; a host's own key
    std::vector<CatalogPack> packs;
};

// sql/catalog.sql's statements by name, each as the file says to run it.
const std::map<std::string, std::string>& catalogStatements();
const char* catalogSchemaSql();   // sql/schema.sql as it is
// What a pack lists, as one value: it changes when its title, a file or an item does.
std::string packStamp(const CatalogPack& p);
// The catalog's tables made in an empty database, the packs put in at places 1, 2, 3 ... in their order. False, with
// err saying why (a pack too big for its ids, an error from SQLite).
bool buildCatalog(sqlite3* db, const CatalogData& data, std::string& err);
// A catalog kept current a pack at a time (spec/library.md, section 5): its tables made in an empty database, with
// builder in its meta; a pack's rows put in at a place, or taken out by slug. Rows put in and taken out run inside
// the caller's transaction (BEGIN with PRAGMA defer_foreign_keys = ON, then COMMIT), so that a caller reads a pack's
// stamp and chooses its place in the transaction that puts it in. False, with err saying why.
bool catalogTables(sqlite3* db, const std::string& builder, std::string& err);
// Tags the caller has for the items with ids from first to before past, put in before the words that hold them are.
using CatalogTags = std::function<void(int64_t first, int64_t past)>;
// With room, the rows' ids leave room for files put in between them later (spec/catalog.md, 2.4).
bool catalogPutRows(sqlite3* db, const CatalogPack& pack, int64_t place, std::string& err, bool room = false, const CatalogTags& tags = {});
bool catalogRemoveRows(sqlite3* db, const std::string& slug, std::string& err);
// Some files of a pack changed in place (spec/catalog.md, 2.4): those at the paths gone taken out; then part's, which
// is the pack with its changed files and their items alone, in their order, and its new stamp, put in where order, the
// paths of all its files, has them. last is the run of ids put in last, kept by the caller from one call to the next;
// in gets each file's. False with err empty when there is no room between two files: the pack then has to be taken out
// and put in again. In the caller's transaction, which rolls back after a false.
struct CatalogRun {
    int64_t first = 0, last = 0;
};
bool catalogPutFiles(sqlite3* db, const CatalogPack& part, const std::vector<std::string>& gone, const std::vector<std::string>& order,
                     CatalogRun& last, std::vector<CatalogRun>& in, std::string& err, const CatalogTags& tags = {});
int64_t catalogPackSpan();   // 2^24: a pack's rows have the ids from place × this

// The stamp the catalog at path was made with; "" when there is none, it cannot be read, or its schema is another.
std::string catalogStampAt(const std::string& path);
// Makes the catalog in a file beside path, which then takes its place, so a reader never sees half of one. False,
// with err saying why, when it cannot (a pack too big for its ids, a reader holding the old one); the catalog at path
// stays as it was.
bool writeCatalog(const std::string& path, const CatalogData& data, std::string& err);

} // namespace synp
