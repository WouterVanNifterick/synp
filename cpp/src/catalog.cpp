// SPDX-License-Identifier: MIT
// synp/catalog.cpp - the catalog built: its tables made and each pack put in (spec/catalog.md, section 2).
#include "synp/catalog.h"
#include "synp/synp.h"
#include "synp_sql.h"   // sql/schema.sql and sql/catalog.sql, put in by the build (CMakeLists.txt)
#include <sqlite3.h>
#include <atomic>
#include <filesystem>
#include <map>
#include <string>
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

// One pack's rows at the ids from place × 2^24 (spec/catalog.md, Putting a pack in), inside the caller's transaction.
bool putRows(sqlite3* db, Builder& put, const Pack& p, int64_t place, std::string& err) {
    if (place < 1 || place > kMostId / kPackSpan || (int64_t)p.files.size() >= kPackSpan || (int64_t)p.items.size() >= kPackSpan) {
        err = "the pack " + p.slug + " does not fit the catalog's ids";
        return false;
    }
    const int64_t first = place * kPackSpan;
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
    for (size_t f = 0; f < p.files.size(); ++f) {
        const FileRow& file = p.files[f];
        if (!put.file.number(first + (int64_t)f).number(place).text(file.path).text(file.section).text(file.format)
                 .numberOrNull(file.size, file.size < 0).textOrNull(file.hash).textOrNull(file.content).run())
            return failed();
    }
    for (size_t at = 0; at < p.items.size(); ++at) {
        const Row& r = p.items[at];
        const int64_t id = first + (int64_t)at;
        // An entry keyed as its patch and its place in it is found by those, and keeps no key of its own.
        const bool derived = r.parent >= 0 && r.entry >= 0 && (size_t)r.parent < p.items.size() &&
                             r.key == p.items[(size_t)r.parent].key + "#" + std::to_string(r.entry);
        if (derived) put.item.number(id).null();
        else put.item.number(id).text(r.key);
        put.item.number(place).number(first + r.file).numberOrNull(r.entry, r.entry < 0)
            .numberOrNull(first + r.parent, r.parent < 0).numberOrNull(first + head[at], head[at] < 0)
            .numberOrNull(variants[at], variants[at] == 0).text(r.name).text(r.kind).textOrNull(r.synth)
            .textOrNull(lines(r.category)).textOrNull(r.categoryNative).textOrNull(lines(r.creators)).textOrNull(r.group)
            .textOrNull(r.variant).number(r.primary ? 1 : 0).numberOrNull(programs[at], programs[at] < 0).number(r.flags)
            .number(r.preview ? 1 : 0).numberOrNull(r.part, r.part < 1);
        // What it holds: its own content, else a patch's file's content hash, else none (spec/catalog.md, section 1).
        const bool ownFile = r.entry < 0 && r.file >= 0 && (size_t)r.file < p.files.size();
        put.item.textOrNull(!r.content.empty() ? r.content : ownFile ? p.files[(size_t)r.file].content : std::string())
            .textOrNull(payloadOf(p, r));
        if (!put.item.run()) return failed();
        const std::pair<const char*, const std::vector<std::string>*> sources[] = {{"creator", &r.tags}, {"generated", &r.generated}};
        for (const auto& source : sources)
            for (auto& tag : *source.second) {
                const Tag t = parseTag(tag);
                if (!put.tag.number(id).text(source.first).text(t.key).text(t.value).run()) return failed();
            }
    }
    if (!put.words.number(first).number(first + kPackSpan).run() || !put.grams.number(first).number(first + kPackSpan).run()) return failed();
    return true;
}

// One pack put in at its place, in a transaction of its own.
bool putPack(sqlite3* db, Builder& put, const Pack& p, int64_t place, std::string& err) {
    // A variant may come before the head it names: the references hold once the pack is in.
    if (!exec(db, "BEGIN; PRAGMA defer_foreign_keys = ON;", err)) return false;
    if (putRows(db, put, p, place, err) && exec(db, "COMMIT", err)) return true;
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

bool catalogPutRows(sqlite3* db, const CatalogPack& pack, int64_t place, std::string& err) {
    Builder put(db);
    if (!put.ok()) {
        err = sqlite3_errmsg(db);
        return false;
    }
    return putRows(db, put, pack, place, err);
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
