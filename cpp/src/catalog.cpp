// SPDX-License-Identifier: MIT
// synp/catalog.cpp - the catalog built: its tables made and each pack put in (spec/catalog.md, section 2).
#include "synp/catalog.h"
#include "synp/synp.h"
#include "synp_sql.h"   // sql/schema.sql and sql/catalog.sql, put in by the build (CMakeLists.txt)
#include <sqlite3.h>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace synp {

namespace fs = std::filesystem;

namespace {

// A pack's place times this is the first id of its files and of its items: a pack holds fewer of either.
constexpr int64_t kPackSpan = int64_t(1) << 24;
constexpr int64_t kMostStep = 4096;   // the widest room left between two items
constexpr int64_t kMostId = (int64_t(1) << 53) - 1;   // the largest id a JavaScript number holds exactly

using Row = CatalogItem;
using FileRow = CatalogFile;
using Pack = CatalogPack;

int flagBits(const std::vector<std::string>& flags) {
    int bits = 0;
    for (auto& f : flags) bits |= f == "factory" ? 1 : f == "user" ? 2 : f == "demo" ? 4 : 0;
    return bits;
}

// A list as the catalog keeps it in one column: a value a line, the first first; "" (NULL) for none.
std::string lines(const std::vector<std::string>& values) {
    std::string out;
    for (size_t k = 0; k < values.size(); ++k) out += (k ? "\n" : "") + values[k];
    return out;
}

// catalog.sql cut into its statements: each runs from its "-- name:" line to the next, less its lines that start
// with "--" and the ";" at its end. The comment before the first name is the file's own.
std::map<std::string, std::string> statementsOf(const std::string& text) {
    std::map<std::string, std::string> out;
    std::string name, body;
    auto done = [&] {
        if (name.empty()) return;
        while (!body.empty() && (body.back() == '\n' || body.back() == ' ' || body.back() == '\t')) body.pop_back();
        if (!body.empty() && body.back() == ';') body.pop_back();
        out[name] = body;
    };
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("-- name:", 0) == 0) {
            done();
            name = line.substr(8);
            name.erase(0, name.find_first_not_of(" \t"));
            name.erase(name.find_last_not_of(" \t") + 1);
            body.clear();
        } else if (!name.empty() && line.rfind("--", 0) != 0) {
            body += line + "\n";
        }
    }
    done();
    return out;
}

