// SPDX-License-Identifier: MIT
// synp/query.h - the catalog's questions (spec/catalog.md, section 3): a search box's text and the facets chosen,
// as one set of conditions on the items; a page of rows under them, the variants of a group folded into one row;
// how many rows each facet's values would give; and the reads a list needs beside them (section 3.5).
//
// The text: words, each the start of a word of the name, the tags, the creators, the pack, the section or the group,
// all of them required; #<category> (a shared category or the synth's own); @<synth>; kind:, synth:, pack:,
// creator:, cat: or category:; tag:<tag> and mytag:<tag>, the creator's tags and the user's; any other
// <key>:<value>, a tag of any source. It is cut and lowered as JavaScript does (src/unicode_tables.h).
//
// Text a column may hold as NULL reads as "" here, and a number as -1.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

struct sqlite3;

namespace synp {

struct CatalogQuery {
    std::string text;                                // the search box's
    std::string kind, synth;                         // "" for any
    std::string category;                            // a shared category or a synth's own; "" for any
    std::string pack;                                // a pack's slug; "" for any
    std::string root;                                // only packs of this root: packs, added, library, user
    std::vector<std::string> tags;                   // tags each row must have, as written, of any source
    std::vector<std::string> tagWords;               // tag keys whose values the text's words are looked for in too
    // The order of the rows (spec/catalog.md, 3.3): name, category, creator, kind, synth, pack or tag:<key>, a - before it for the other way round.
    std::vector<std::string> sort;
    bool entries = false;                            // entries inside patches too, not only patches
    // With entries, only those that are programs of their own (a query's entries: "programs"): none of a patch that
    // holds an entry with a part, which is one sound.
    bool programs = false;
    // What the app can play: payload types, alone ("fs1x") or with a synth ("sysex:fs1r"); none for every patch.
    std::optional<std::vector<std::string>> plays;
    std::optional<std::vector<std::string>> keys;    // only these keys (the starred ones); none for any
    // Only these items, by id: a library's own choice, such as every copy of a starred h: key, where keys gives one.
    std::optional<std::vector<int64_t>> ids;
    // None of these items, by id: those a library leaves out, such as the user's junk.
    std::optional<std::vector<int64_t>> notIds;
};

// What the text says, sorted into words and conditions. A tag is [source, key, value], source creator, user or any.
struct ParsedText {
    std::vector<std::string> words, categories, synths, kinds, packs, creators;
    std::vector<std::vector<std::string>> tags;
};
ParsedText parseText(const std::string& text);

// Whether a query can be sorted by this.
bool sortable(const std::string& by);

// Creator counts each creator of an item, a line of items.creators each (spec/library.md, section 7).
enum class Facet { Kind, Synth, Category, CategoryNative, Pack, Creator };

// A row as a list shows it: an item, with its pack's and its file's columns (sql/catalog.sql, "rows").
struct CatalogRow {
    int64_t id = 0;
    std::string key;           // its own, or for an entry that keeps none its patch's key and #<entry>
    std::string pack, packTitle, root, packPath;
    std::string file;          // its file's path in the pack
    int64_t entry = -1;
    std::string parent;        // the key of the patch or bank it is in
    std::string section, name, kind, synth;
    std::vector<std::string> category;
    std::string categoryNative;
    std::vector<std::string> creators;
    std::string group, variant;
    bool primary = false;
    int64_t program = -1;
    int flags = 0;
    bool preview = false;
    int64_t part = -1;         // the part of its patch's sound an entry plays, from 1
    int64_t variants = 1;      // its group's count, whether it is the group's head or not
    std::string content;       // what it holds (spec/catalog.md, section 1); "" for not known
    int64_t copies = 1;        // the items that hold what it holds, itself among them, matched or not
    std::vector<std::string> payload;   // the types of what it loads (fs1x, sysex); empty for not known
};

struct Page {
    std::vector<CatalogRow> rows;
    int64_t total = 0;         // how many rows the query gives in all, a folded group counted once
};

struct PageOptions {
    int64_t offset = 0;
    int64_t limit = 100;       // at most 10,000
    bool fold = true;
};

struct FacetCount {
    std::string value;
    int64_t count = 0;
};

struct TagCount {
    std::string source, key, value;
    int64_t count = 0;
};

// A pack as a list of packs shows it (sql/catalog.sql, "list_packs").
struct PackListing {
    int64_t place = 0;
    std::string slug, title, root, owner;
    int64_t items = 0;
    std::string image, path;
};

// A catalog to ask: one opened here, read only, or a connection the host holds and closes itself. Every question
// answers nothing when SQLite fails, and error() says why; the next one that runs clears it.
class Catalog {
public:
    Catalog() = default;
    explicit Catalog(sqlite3* db) : db_(db) {}
    ~Catalog();
    Catalog(const Catalog&) = delete;
    Catalog& operator=(const Catalog&) = delete;

    bool open(const std::string& path, std::string& err);
    void close();
    sqlite3* db() const { return db_; }
    const std::string& error() const { return error_; }

    // The ids of the keys the catalog has, in the order given: a key as an item keeps it, else <patch key>#<n> as
    // the entry n of that patch that keeps no key of its own. A key the catalog lacks gives nothing.
    std::vector<int64_t> idsOfKeys(const std::vector<std::string>& keys);
    // The ids a query gives, in ascending order. Folded, a group whose items match gives one: its head when the head
    // matches, else the least of its items that does; then rows that hold the same are one (copiesInto).
    std::vector<int64_t> hitsOf(const CatalogQuery& query, bool fold = true);
    // The same ids in the order search gives them: the query's sort, else the rows named by its text first
    // (spec/catalog.md, 3.3).
    std::vector<int64_t> resultsOf(const CatalogQuery& query, bool fold = true);
    // Where each of these rows, in ascending order, goes when rows that hold the same are one (spec/catalog.md, 3.3):
    // itself when it stays, else the row it folds into, which is among them.
    std::vector<int64_t> copiesInto(const std::vector<int64_t>& rows);
    // The rows of these ids, in the order given; an id the catalog lacks gives nothing.
    std::vector<CatalogRow> rowsOf(const std::vector<int64_t>& ids);
    // A page of the rows a query gives, and how many it gives in all.
    Page search(const CatalogQuery& query, const PageOptions& page = {});
    // The patches of a group, in id order.
    std::vector<CatalogRow> groupItems(const std::string& pack, const std::string& group);
    // The entries of a patch, in id order.
    std::vector<CatalogRow> entriesOf(const std::string& key);
    // The items that hold what the key's item holds, in id order, itself among them; none for a key it lacks.
    std::vector<CatalogRow> copiesOf(const std::string& key);
    // How many items each value of a facet has under the query, the facet's own choice left out; most first, then
    // by value.
    std::vector<FacetCount> facetCounts(const CatalogQuery& query, Facet facet);
    // The tags of the items a query gives, with how many items have each; most first, then by key and value.
    std::vector<TagCount> tagCounts(const CatalogQuery& query, int limit = 200);
    std::vector<PackListing> listPacks();
    std::vector<std::pair<std::string, std::string>> packStamps();   // each pack's slug and stamp

private:
    void sortHits(std::vector<int64_t>& hits, const std::vector<std::string>& sort);
    sqlite3* db_ = nullptr;
    bool owned_ = false;
    std::string error_;
};

} // namespace synp