class Statement {
public:
    Statement(sqlite3* db, const std::string& sql) {
        if (sqlite3_prepare_v2(db, sql.c_str(), (int)sql.size(), &s_, nullptr) != SQLITE_OK) s_ = nullptr;
    }
    ~Statement() { sqlite3_finalize(s_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    bool ok() const { return s_ != nullptr; }
    Statement& text(const std::string& v) {
        sqlite3_bind_text(s_, ++k_, v.data(), (int)v.size(), SQLITE_TRANSIENT);
        return *this;
    }
    Statement& textOrNull(const std::string& v) { return v.empty() ? null() : text(v); }
    Statement& number(int64_t v) {
        sqlite3_bind_int64(s_, ++k_, v);
        return *this;
    }
    Statement& numberOrNull(int64_t v, bool none) { return none ? null() : number(v); }
    Statement& null() {
        sqlite3_bind_null(s_, ++k_);
        return *this;
    }
    bool run() {
        const int rc = sqlite3_step(s_);
        sqlite3_reset(s_);
        sqlite3_clear_bindings(s_);
        k_ = 0;
        return rc == SQLITE_DONE;
    }
    // The next row, its columns read by number and string; false when done.
    bool row() { return sqlite3_step(s_) == SQLITE_ROW; }
    int64_t i64(int col) const { return sqlite3_column_int64(s_, col); }
    bool isNull(int col) const { return sqlite3_column_type(s_, col) == SQLITE_NULL; }
    std::string str(int col) const {
        const unsigned char* t = sqlite3_column_text(s_, col);
        return t ? std::string((const char*)t, (size_t)sqlite3_column_bytes(s_, col)) : std::string();
    }
    Statement& again() {
        sqlite3_reset(s_);
        sqlite3_clear_bindings(s_);
        k_ = 0;
        return *this;
    }
    // The first column of the first row, "" for none; the statement is then done.
    std::string first() {
        std::string out;
        if (sqlite3_step(s_) == SQLITE_ROW)
            if (const unsigned char* t = sqlite3_column_text(s_, 0)) out = (const char*)t;
        sqlite3_reset(s_);
        return out;
    }
private:
    sqlite3_stmt* s_ = nullptr;
    int k_ = 0;
};

bool exec(sqlite3* db, const std::string& sql, std::string& err) {
    char* why = nullptr;
    if (sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &why) == SQLITE_OK) return true;
    err = why ? why : sqlite3_errmsg(db);
    sqlite3_free(why);
    return false;
}

// Where each patch of a pack stands in a folded list: the patch its group shows (its primary, else its first) and,
// on that one, how many patches the group has when more than one. A patch of no group stands for itself.
void headsOf(const std::vector<Row>& items, std::vector<int>& head, std::vector<int>& variants) {
    head.assign(items.size(), -1);
    variants.assign(items.size(), 0);
    std::map<std::string, std::vector<int>> groups;
    std::vector<const std::vector<int>*> order;
    for (int at = 0; at < (int)items.size(); ++at) {
        if (items[(size_t)at].group.empty() || items[(size_t)at].entry >= 0) continue;
        auto& members = groups[items[(size_t)at].group];
        if (members.empty()) order.push_back(&members);
        members.push_back(at);
    }
    for (const auto* members : order) {
        int first = members->front();
        for (int at : *members)
            if (items[(size_t)at].primary) {
                first = at;
                break;
            }
        for (int at : *members)
            if (at != first) head[(size_t)at] = first;
        if (members->size() > 1) variants[(size_t)first] = (int)members->size();
    }
}

// The program numbers of a pack's items (spec/catalog.md, section 1): their own, else a .synp's from the files' names.
std::vector<int> programsOf(const Pack& p) {
    std::vector<int> out;
    std::vector<size_t> at;
    std::vector<std::pair<std::string, std::string>> patches;
    for (auto& r : p.items) {
        out.push_back(r.program);
        if (r.entry >= 0 || r.program >= 0 || r.file < 0 || (size_t)r.file >= p.files.size() || p.files[(size_t)r.file].format != "synp") continue;
        at.push_back(out.size() - 1);
        patches.push_back({p.files[(size_t)r.file].path, r.kind});
    }
    const std::vector<int> numbers = programNumbers(patches);
    for (size_t k = 0; k < at.size(); ++k) out[at[k]] = numbers[k];
    return out;
}

// The types of what an item loads, a line each: its own, its patch's, else its raw file's format; "" for not known.
std::string payloadOf(const Pack& p, const Row& r) {
    const Row& of = r.payload.empty() && r.parent >= 0 && (size_t)r.parent < p.items.size() ? p.items[(size_t)r.parent] : r;
    if (!of.payload.empty()) return lines(of.payload);
    const std::string format = r.file >= 0 && (size_t)r.file < p.files.size() ? p.files[(size_t)r.file].format : "";
    return format == "synp" || format == "fsvr" ? "" : format == "syx" ? "sysex" : format;
}

// The statements a builder runs, prepared once for every pack.
struct Builder {
    Statement pack, file, item, tag, words, grams;
    explicit Builder(sqlite3* db)
        : pack(db, catalogStatements().at("put_pack")), file(db, catalogStatements().at("put_file")),
          item(db, catalogStatements().at("put_item")), tag(db, catalogStatements().at("put_tag")),
          words(db, catalogStatements().at("put_words")), grams(db, catalogStatements().at("put_grams")) {}
    bool ok() const { return pack.ok() && file.ok() && item.ok() && tag.ok() && words.ok() && grams.ok(); }
};

// One item's row and its tags at an id: its file's and its parent's ids (0 for none), and where it stands in its group.
bool putItem(Builder& put, const Pack& p, const Row& r, int64_t place, int64_t id, int64_t file, int64_t parent, int64_t head, int variants,
             int program) {
    // An entry keyed as its patch and its place in it is found by those, and keeps no key of its own.
    const bool derived = r.parent >= 0 && r.entry >= 0 && (size_t)r.parent < p.items.size() &&
                         r.key == p.items[(size_t)r.parent].key + "#" + std::to_string(r.entry);
    if (derived) put.item.number(id).null();
    else put.item.number(id).text(r.key);
    put.item.number(place).number(file).numberOrNull(r.entry, r.entry < 0).numberOrNull(parent, parent == 0).numberOrNull(head, head == 0)
        .numberOrNull(variants, variants == 0).text(r.name).text(r.kind).textOrNull(r.synth)
        .textOrNull(lines(r.category)).textOrNull(r.categoryNative).textOrNull(lines(r.creators)).textOrNull(r.group)
        .textOrNull(r.variant).number(r.primary ? 1 : 0).numberOrNull(program, program < 0).number(r.flags)
        .number(r.preview ? 1 : 0).numberOrNull(r.part, r.part < 1);
    // What it holds: its own content, else a patch's file's content hash, else none (spec/catalog.md, section 1).
    const bool ownFile = r.entry < 0 && r.file >= 0 && (size_t)r.file < p.files.size();
    put.item.textOrNull(!r.content.empty() ? r.content : ownFile ? p.files[(size_t)r.file].content : std::string())
        .textOrNull(payloadOf(p, r));
    if (!put.item.run()) return false;
    const std::pair<const char*, const std::vector<std::string>*> sources[] = {{"creator", &r.tags}, {"generated", &r.generated}};
    for (const auto& source : sources)
        for (auto& tag : *source.second) {
            const Tag t = parseTag(tag);
            if (!put.tag.number(id).text(source.first).text(t.key).text(t.value).run()) return false;
        }
    return true;
}

bool putFile(Builder& put, const FileRow& file, int64_t place, int64_t id) {
    return put.file.number(id).number(place).text(file.path).text(file.section).text(file.format)
        .numberOrNull(file.size, file.size < 0).textOrNull(file.hash).textOrNull(file.content).run();
}

// The place of each file's first item, when every file has items and they come file by file; else nothing.
std::vector<int64_t> firstItems(const Pack& p) {
    std::vector<int64_t> out;
    for (size_t at = 0; at < p.items.size(); ++at) {
        const int file = p.items[at].file;
        if (file == (int)out.size()) out.push_back((int64_t)at);
        else if (file != (int)out.size() - 1) return {};
    }
    return out.size() == p.files.size() ? out : std::vector<int64_t>{};
}

// One pack's rows at ids from place × 2^24 (spec/catalog.md, Putting a pack in), inside the caller's transaction. With
// room its items' ids are spread over the middle half of the pack's, each file's id its first item's (2.4).
bool putRows(sqlite3* db, Builder& put, const Pack& p, int64_t place, bool room, const CatalogTags& tags, std::string& err) {
    if (place < 1 || place > kMostId / kPackSpan || (int64_t)p.files.size() >= kPackSpan || (int64_t)p.items.size() >= kPackSpan) {
        err = "the pack " + p.slug + " does not fit the catalog's ids";
        return false;
    }
    const int64_t first = place * kPackSpan;
    const std::vector<int64_t> starts = room ? firstItems(p) : std::vector<int64_t>{};
    const int64_t step = starts.empty() ? 1 : std::max<int64_t>(1, std::min<int64_t>(kMostStep, kPackSpan / 2 / (int64_t)p.items.size()));
    const int64_t from = starts.empty() ? first : first + kPackSpan / 4;
    const auto itemId = [&](int at) { return at < 0 ? 0 : from + at * step; };
    const auto fileId = [&](int f) { return from + (starts.empty() ? f : starts[(size_t)f] * step); };
    std::vector<int> head, variants;
    headsOf(p.items, head, variants);
    const std::vector<int> programs = programsOf(p);
    auto failed = [&] {
        err = sqlite3_errmsg(db);
        return false;
    };
    if (!put.pack.number(place).text(p.slug).textOrNull(p.uid).text(p.root).text(p.path).text(p.title).textOrNull(p.vendor)
             .text(p.owner).textOrNull(p.status).textOrNull(lines(p.category)).textOrNull(p.image).number(flagBits(p.flags))
             .number((int64_t)p.items.size()).number(p.writable ? 1 : 0).text(p.stamp.empty() ? packStamp(p) : p.stamp)
             .text(p.json).run())
        return failed();
    for (size_t f = 0; f < p.files.size(); ++f)
        if (!putFile(put, p.files[f], place, fileId((int)f))) return failed();
    for (size_t at = 0; at < p.items.size(); ++at) {
        const Row& r = p.items[at];
        if (!putItem(put, p, r, place, itemId((int)at), fileId(r.file), itemId(r.parent), itemId(head[at]), variants[at], programs[at]))
            return failed();
    }
    if (tags) tags(first, first + kPackSpan);
    if (!put.words.number(first).number(first + kPackSpan).run() || !put.grams.number(first).number(first + kPackSpan).run()) return failed();
    return true;
}

// One pack put in at its place, in a transaction of its own.
bool putPack(sqlite3* db, Builder& put, const Pack& p, int64_t place, std::string& err) {
    // A variant may come before the head it names: the references hold once the pack is in.
    if (!exec(db, "BEGIN; PRAGMA defer_foreign_keys = ON;", err)) return false;
    if (putRows(db, put, p, place, false, {}, err) && exec(db, "COMMIT", err)) return true;
    std::string ignored;
    exec(db, "ROLLBACK", ignored);
    return false;
}

bool makeTables(sqlite3* db, const std::string& builder, const std::string& stamp, std::string& err) {
    if (!exec(db, sql::kSchema, err)) return false;
    Statement meta(db, catalogStatements().at("meta_put"));
    if (!meta.text("schema").text(std::to_string(kCatalogSchema)).run() || !meta.text("builder").text(builder).run() ||
        (!stamp.empty() && !meta.text("stamp").text(stamp).run())) {
        err = sqlite3_errmsg(db);
        return false;
    }
    return true;
}

bool buildIn(sqlite3* db, const CatalogData& data, std::string& err) {
    if (!exec(db, "PRAGMA journal_mode = OFF; PRAGMA synchronous = OFF; PRAGMA foreign_keys = ON;", err)) return false;
    if (!makeTables(db, data.builder, data.stamp, err)) return false;
    {
        Builder put(db);
        if (!put.ok()) {
            err = sqlite3_errmsg(db);
            return false;
        }
        for (size_t k = 0; k < data.packs.size(); ++k)
            if (!putPack(db, put, data.packs[k], (int64_t)k + 1, err)) return false;
    }
    // Then the words merged into one tree and the file compacted, as the editor leaves its own.
    return exec(db, catalogStatements().at("optimize"), err) && exec(db, "VACUUM", err);
}

std::atomic<unsigned> builds{0};

} // namespace

const std::map<std::string, std::string>& catalogStatements() {
    static const std::map<std::string, std::string> named = statementsOf(sql::kCatalog);
    return named;
}

const char* catalogSchemaSql() { return sql::kSchema; }

bool buildCatalog(sqlite3* db, const CatalogData& data, std::string& err) { return buildIn(db, data, err); }

bool catalogTables(sqlite3* db, const std::string& builder, std::string& err) { return makeTables(db, builder, "", err); }

bool catalogPutRows(sqlite3* db, const CatalogPack& pack, int64_t place, std::string& err, bool room, const CatalogTags& tags) {
    Builder put(db);
    if (!put.ok()) {
        err = sqlite3_errmsg(db);
        return false;
    }
    return putRows(db, put, pack, place, room, tags, err);
}

bool catalogRemoveRows(sqlite3* db, const std::string& slug, std::string& err) {
    Statement id(db, catalogStatements().at("pack_id"));
    if (!id.ok()) {
        err = sqlite3_errmsg(db);
        return false;
    }
    const std::string place = id.text(slug).first();
    if (place.empty()) return true;
    const int64_t first = std::stoll(place) * kPackSpan, past = first + kPackSpan;
    for (const char* name : {"remove_words", "remove_grams", "remove_tags", "remove_links", "remove_items", "remove_files"}) {
        Statement s(db, catalogStatements().at(name));
        if (!s.ok() || !s.number(first).number(past).run()) {
            err = sqlite3_errmsg(db);
            return false;
        }
    }
    Statement pack(db, catalogStatements().at("remove_pack"));
    if (!pack.ok() || !pack.number(std::stoll(place)).run()) {
        err = sqlite3_errmsg(db);
        return false;
    }
    return true;
}

// The heads of a pack's groups worked out again, as headsOf does for a whole pack.
static bool putHeads(sqlite3* db, int64_t place, const std::set<std::string>& groups) {
    Statement members(db, "SELECT id, is_primary FROM items WHERE pack = ? AND grp = ? AND entry IS NULL ORDER BY id");
    Statement put(db, "UPDATE items SET head = ?, variants = ? WHERE id = ?");
    if (!members.ok() || !put.ok()) return false;
    for (auto& group : groups) {
        std::vector<int64_t> ids;
        int64_t head = 0;
        for (members.again().number(place).text(group); members.row();) {
            ids.push_back(members.i64(0));
            if (!head && members.i64(1)) head = ids.back();
        }
        if (!head && !ids.empty()) head = ids.front();
        for (int64_t id : ids)
            if (!put.numberOrNull(head, id == head).numberOrNull((int64_t)ids.size(), id != head || ids.size() < 2).number(id).run()) return false;
    }
    return true;
}

// The program numbers of a pack's .synp patches worked out again, as programsOf does for a whole pack.
static bool putPrograms(sqlite3* db, int64_t first, int64_t past) {
    std::vector<int64_t> ids, was;
    std::vector<std::pair<std::string, std::string>> patches;
    Statement all(db, "SELECT i.id, i.program, f.path, i.kind FROM items i JOIN files f ON f.id = i.file "
                      "WHERE i.id >= ? AND i.id < ? AND i.entry IS NULL AND f.format = 'synp' ORDER BY i.id");
    if (!all.ok()) return false;
    for (all.number(first).number(past); all.row();) {
        ids.push_back(all.i64(0));
        was.push_back(all.isNull(1) ? -1 : all.i64(1));
        patches.push_back({all.str(2), all.str(3)});
    }
    const std::vector<int> is = programNumbers(patches);
    Statement put(db, "UPDATE items SET program = ? WHERE id = ?");
    if (!put.ok()) return false;
    for (size_t k = 0; k < ids.size(); ++k)
        if (was[k] != (is[k] < 0 ? -1 : is[k]) && !put.numberOrNull(is[k], is[k] < 0).number(ids[k]).run()) return false;
    return true;
}

// The program numbers of a pack with none in its files' names, for its .synp patches of a kind from an id on: their
// places among those of the kind.
static bool countPrograms(sqlite3* db, int64_t first, int64_t from, int64_t past, const std::string& kind) {
    const std::string patches = "FROM items i JOIN files f ON f.id = i.file WHERE i.id >= ? AND i.id < ? AND i.kind = ? AND i.entry IS NULL AND f.format = 'synp' ";
    Statement before(db, "SELECT i.program " + patches + "ORDER BY i.id DESC LIMIT 1"), all(db, "SELECT i.id, i.program " + patches + "ORDER BY i.id");
    Statement put(db, "UPDATE items SET program = ? WHERE id = ?");
    if (!before.ok() || !all.ok() || !put.ok()) return false;
    int64_t at = before.number(first).number(from).text(kind).row() ? before.i64(0) : 0;
    std::vector<std::pair<int64_t, int64_t>> moved;
    for (all.number(from).number(past).text(kind); all.row();)
        if (++at != all.i64(1)) moved.push_back({all.i64(0), at});
    for (auto& [id, program] : moved)
        if (!put.number(program).number(id).run()) return false;
    return true;
}

static bool isSynp(const std::string& path) {
    static const char ext[] = ".synp";
    if (path.size() < 5) return false;
    for (size_t k = 0; k < 5; ++k)
        if ((path[path.size() - 5 + k] | (k ? 0x20 : 0)) != ext[k]) return false;
    return true;
}

// Whether a file is a .synp whose name gives a program number.
static bool numbered(const std::string& path) {
    const size_t name = path.rfind('/') + 1;
    return name < path.size() && path[name] >= '0' && path[name] <= '9' && isSynp(path) && programNumber(path) > 0;
}

bool catalogPutFiles(sqlite3* db, const CatalogPack& part, const std::vector<std::string>& gone, const std::vector<std::string>& order,
                     CatalogRun& last, std::vector<CatalogRun>& in, std::string& err, const CatalogTags& tags) {
    auto failed = [&] {
        err = sqlite3_errmsg(db);
        return false;
    };
    Statement id(db, catalogStatements().at("pack_id"));
    Statement files(db, "SELECT id, path FROM files WHERE id >= ? AND id < ?");
    Statement span(db, "SELECT min(id), max(id) FROM items WHERE file = ?");
    Statement patch(db, "SELECT grp, kind, program FROM items WHERE file = ? AND entry IS NULL");
    Statement count(db, "UPDATE packs SET stamp = ?, items = (SELECT count(*) FROM items WHERE id >= ? AND id < ?) WHERE id = ?");
    Builder put(db);
    if (!id.ok() || !files.ok() || !span.ok() || !patch.ok() || !count.ok() || !put.ok()) return failed();
    const std::string at = id.text(part.slug).first();
    if (at.empty()) {
        err = "no pack " + part.slug;
        return false;
    }
    const int64_t place = std::stoll(at), first = place * kPackSpan, past = first + kPackSpan;
    std::unordered_map<std::string, int64_t> ids;
    for (files.number(first).number(past); files.row();) ids[files.str(1)] = files.i64(0);
    // A file's items, one range of ids; none gives first 0.
    const auto itemsOf = [&](int64_t file) {
        CatalogRun r;
        if (span.again().number(file).row() && !span.isNull(0)) r = {span.i64(0), span.i64(1)};
        span.again();
        return r;
    };

    std::set<std::string> groups;
    struct Stood {
        int64_t at, program;
        std::string kind;
    };
    std::unordered_map<std::string, Stood> stood;
    std::map<std::string, int64_t> kinds;   // of .synp patches put in or taken out, and from which id on
    const auto from = [&](const std::string& kind, int64_t at) {
        const auto it = kinds.emplace(kind, at).first;
        it->second = std::min(it->second, at);
    };
    const auto anyNumbered = [&] { return std::any_of(ids.begin(), ids.end(), [](const auto& f) { return numbered(f.first); }); };
    const bool hadNumbers = anyNumbered();
    for (auto& path : gone) {
        const auto it = ids.find(path);
        if (it == ids.end()) continue;
        const int64_t file = it->second;
        const CatalogRun r = itemsOf(file);
        if (patch.again().number(file).row()) {
            if (!patch.isNull(0)) groups.insert(patch.str(0));
            stood[path] = {r.first, patch.i64(2), patch.str(1)};
        }
        patch.again();
        if (r.first)
            for (const char* name : {"remove_words", "remove_grams", "remove_tags", "remove_links", "remove_items"}) {
                Statement s(db, catalogStatements().at(name));
                if (!s.ok() || !s.number(r.first).number(r.last + 1).run()) return failed();
            }
        Statement s(db, catalogStatements().at("remove_files"));
        if (!s.ok() || !s.number(file).number(file + 1).run()) return failed();
        ids.erase(it);
    }

    std::unordered_map<std::string, size_t> fresh;
    bool hasNumbers = anyNumbered();
    for (size_t f = 0; f < part.files.size(); ++f) {
        fresh[part.files[f].path] = f;
        hasNumbers = hasNumbers || numbered(part.files[f].path);
    }
    std::vector<int64_t> after(order.size());   // the id of the next file that stands, 0 for none
    for (size_t k = order.size(), next = 0; k-- > 0;) {
        after[k] = (int64_t)next;
        if (const auto it = ids.find(order[k]); it != ids.end()) next = (size_t)it->second;
    }
    const std::vector<int64_t> starts = firstItems(part);
    std::vector<int64_t> itemIds(part.items.size());
    int64_t before = 0;
    for (size_t k = 0; k < order.size(); ++k) {
        const auto it = fresh.find(order[k]);
        if (it == fresh.end()) {
            if (const auto stands = ids.find(order[k]); stands != ids.end()) before = stands->second;
            continue;
        }
        const size_t f = it->second;
        if (starts.empty()) return false;
        const size_t one = (size_t)starts[f], to = f + 1 < starts.size() ? (size_t)starts[f + 1] : part.items.size();
        const int64_t many = (int64_t)(to - one);
        const int64_t low = before ? itemsOf(before).last + 1 : first, high = after[k] ? itemsOf(after[k]).first : past;
        if (high - low < many || low <= before || (after[k] && low >= after[k])) return false;
        // Where it stood; else close to the file put in last, so that a run of them takes little room and a file between two
        // of them still has some; else in the middle, or at the pack's ends as far off as other items stand apart.
        const auto was = stood.find(order[k]);
        int64_t start = was != stood.end() ? was->second.at : 0;
        if (start < low || start + many > high) {
            const int64_t room = (high - low - many) / 2, close = std::min<int64_t>(room / 16, 16);
            if (before && low == last.last + 1) start = low + close;
            else if (after[k] && high == last.first) start = high - many - close;
            else if (!before && after[k]) start = high - many - std::min(room, kMostStep);
            else start = low + (after[k] ? room : std::min(room, kMostStep));
        }
        if (after[k] && start >= after[k]) return false;
        if (!putFile(put, part.files[f], place, start)) return failed();
        int program = part.items[one].program;
        if (isSynp(order[k])) {
            const std::string& kind = part.items[one].kind;
            if (hasNumbers) program = programNumber(order[k]);
            else if (was != stood.end() && was->second.at == start && was->second.kind == kind) program = (int)was->second.program;
            else from(kind, start);
            if (was != stood.end() && was->second.at == start && was->second.kind == kind) stood.erase(was);
        }
        for (size_t n = one; n < to; ++n) {
            const Row& r = part.items[n];
            itemIds[n] = start + (int64_t)(n - one);
            if (!putItem(put, part, r, place, itemIds[n], start, r.parent < 0 ? 0 : itemIds[(size_t)r.parent], 0, 0, n == one ? program : r.program))
                return failed();
            if (!r.group.empty() && r.entry < 0) groups.insert(r.group);
        }
        last = {start, start + many - 1};
        if (tags) tags(start, start + many);
        if (!put.words.number(start).number(start + many).run() || !put.grams.number(start).number(start + many).run()) return failed();
        in.push_back(last);
        before = start;
    }
    if (!putHeads(db, place, groups)) return failed();
    if (hadNumbers != hasNumbers) {
        if (!putPrograms(db, first, past)) return failed();
    } else if (!hasNumbers) {
        for (auto& [path, was] : stood)
            if (isSynp(path)) from(was.kind, was.at);
        for (auto& [kind, at] : kinds)
            if (!countPrograms(db, first, at, past, kind)) return failed();
    }
    return count.text(part.stamp).number(first).number(past).number(place).run() || failed();
}

int64_t catalogPackSpan() { return kPackSpan; }

std::string packStamp(const Pack& p) {
    std::string s = p.title + "\n";
    for (auto& f : p.files) s += f.path + "|" + f.format + "|" + std::to_string(f.size) + "|" + f.content + "\n";
    for (auto& r : p.items) {
        s += r.key + "|" + r.name + "|" + r.kind + "|" + std::to_string(r.entry);
        if (r.part >= 1) s += "|part " + std::to_string(r.part);   // only where there is one: other stamps stay
        if (!r.content.empty()) s += "|content " + r.content;
        for (auto& t : r.payload) s += "|payload " + t;
        for (auto& g : r.generated) s += "|" + g;
        s += "\n";
    }
    return sha256((const uint8_t*)s.data(), s.size()).substr(0, 16);
}

std::string catalogStampAt(const std::string& path) {
    std::error_code ec;
    if (!fs::is_regular_file(fs::u8path(path), ec)) return {};
    sqlite3* db = nullptr;
    std::string stamp;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK) {
        Statement schema(db, "SELECT value FROM meta WHERE key = 'schema'");
        Statement made(db, "SELECT value FROM meta WHERE key = 'stamp'");
        if (schema.ok() && made.ok() && schema.first() == std::to_string(kCatalogSchema)) stamp = made.first();
    }
    sqlite3_close(db);
    return stamp;
}

bool writeCatalog(const std::string& path, const CatalogData& data, std::string& err) {
    const fs::path target = fs::u8path(path);
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = (int)getpid();
#endif
    // Another instance may be making one too: each makes its own file, and the last to finish is the catalog.
    const fs::path temp = target.parent_path() / (target.filename().u8string() + "." + std::to_string(pid) + "-" + std::to_string(builds++) + ".tmp");
    fs::remove(temp, ec);
    sqlite3* db = nullptr;
    bool ok = sqlite3_open_v2(temp.u8string().c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK;
    if (!ok) err = db ? sqlite3_errmsg(db) : "cannot open " + temp.u8string();
    else ok = buildIn(db, data, err);
    sqlite3_close(db);
    if (ok) {
        fs::rename(temp, target, ec);
        if (ec) {
            err = ec.message();
            ok = false;
        }
    }
    if (!ok) fs::remove(temp, ec);
    return ok;
}

} // namespace synp
