// SPDX-License-Identifier: MIT
// library_look.cpp - the library's looks at its sources (spec/library.md, sections 3 to 5): the packs found in each, in
// their order, with their ids, slugs and why they may not change; each pack's stamp; the rows of its patches and their
// entries, keyed as section 4 says; and the catalog kept current a pack at a time, each in a transaction of its own.
#include "library_core.h"
#include <sqlite3.h>
#include <algorithm>

namespace synp {

using namespace lib;

// ---- statements ---------------------------------------------------------------------------------------------------

namespace lib {

Stmt::Stmt(sqlite3* db, const char* sql) {
    if (sqlite3_prepare_v2(db, sql, -1, (sqlite3_stmt**)&s_, nullptr) != SQLITE_OK) s_ = nullptr;
}
Stmt::~Stmt() { sqlite3_finalize((sqlite3_stmt*)s_); }
Stmt& Stmt::text(const std::string& v) {
    sqlite3_bind_text((sqlite3_stmt*)s_, ++k_, v.data(), (int)v.size(), SQLITE_TRANSIENT);
    return *this;
}
Stmt& Stmt::number(int64_t v) {
    sqlite3_bind_int64((sqlite3_stmt*)s_, ++k_, v);
    return *this;
}
Stmt& Stmt::null() {
    sqlite3_bind_null((sqlite3_stmt*)s_, ++k_);
    return *this;
}
bool Stmt::row() { return s_ && sqlite3_step((sqlite3_stmt*)s_) == SQLITE_ROW; }
bool Stmt::run() {
    if (!s_) return false;
    const int rc = sqlite3_step((sqlite3_stmt*)s_);
    reset();
    return rc == SQLITE_DONE || rc == SQLITE_ROW;
}
void Stmt::reset() {
    sqlite3_reset((sqlite3_stmt*)s_);
    sqlite3_clear_bindings((sqlite3_stmt*)s_);
    k_ = 0;
}
int64_t Stmt::i64(int col) const { return sqlite3_column_int64((sqlite3_stmt*)s_, col); }
std::string Stmt::str(int col) const {
    const unsigned char* t = sqlite3_column_text((sqlite3_stmt*)s_, col);
    return t ? std::string((const char*)t, (size_t)sqlite3_column_bytes((sqlite3_stmt*)s_, col)) : std::string();
}
bool Stmt::isNull(int col) const { return sqlite3_column_type((sqlite3_stmt*)s_, col) == SQLITE_NULL; }

bool execSql(sqlite3* db, const char* sql, std::string* err) {
    char* why = nullptr;
    if (sqlite3_exec(db, sql, nullptr, nullptr, &why) == SQLITE_OK) return true;
    if (err) *err = why ? why : sqlite3_errmsg(db);
    sqlite3_free(why);
    return false;
}

} // namespace lib

namespace {

const char* const kManifests[] = {kPackManifest, "collection.json", "bank.json"};

bool isPackFile(const std::string& ext) { return ext == "synpack" || ext == "fs1xpack"; }

// A problem as a look lists it (3.3).
Value problem(const std::string& pack, const std::string& path, const std::string& what) {
    Value v = Value::object();
    v.set("pack", Value::string(pack));
    v.set("path", Value::string(path));
    v.set("problem", Value::string(what));
    return v;
}

std::vector<std::string> listOf(const Value* v) {
    if (!v) return {};
    if (v->type == Value::String) return v->s.empty() ? std::vector<std::string>{} : std::vector<std::string>{v->s};
    return v->stringList();
}

int flagBitsOf(const std::vector<std::string>& flags) {
    int bits = 0;
    for (auto& f : flags) bits |= f == "factory" ? 1 : f == "user" ? 2 : f == "demo" ? 4 : 0;
    return bits;
}

// What a JSON object says of an item (format.md section 4, as items.json gives it), over what the row holds.
void applyMembers(CatalogItem& r, const Value& o, bool wholeFile) {
    if (o.type != Value::Object) return;
    if (const Value* v = o.get("name"); v && v->type == Value::String && wholeFile) r.name = v->s;
    if (const Value* v = o.get("kind"); v && v->type == Value::String && wholeFile) r.kind = v->s;
    if (const Value* v = o.get("synth"); v && v->type == Value::String) r.synth = v->s;
    if (const Value* v = o.get("category")) r.category = listOf(v);
    if (const Value* v = o.get("categoryNative"); v && v->type == Value::String) r.categoryNative = v->s;
    if (const Value* v = o.get("creators")) r.creators = listOf(v);
    if (const Value* v = o.get("tags")) r.tags = listOf(v);
    if (wholeFile) {
        if (const Value* v = o.get("group"); v && v->type == Value::String) r.group = v->s;
        if (const Value* v = o.get("variant"); v && v->type == Value::String) r.variant = v->s;
        if (const Value* v = o.get("primary"); v && v->type == Value::Bool) r.primary = v->b;
        if (const Value* v = o.get("program"); v && v->type == Value::Number) r.program = (int)v->n;
    }
}

// A patch's generated tags (library.md, section 4): an adapter's, from what it reads in the payload, then the file's
// meta.analysis.tags in a group (the part before ':') the adapter gave none of.
std::vector<std::string> mergedGenerated(std::vector<std::string> read, const std::vector<std::string>& file) {
    std::set<std::string> groups;
    for (auto& t : read) groups.insert(t.substr(0, t.find(':')));
    for (auto& t : file)
        if (!groups.count(t.substr(0, t.find(':'))) && std::find(read.begin(), read.end(), t) == read.end()) read.push_back(t);
    return read;
}

// An entry's part as the catalog keeps it: a whole number from 1, else none (catalog.md, section 1).
int partOf(const Value* v) {
    return v && v->type == Value::Number && v->n >= 1 && v->n <= 2147483647.0 && v->n == (double)(int64_t)v->n ? (int)v->n : -1;
}

void fromAdapter(CatalogItem& r, const Adapter::Item& it) {
    r.name = it.name;
    r.kind = it.kind;
    if (!it.synth.empty()) r.synth = it.synth;
    r.category = it.category;
    r.categoryNative = it.categoryNative;
    r.program = it.program;
    r.generated = it.generated;
}

// The types of what a patch loads, in the order of its loads.
std::vector<std::string> payloadTypes(const Patch& p) {
    std::vector<std::string> out;
    for (auto& load : loads(p, true)) out.push_back(load.type);
    return out;
}

// The rows of an index.json (format.md 7.4) as a catalog pack's files and items.
void indexRows(const Value& doc, CatalogPack& cp) {
    const Value* files = doc.get("files");
    if (files && files->type == Value::Array)
        for (auto& f : files->items) {
            if (f.type != Value::Array || f.items.size() < 4) continue;
            CatalogFile cf;
            cf.path = f.items[0].str();
            cf.format = f.items[1].str();
            cf.size = f.items[2].type == Value::Number ? (int64_t)f.items[2].n : -1;
            cf.hash = f.items[3].str();
            if (f.items.size() > 4) cf.content = f.items[4].str();
            cp.files.push_back(cf);
        }
    const Value* columns = doc.get("columns");
    const Value* items = doc.get("items");
    if (!columns || !items || columns->type != Value::Array || items->type != Value::Array) return;
    std::vector<std::string> names;
    for (auto& c : columns->items) names.push_back(c.str());
    std::vector<bool> sectioned(cp.files.size(), false);
    for (auto& row : items->items) {
        if (row.type != Value::Array) continue;
        CatalogItem r;
        std::string section;
        for (size_t k = 0; k < names.size() && k < row.items.size(); ++k) {
            const Value& v = row.items[k];
            const std::string& c = names[k];
            const bool num = v.type == Value::Number;
            if (c == "key") r.key = v.str();
            else if (c == "file") r.file = num ? (int)v.n : 0;
            else if (c == "entry") r.entry = num ? (int)v.n : -1;
            else if (c == "parent") r.parent = num ? (int)v.n : -1;
            else if (c == "section") section = v.str();
            else if (c == "name") r.name = v.str();
            else if (c == "kind") r.kind = v.str();
            else if (c == "synth") r.synth = v.str();
            else if (c == "category") r.category = listOf(&v);
            else if (c == "categoryNative") r.categoryNative = v.str();
            else if (c == "creators") r.creators = listOf(&v);
            else if (c == "tags") r.tags = listOf(&v);
            else if (c == "group") r.group = v.str();
            else if (c == "variant") r.variant = v.str();
            else if (c == "primary") r.primary = (num && v.n != 0) || (v.type == Value::Bool && v.b);
            else if (c == "program") r.program = num ? (int)v.n : -1;
            else if (c == "flags") r.flags = num ? (int)v.n : 0;
            else if (c == "preview") r.preview = (num && v.n != 0) || (v.type == Value::Bool && v.b);
            else if (c == "generated") r.generated = listOf(&v);
            else if (c == "part") r.part = partOf(&v);
            else if (c == "content") r.content = v.type == Value::String ? v.str() : std::string();
            else if (c == "payload") r.payload = listOf(&v);
        }
        if (r.file >= 0 && (size_t)r.file < cp.files.size() && !sectioned[(size_t)r.file]) {
            cp.files[(size_t)r.file].section = section;
            sectioned[(size_t)r.file] = true;
        }
        if (r.kind.empty()) r.kind = "patch";
        cp.items.push_back(std::move(r));
    }
    // An entry the index gives no key keeps none of its own: it is named by its patch's key and #<entry> (section 7),
    // which the catalog then stores as no key of its own (catalog.md, section 1).
    for (auto& r : cp.items)
        if (r.key.empty() && r.entry >= 0 && r.parent >= 0 && (size_t)r.parent < cp.items.size() && !cp.items[(size_t)r.parent].key.empty())
            r.key = cp.items[(size_t)r.parent].key + "#" + std::to_string(r.entry);
}

} // namespace

bool lib::packFileEntries(const fs::path& file, std::vector<zip::Entry>& out) {
    std::vector<uint8_t> bytes;
    std::vector<zip::Entry> all;
    if (!readBytes(file, bytes) || !zip::read(bytes, all)) return false;
    std::string top;
    bool atTop = false;
    for (auto& e : all) atTop |= e.name == kPackManifest || e.name == "index.json";
    if (!atTop) {
        std::set<std::string> firsts;
        for (auto& e : all) firsts.insert(e.name.substr(0, e.name.find('/')));
        if (firsts.size() == 1) top = *firsts.begin() + "/";
    }
    for (auto& e : all)
        if (e.name.rfind(top, 0) == 0 && e.name.size() > top.size()) out.push_back({e.name.substr(top.size()), std::move(e.data), e.modified});
    return true;
}

// ---- the core's catalog -------------------------------------------------------------------------------------------

bool Library::Core::openCatalog(std::string& err) {
    const fs::path file = u8(config.userData) / u8("catalog-" + std::to_string(kCatalogSchema) + ".sqlite");
    if (sqlite3_open_v2(file.u8string().c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
        err = db ? sqlite3_errmsg(db) : "cannot open " + file.u8string();
        return false;
    }
    sqlite3_busy_timeout(db, 10000);
    if (!execSql(db, "PRAGMA journal_mode = WAL; PRAGMA foreign_keys = ON;", &err)) return false;
    if (!execSql(db, "BEGIN IMMEDIATE", &err)) return false;
    Stmt has(db, "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = 'meta'");
    const bool made = has.row();
    has.reset();
    if (!made && !catalogTables(db, config.builder, err)) {
        execSql(db, "ROLLBACK");
        return false;
    }
    {
        Stmt builder(db, "INSERT OR REPLACE INTO meta (key, value) VALUES ('builder', ?)");
        builder.text(config.builder).run();
    }
    return execSql(db, "COMMIT", &err) && openAnalysis(err);
}

const PackInfo* Library::Core::packOf(const std::string& slug) const {
    const auto it = bySlug.find(slug);
    return it == bySlug.end() ? nullptr : &packs[it->second];
}

fs::path Library::Core::absolute(int source, const std::string& path) const {
    const fs::path root = u8(config.sources[(size_t)source].path);
    return path.empty() ? root : root / u8(path);
}

std::string Library::Core::inSource(const PackInfo& p, const std::string& path) const { return joinPath(p.inSource, path); }

// The pack a place in a source is in, and its path in that pack.
const PackInfo& Library::Core::packAt(const Place& at, std::string& inPack) const {
    const PackInfo* best = nullptr;
    for (auto& p : packs) {
        if (p.source != at.source || (p.kind != PackInfo::Folder && p.kind != PackInfo::Loose)) continue;
        if (p.kind == PackInfo::Folder && p.inSource.empty()) {   // a source that is one pack
            best = &p;
            break;
        }
        if (p.kind == PackInfo::Loose) {
            if (!best && at.path.find('/') == std::string::npos) best = &p;
            continue;
        }
        if (at.path == p.inSource || at.path.rfind(p.inSource + "/", 0) == 0) {
            if (!best || best->kind == PackInfo::Loose || p.inSource.size() > best->inSource.size()) best = &p;
        }
    }
    if (!best) fail("not-found", "no pack holds " + at.path, Value::object());
    inPack = best->inSource.empty() ? at.path : at.path == best->inSource ? std::string() : at.path.substr(best->inSource.size() + 1);
    return *best;
}

const Adapter* Library::Core::adapterForFile(const std::string& name, const std::vector<uint8_t>& bytes, Adapter::Sniffed* sniffed) const {
    const std::string ext = extOf(name);
    for (auto& a : config.adapters) {
        const auto exts = a->extensions();
        if (!exts.empty() && std::find(exts.begin(), exts.end(), ext) == exts.end()) continue;
        Adapter::Sniffed s;
        if (a->sniff(name, bytes, s)) {
            if (sniffed) *sniffed = s;
            return a.get();
        }
    }
    return nullptr;
}

const Adapter* Library::Core::adapterForSynth(const std::string& synth) const {
    for (auto& a : config.adapters) {
        const auto synths = a->synths();
        if (std::find(synths.begin(), synths.end(), synth) != synths.end()) return a.get();
    }
    return nullptr;
}

std::vector<uint8_t> Library::Core::loadOf(const std::string& name, const std::string& synth, const std::vector<uint8_t>& bytes, int entry) const {
    const Adapter* a = synth.empty() ? nullptr : adapterForSynth(synth);
    if (!a) a = adapterForFile(name, bytes, nullptr);
    std::vector<Adapter::Item> items;
    if (entry < 0 || !a || !a->contents(bytes, items) || (size_t)entry >= items.size()) return bytes;
    const Adapter::Item& it = items[(size_t)entry];
    return it.loads.empty() ? it.bytes : it.loads;
}

// ---- the walk ------------------------------------------------------------------------------------------------------

namespace {

// Reads a pack's own file by name: from its folder, or a built-in pack's through the app.
using ReadFile = std::function<bool(const std::string& name, std::vector<uint8_t>& out)>;

ReadFile inFolder(const fs::path& dir) {
    return [dir](const std::string& name, std::vector<uint8_t>& out) { return readBytes(dir / name, out); };
}

bool readManifest(const ReadFile& read, PackInfo& p) {
    for (const char* name : kManifests) {
        std::vector<uint8_t> bytes;
        std::vector<std::string> problems;
        std::string err;
        Value pack;
        if (read(name, bytes) && parsePack(bytes, pack, problems, err)) {
            p.hasManifest = true;
            p.manifest = std::move(pack);
            p.manifestFile = name;
            return true;
        }
    }
    return false;
}

void readItemsJson(const ReadFile& read, PackInfo& p) {
    std::vector<uint8_t> bytes;
    Value v;
    if (read("items.json", bytes) && json::parse(bytes, v) && v.type == Value::Object) {
        p.itemsJson = std::move(v);
        p.hasItemsJson = true;
    }
}

bool namedByItems(const PackInfo& p, const std::string& path) {
    for (auto& m : p.itemsJson.members)
        if (m.first == path || m.first.rfind(path + "#", 0) == 0) return true;
    return false;
}

std::vector<fs::directory_entry> sortedEntries(const fs::path& dir) {
    std::vector<fs::directory_entry> entries;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) entries.push_back(*it);
    std::sort(entries.begin(), entries.end(), [](const fs::directory_entry& a, const fs::directory_entry& b) {
        return compareNames(a.path().filename().u8string(), b.path().filename().u8string()) < 0;
    });
    return entries;
}

bool exploded(const fs::directory_entry& e) {
    std::error_code ec;
    std::vector<std::string> names;
    for (const char* name : {kMeta, kSysex})
        if (fs::is_regular_file(e.path() / name, ec)) names.push_back(name);
    return isPatchFolder(e.path().filename().u8string(), names);
}

} // namespace

void Library::Core::walkFolder(PackInfo& p, const fs::path& dir, const std::string& rel, int depth, std::vector<Value>& walkProblems) {
    (void)walkProblems;
    for (auto& e : sortedEntries(dir)) {
        const std::string name = e.path().filename().u8string();
        if (name.empty() || name[0] == '.' || isLink(e)) continue;
        const std::string path = joinPath(rel, name);
        std::error_code ec;
        if (e.is_directory(ec)) {
            if (exploded(e)) {
                p.files.push_back({path, rel, FileInfo::Exploded});
                continue;
            }
            p.sections.push_back(path);
            if (depth < 16) walkFolder(p, e.path(), path, depth + 1, walkProblems);
            continue;
        }
        const size_t had = p.files.size();
        fileOf(p, path, rel, name);
        // The listing has its size and time, which on Windows spares opening it. A path too long for Windows is asked, so
        // that the stamp is the one a library that asks each file has.
        if (p.files.size() > had && e.path().native().size() < 260) p.files.back().stamp = stampLine(e);
    }
}

// A file a folder's walk finds: a patch, a raw file an adapter or items.json names, or none of the pack's.
void Library::Core::fileOf(PackInfo& p, const std::string& path, const std::string& rel, const std::string& name) {
    const std::string ext = extOf(name);
    if (rel.empty()) {
        bool own = name == "items.json" || name == "index.json";
        for (const char* m : kManifests) own |= name == m;
        if (own) return;
    }
    if (isPackFile(ext)) p.problems.push_back(problem("", path, "a pack file inside a pack"));
    else if (ext == "synp") p.files.push_back({path, rel, FileInfo::Synp});
    else if (ext == "fsvr") p.files.push_back({path, rel, FileInfo::Fsvr});
    else if (std::find(rawExts.begin(), rawExts.end(), ext) != rawExts.end() || namedByItems(p, path))
        p.files.push_back({path, rel, FileInfo::Raw});
}

void Library::Core::walk(std::vector<PackInfo>& out, std::vector<Value>& walkProblems) {
    for (int si = 0; si < (int)config.sources.size(); ++si) {
        const LibrarySource& s = config.sources[(size_t)si];
        const std::string prefix = s.hasPrefix ? s.prefix : s.id + "/";
        std::vector<PackInfo> mine;
        if (s.path.empty()) {
            for (size_t d = 0; d < indexDocs[(size_t)si].size(); ++d) {
                const Value& doc = indexDocs[(size_t)si][d];
                PackInfo p;
                p.source = si;
                p.kind = PackInfo::Index;
                p.indexDoc = (int)d;
                if (const Value* pk = doc.get("pack"); pk && pk->type == Value::Object) {
                    p.manifest = *pk;
                    p.hasManifest = true;
                }
                p.name = p.manifest.get("title") ? p.manifest.get("title")->str() : "pack";
                mine.push_back(std::move(p));
            }
            // Its files' names, as files on disk are: at the top the loose patches, else a pack of their folder.
            std::vector<std::string> names = s.files;
            std::sort(names.begin(), names.end(), [](auto& a, auto& b) { return compareNames(a, b) < 0; });
            PackInfo loose;
            loose.source = si;
            loose.kind = PackInfo::Named;
            std::map<std::string, size_t> folders;
            for (auto& n : names) {
                const size_t slash = n.find('/');
                if (slash == std::string::npos) {
                    loose.files.push_back({n, "", extOf(n) == "synp" ? FileInfo::Synp : FileInfo::Raw});
                    continue;
                }
                const std::string top = n.substr(0, slash);
                auto it = folders.find(top);
                if (it == folders.end()) {
                    PackInfo p;
                    p.source = si;
                    p.kind = PackInfo::Named;
                    p.inSource = p.name = top;
                    mine.push_back(std::move(p));
                    it = folders.emplace(top, mine.size() - 1).first;
                }
                const std::string rest = n.substr(slash + 1);
                mine[it->second].files.push_back({rest, parentOf(rest), extOf(n) == "synp" ? FileInfo::Synp : FileInfo::Raw});
            }
            for (auto& [folder, at] : folders) {
                const auto read = [&s, folder = folder](const std::string& name, std::vector<uint8_t>& out) { return s.read && s.read(folder + "/" + name, out); };
                readManifest(read, mine[at]);
                readItemsJson(read, mine[at]);
            }
            if (!loose.files.empty()) mine.insert(mine.begin(), std::move(loose));
        } else if (s.layout == "pack") {
            PackInfo p;
            p.source = si;
            p.kind = PackInfo::Folder;
            const fs::path root = u8(s.path);
            p.name = root.filename().u8string();
            readManifest(inFolder(root), p);
            readItemsJson(inFolder(root), p);
            walkFolder(p, root, "", 0, walkProblems);
            mine.push_back(std::move(p));
        } else {
            const fs::path root = u8(s.path);
            PackInfo loose;
            loose.source = si;
            loose.kind = PackInfo::Loose;
            readItemsJson(inFolder(root), loose);
            for (auto& e : sortedEntries(root)) {
                const std::string name = e.path().filename().u8string();
                if (name.empty() || name[0] == '.' || isLink(e)) continue;
                if (std::find(s.ignore.begin(), s.ignore.end(), name) != s.ignore.end()) continue;
                std::error_code ec;
                if (e.is_directory(ec)) {
                    if (exploded(e)) {
                        loose.files.push_back({name, "", FileInfo::Exploded});
                        continue;
                    }
                    PackInfo p;
                    p.source = si;
                    p.kind = PackInfo::Folder;
                    p.inSource = p.name = name;
                    readManifest(inFolder(e.path()), p);
                    readItemsJson(inFolder(e.path()), p);
                    walkFolder(p, e.path(), "", 0, walkProblems);
                    mine.push_back(std::move(p));
                    continue;
                }
                const std::string ext = extOf(name);
                if (isPackFile(ext)) {
                    PackInfo p;
                    p.source = si;
                    p.kind = PackInfo::PackFile;
                    p.inSource = name;
                    p.name = stemOf(name);
                    std::vector<zip::Entry> entries;
                    if (packFileEntries(e.path(), entries))
                        for (auto& z : entries)
                            if (z.name == kPackManifest) {
                                std::vector<std::string> probs;
                                std::string err;
                                Value pack;
                                if (parsePack(z.data, pack, probs, err)) {
                                    p.manifest = std::move(pack);
                                    p.hasManifest = true;
                                    p.manifestFile = kPackManifest;
                                }
                            }
                    mine.push_back(std::move(p));
                    continue;
                }
                if (name == "items.json") continue;
                if (ext == "synp") loose.files.push_back({name, "", FileInfo::Synp});
                else if (ext == "fsvr") loose.files.push_back({name, "", FileInfo::Fsvr});
                else if (std::find(rawExts.begin(), rawExts.end(), ext) != rawExts.end() || namedByItems(loose, name))
                    loose.files.push_back({name, "", FileInfo::Raw});
            }
            if (!loose.files.empty()) mine.insert(mine.begin(), std::move(loose));
        }
        // An index of this source that describes a folder's pack gives its rows.
        if (!s.path.empty())
            for (size_t d = 0; d < indexDocs[(size_t)si].size(); ++d) {
                const Value* pk = indexDocs[(size_t)si][d].get("pack");
                const std::string id = pk && pk->get("id") ? pk->get("id")->str() : "";
                for (auto& p : mine)
                    if (!id.empty() && p.indexDoc < 0 && p.kind == PackInfo::Folder &&
                        ((p.hasManifest && p.manifest.get("id") && p.manifest.get("id")->str() == id) || packId(p.name) == id))
                        p.indexDoc = (int)d;
            }
        // Ids: a manifest's as it gives it; else derived from the name. The later of two alike takes -2, -3 ...
        std::set<std::string> taken;
        for (auto& p : mine)
            if (p.hasManifest && p.manifest.get("id") && !p.manifest.get("id")->str().empty())
                taken.insert(p.manifest.get("id")->str());
        std::set<std::string> slugs, given;
        for (auto& p : mine) {
            const bool loose = (p.kind == PackInfo::Loose || p.kind == PackInfo::Named) && p.inSource.empty();
            if (loose) {
                p.id = s.id;
                p.slug = prefix.empty() ? s.id : prefix.substr(0, prefix.size() - (prefix.back() == '/' ? 1 : 0));
                p.title = s.label.empty() ? s.id : s.label;
            } else {
                const Value* mid = p.hasManifest ? p.manifest.get("id") : nullptr;
                const std::string own = mid ? mid->str() : "", base = own.empty() ? packId(p.name) : own;
                p.id = base;
                if (own.empty() || !given.insert(own).second) {
                    for (int n = 2; taken.count(p.id); ++n) p.id = base + "-" + std::to_string(n);
                    taken.insert(p.id);
                }
                p.slug = prefix + p.id;
                const Value* title = p.hasManifest ? p.manifest.get("title") : nullptr;
                p.title = title && !title->str().empty() ? title->str() : p.name;
            }
            if (!slugs.insert(p.slug).second) {
                walkProblems.push_back(problem(p.slug, p.inSource, "another pack has this slug"));
                p.slug.clear();
                continue;
            }
            for (auto& pr : p.problems) pr.set("pack", Value::string(p.slug));
            // Why it may not change, the first reason that fails (3.4).
            const Value* owner = p.hasManifest ? p.manifest.get("owner") : nullptr;
            const std::vector<std::string> flags = p.hasManifest ? listOf(p.manifest.get("flags")) : std::vector<std::string>{};
            if (!s.writable || s.path.empty()) p.reason = "source";
            else if (p.kind == PackInfo::Folder && !p.inSource.empty() && std::find(s.reserved.begin(), s.reserved.end(), p.name) != s.reserved.end())
                p.reason = "reserved";
            else if (owner ? owner->str() != "own" : p.kind == PackInfo::PackFile) p.reason = "owner";   // with none, a pack file is a third party's
            else if (std::find(flags.begin(), flags.end(), "factory") != flags.end()) p.reason = "factory";
            p.writable = p.reason.empty();
            out.push_back(std::move(p));
        }
        out.erase(std::remove_if(out.begin(), out.end(), [](const PackInfo& p) { return p.slug.empty(); }), out.end());
    }
}

void Library::Core::rewalk(PackInfo& p) {
    const fs::path dir = absolute(p.source, p.inSource);
    std::vector<Value> ignored;
    p.files.clear();
    p.sections.clear();
    p.problems.clear();
    p.hasItemsJson = false;
    p.itemsJson = Value::object();
    readManifest(inFolder(dir), p);
    readItemsJson(inFolder(dir), p);
    walkFolder(p, dir, "", 0, ignored);
    // A pack file's files a write has not put in its work folder (8.5), in the order a walk of them all would give.
    const std::vector<fs::path> more = pending ? pending->pathsUnder(dir) : std::vector<fs::path>{};
    if (more.empty()) return;
    std::set<std::string> sections(p.sections.begin(), p.sections.end());
    for (auto& at : more) {
        const std::string path = at.lexically_relative(dir).generic_u8string(), rel = parentOf(path);
        for (std::string s = rel; !s.empty(); s = parentOf(s))
            if (sections.insert(s).second) p.sections.push_back(s);
        fileOf(p, path, rel, baseOf(path));
    }
    auto walkOrder = [](const std::string& a, const std::string& b) {   // part by part, as sortedEntries orders each folder
        size_t i = 0, j = 0;
        for (;;) {
            const size_t ea = a.find('/', i), eb = b.find('/', j);
            const int c = compareNames(a.substr(i, ea == std::string::npos ? std::string::npos : ea - i),
                                       b.substr(j, eb == std::string::npos ? std::string::npos : eb - j));
            if (c != 0) return c < 0;
            if (ea == std::string::npos || eb == std::string::npos) return ea == std::string::npos && eb != std::string::npos;
            i = ea + 1;
            j = eb + 1;
        }
    };
    std::stable_sort(p.files.begin(), p.files.end(), [&](const FileInfo& x, const FileInfo& y) { return walkOrder(x.path, y.path); });
    std::stable_sort(p.sections.begin(), p.sections.end(), walkOrder);
}

void Library::Core::stampOf(PackInfo& p) {
    std::error_code ec;
    std::string s = p.slug + "|" + p.title + "|" + p.reason + "|" + config.sources[(size_t)p.source].root + "|" + std::to_string((int)p.kind) + "\n";
    for (auto& a : config.adapters) s += "adapter|" + a->id() + "|" + a->version() + "\n";
    for (auto& a : config.analysers) s += "analyser|" + a.key + "|" + a.version + "\n";
    for (auto& e : rawExts) s += "raw|" + e + "\n";
    if (p.indexDoc >= 0) {
        const Value& doc = indexDocs[(size_t)p.source][(size_t)p.indexDoc];
        s += "index|" + (doc.get("stamp") ? doc.get("stamp")->str() : sha256Hex([&] {
            const std::string t = json::stringify(doc, 0);
            return std::vector<uint8_t>(t.begin(), t.end());
        }())) + "\n";
    }
    if (p.kind == PackInfo::Index || p.kind == PackInfo::Named) {
        s += json::stringify(p.manifest, 0) + json::stringify(p.itemsJson, 0) + "\n";
        for (auto& f : p.files) s += f.path + "\n";
    } else {
        const fs::path dir = absolute(p.source, p.inSource);
        if (p.kind == PackInfo::PackFile) {
            s += treeStamp(dir);
        } else {
            for (const char* m : kManifests) s += treeStamp(dir / m);
            s += treeStamp(dir / "items.json");
            for (auto& sec : p.sections) s += "section|" + sec + "\n";
            for (auto& f : p.files) s += f.stamp.empty() ? treeStamp(dir / u8(f.path)) : f.stamp;
        }
    }
    p.stamp = sha256((const uint8_t*)s.data(), s.size()).substr(0, 16);
}

// ---- rows ----------------------------------------------------------------------------------------------------------

CatalogPack Library::Core::rowsOf(const PackInfo& p, std::map<std::string, std::string>& claimed, Value& record) {
    const LibrarySource& src = config.sources[(size_t)p.source];
    CatalogPack cp;
    cp.slug = p.slug;
    auto text = [&](const char* member) {
        const Value* v = p.hasManifest ? p.manifest.get(member) : nullptr;
        return v ? v->str() : std::string();
    };
    cp.uid = text("uid");
    cp.root = src.root;
    cp.path = p.inSource;
    cp.title = p.title;
    cp.vendor = text("vendor");
    cp.owner = !text("owner").empty() ? text("owner") : p.kind == PackInfo::PackFile || p.kind == PackInfo::Index ? "third-party" : "own";
    cp.status = text("status");
    cp.image = text("image");
    if (p.hasManifest) {
        cp.category = listOf(p.manifest.get("category"));
        cp.flags = listOf(p.manifest.get("flags"));
        cp.json = json::stringify(p.manifest, 0);
    }
    cp.writable = p.writable;
    cp.stamp = p.stamp;
    const int packBits = flagBitsOf(cp.flags);
    Value uids = Value::array(), demoted = Value::array(), probs = Value::array(), unread = Value::array();
    for (auto& pr : p.problems) probs.items.push_back(pr);
    auto say = [&](const std::string& path, const std::string& what) { probs.items.push_back(problem(p.slug, path, what)); };

    if (p.indexDoc >= 0 || p.kind == PackInfo::PackFile) {
        Value doc;
        bool have = false;
        std::vector<zip::Entry> entries;
        if (p.indexDoc >= 0) {
            doc = indexDocs[(size_t)p.source][(size_t)p.indexDoc];
            have = true;
        } else {
            if (packFileEntries(absolute(p.source, p.inSource), entries))
                for (auto& e : entries)
                    if (e.name == "index.json") have = json::parse(e.data, doc);
            const bool read = have || canRead(absolute(p.source, p.inSource));
            if (!have) say("", read ? "a pack file with no index.json" : "cannot be read");
            if (!read) record.set("unread", Value::array({Value::string("")}));
        }
        if (have) indexRows(doc, cp);
        // A pack file holds its patches: an adapter reads each one's payload for its rows' generated tags, as it does a
        // folder's (section 4), the index's generated tags standing for what the file says.
        if (have && p.kind == PackInfo::PackFile && !config.adapters.empty())
            for (size_t f = 0; f < cp.files.size(); ++f) {
                stopIfClosing();
                CatalogItem* top = nullptr;
                std::vector<CatalogItem*> parts;
                for (auto& r : cp.items)
                    if (r.file == (int)f) {
                        if (r.entry < 0) top = top ? top : &r;
                        else parts.push_back(&r);
                    }
                if (!top) continue;
                const std::string& path = cp.files[f].path;
                std::vector<uint8_t> bytes;
                std::vector<zip::Entry> under;
                for (auto& e : entries)
                    if (e.name == path) bytes = e.data;
                    else if (e.name.rfind(path + "/", 0) == 0) under.push_back({e.name.substr(path.size() + 1), e.data, e.modified});
                std::vector<uint8_t> syx;
                const Adapter* a = nullptr;
                if (cp.files[f].format == "synp" || cp.files[f].format == "fsvr") {
                    Patch patch;
                    std::string err;
                    if (!(under.empty() ? synp::read(bytes, patch, err) : fromEntries(std::move(under), patch, err))) continue;
                    if (top->payload.empty()) top->payload = payloadTypes(patch);
                    syx = sysex(patch);
                    a = adapterForSynth(top->synth);
                    if (!a && !syx.empty()) a = adapterForFile(kSysex, syx, nullptr);
                } else if (!bytes.empty()) {
                    syx = std::move(bytes);
                    a = adapterForFile(baseOf(path), syx, nullptr);
                }
                std::vector<Adapter::Item> items;
                if (!a || syx.empty() || !a->contents(syx, items) || items.empty()) continue;
                if (items.size() == 1 || items[0].kind == top->kind) top->generated = mergedGenerated(items[0].generated, top->generated);
                // An index row's kind patch is its default: it says no kind.
                bool alike = items.size() == parts.size();
                for (auto* e : parts)
                    alike = alike && e->entry < (int)items.size() &&
                            (e->kind == "patch" || items[(size_t)e->entry].kind.empty() || e->kind == items[(size_t)e->entry].kind);
                if (alike)
                    for (auto* e : parts) e->generated = mergedGenerated(items[(size_t)e->entry].generated, e->generated);
            }
        for (auto& r : cp.items) r.flags |= packBits;
        record.set("uids", uids);
        record.set("demoted", demoted);
        record.set("problems", probs);
        return cp;
    }

    for (auto& f : p.files) {
        stopIfClosing();
        const std::string name = baseOf(f.path);
        std::vector<uint8_t> bytes;
        bool read = false;
        const fs::path abs = p.kind == PackInfo::Named ? fs::path() : absolute(p.source, inSource(p, f.path));
        if (f.kind != FileInfo::Exploded) {
            read = p.kind == PackInfo::Named ? src.read && src.read(inSource(p, f.path), bytes) : readBytes(abs, bytes);
            if (!read) {
                say(f.path, "cannot be read");
                if (p.kind != PackInfo::Named) unread.items.push_back(Value::string(f.path));
                continue;
            }
        }
        CatalogFile cf;
        cf.path = f.path;
        cf.section = f.section;
        cf.format = f.kind == FileInfo::Exploded ? "synp" : extOf(name);
        cf.size = (int64_t)bytes.size();
        if (f.kind != FileInfo::Exploded) cf.hash = sha256Hex(bytes);
        const int fileAt = (int)cp.files.size();

        if (f.kind == FileInfo::Raw) {
            cp.files.push_back(cf);
            const std::string fileKey = hashKey(bytes);
            const Value* own = p.itemsJson.get(f.path);
            Adapter::Sniffed sniffed;
            const Adapter* a = adapterForFile(name, bytes, &sniffed);
            std::vector<Adapter::Item> items;
            if (a) a->contents(bytes, items);
            CatalogItem row;
            row.file = fileAt;
            row.flags = packBits;
            const int parent = (int)cp.items.size();
            if (items.size() == 1) {
                fromAdapter(row, items[0]);
                row.key = hashKey(items[0].bytes);
                if (own) applyMembers(row, *own, true);
                cp.items.push_back(row);
                continue;
            }
            row.key = fileKey;
            row.name = stemOf(name);
            row.kind = items.empty() ? "file" : "bank";
            row.synth = sniffed.synth;
            if (own) applyMembers(row, *own, true);
            cp.items.push_back(row);
            if (!items.empty()) {
                for (size_t n = 0; n < items.size(); ++n) {
                    CatalogItem e;
                    fromAdapter(e, items[n]);
                    if (e.synth.empty()) e.synth = row.synth;
                    if (own) applyMembers(e, *own, false);
                    if (const Value* mine = p.itemsJson.get(f.path + "#" + std::to_string(n))) applyMembers(e, *mine, true);
                    e.key = hashKey(items[n].bytes);
                    e.file = fileAt;
                    e.entry = (int)n;
                    e.parent = parent;
                    e.flags = packBits;
                    cp.items.push_back(std::move(e));
                }
            } else {
                // What items.json says of its entries, <file>#<n>, in order of n.
                std::vector<std::pair<int, const Value*>> entries;
                for (auto& m : p.itemsJson.members)
                    if (m.first.rfind(f.path + "#", 0) == 0) {
                        const std::string n = m.first.substr(f.path.size() + 1);
                        if (!n.empty() && n.find_first_not_of("0123456789") == std::string::npos) entries.push_back({std::stoi(n), &m.second});
                    }
                std::sort(entries.begin(), entries.end(), [](auto& x, auto& y) { return x.first < y.first; });
                for (auto& en : entries) {
                    CatalogItem e;
                    e.kind = "file";
                    e.synth = row.synth;
                    if (own) applyMembers(e, *own, false);
                    applyMembers(e, *en.second, true);
                    e.key = fileKey + "#" + std::to_string(en.first);
                    e.file = fileAt;
                    e.entry = en.first;
                    e.parent = parent;
                    e.flags = packBits;
                    cp.items.push_back(std::move(e));
                }
            }
            continue;
        }

        // A .synp, an .fsvr or an exploded patch.
        Patch patch;
        std::string err;
        bool ok;
        if (f.kind == FileInfo::Exploded) {
            std::vector<zip::Entry> entries;
            ok = folderEntries(abs, entries);
            if (ok) {
                cf.content = content(entries);
                int64_t size = 0;
                for (auto& e : entries) size += (int64_t)e.data.size();
                cf.size = size;
                ok = fromEntries(std::move(entries), patch, err);
            }
        } else {
            ok = synp::read(bytes, patch, err);
            if (ok && zip::is(bytes)) fileContent(bytes, cf.content);
        }
        if (!ok) {
            say(f.path, "a damaged patch" + (err.empty() ? std::string() : ": " + err));
            continue;
        }
        cp.files.push_back(cf);
        std::string uid = patch.text("uid");
        bool demote = false;
        if (!uid.empty() && isUid(uid)) {
            uids.items.push_back(Value::array({Value::string(f.path), Value::string(uid)}));
            if (claimed.count(uid)) {
                demote = true;
                demoted.items.push_back(Value::string(f.path));
                say(f.path, "a duplicate uid");
            } else {
                claimed[uid] = p.slug + ":" + f.path;
            }
        } else {
            uid.clear();
        }
        if (demote) uid.clear();
        CatalogItem row;
        row.file = fileAt;
        row.key = !uid.empty() ? uidKey(uid) : "pack:" + p.slug + ":" + f.path;
        row.name = patch.text("name");
        if (row.name.empty()) row.name = stemOf(name);
        row.kind = patch.text("kind");
        row.synth = patch.text("synth");
        const std::vector<uint8_t> syx = sysex(patch);
        Adapter::Sniffed sniffed;
        const Adapter* a = adapterForSynth(row.synth);
        if (!a && !syx.empty()) a = adapterForFile(kSysex, syx, &sniffed);
        if (row.kind.empty()) row.kind = !sniffed.kind.empty() ? sniffed.kind : "patch";
        if (row.synth.empty()) row.synth = sniffed.synth;
        row.category = patch.list("category");
        row.categoryNative = patch.text("categoryNative");
        row.creators = patch.list("creators");
        row.tags = patch.list("tags");
        // What an adapter reads in the payload: the patch itself as its first item when that is of the patch's kind
        // (an FS1R performance, then its voices), and the items in its contents' places.
        std::vector<Adapter::Item> items;
        const bool adapted = a && !syx.empty() && a->contents(syx, items) && !items.empty();
        const bool itself = adapted && (items.size() == 1 || items[0].kind == row.kind);
        row.generated = mergedGenerated(itself ? items[0].generated : std::vector<std::string>{}, generatedTags(patch.meta));
        row.group = patch.text("group");
        row.variant = patch.text("variant");
        if (const Value* v = patch.meta.get("primary")) row.primary = v->type == Value::Bool && v->b;
        row.flags = packBits | flagBitsOf(patch.list("flags"));
        row.preview = patch.entry("preview.ogg") != nullptr;
        row.payload = payloadTypes(patch);
        const int parent = (int)cp.items.size();
        cp.items.push_back(row);
        const Value* contents = patch.meta.get("contents");
        if (contents && contents->type == Value::Array && !contents->items.empty()) {
            // The adapter's items stand for the contents only when it lists as many, of the same kinds.
            bool alike = adapted && items.size() == contents->items.size();
            for (size_t n = 0; alike && n < items.size(); ++n) {
                const Value* k = contents->items[n].get("kind");
                alike = !k || k->str().empty() || items[n].kind.empty() || k->str() == items[n].kind;
            }
            for (size_t n = 0; n < contents->items.size(); ++n) {
                const Value& c = contents->items[n];
                CatalogItem e;
                e.name = c.get("name") ? c.get("name")->str() : "";
                e.kind = c.get("kind") ? c.get("kind")->str() : "";
                if (e.kind.empty()) e.kind = "patch";
                e.synth = c.get("synth") ? c.get("synth")->str() : row.synth;
                e.part = partOf(c.get("part"));
                if (e.part >= 1) e.program = e.part;
                e.key = !uid.empty() ? uidKey(uid, (int)n) : row.key + "#" + std::to_string(n);
                e.file = fileAt;
                e.entry = (int)n;
                e.parent = parent;
                e.flags = row.flags;
                if (alike) e.generated = items[n].generated;
                cp.items.push_back(std::move(e));
            }
        } else if (adapted) {
            if (items.size() > 1)
                for (size_t n = 0; n < items.size(); ++n) {
                    CatalogItem e;
                    fromAdapter(e, items[n]);
                    if (e.synth.empty()) e.synth = row.synth;
                    e.key = !uid.empty() ? uidKey(uid, (int)n) : hashKey(items[n].bytes);
                    e.file = fileAt;
                    e.entry = (int)n;
                    e.parent = parent;
                    e.flags = row.flags;
                    cp.items.push_back(std::move(e));
                }
        }
    }
    record.set("uids", uids);
    record.set("demoted", demoted);
    record.set("problems", probs);
    if (!unread.items.empty()) record.set("unread", unread);
    return cp;
}

// ---- a look --------------------------------------------------------------------------------------------------------

namespace {

// While a pack's rows are taken out and put in for a look that may stop, SQLite asks every few thousand steps whether
// to go on. Told no, because the library closes, it ends the statement with SQLITE_INTERRUPT and rolls the
// transaction back by itself, so the pack is in the catalog as it was. Taking out a pack of 126,695 items takes some
// 25 s, which closing waited for.
class StopsWithLibrary {
public:
    StopsWithLibrary(sqlite3* db, const std::atomic<bool>& quit, bool on) : db_(on ? db : nullptr) {
        if (db_) sqlite3_progress_handler(db_, 4000, [](void* q) { return static_cast<const std::atomic<bool>*>(q)->load() ? 1 : 0; },
                                          const_cast<std::atomic<bool>*>(&quit));
    }
    ~StopsWithLibrary() {
        if (db_) sqlite3_progress_handler(db_, 0, nullptr, nullptr);
    }
    StopsWithLibrary(const StopsWithLibrary&) = delete;
    StopsWithLibrary& operator=(const StopsWithLibrary&) = delete;

private:
    sqlite3* db_;
};

} // namespace

Value Library::Core::look(bool force, const std::set<std::string>& again, bool mayStop) {
    struct Stops {
        bool& flag;
        const bool before;
        Stops(bool& f, bool now) : flag(f), before(f) { flag = now; }
        ~Stops() { flag = before; }
    } stops(lookStops, mayStop);
    std::vector<PackInfo> found;
    std::vector<Value> walkProblems;
    walk(found, walkProblems);
    for (auto& p : found) {
        stopIfClosing();
        stampOf(p);
    }
    // The packs as found, for reads answered while their rows go in.
    packs = found;
    bySlug.clear();
    for (size_t k = 0; k < packs.size(); ++k) bySlug[packs[k].slug] = k;
    std::map<std::string, std::string> stamps;
    {
        Stmt s(db, "SELECT slug, stamp FROM packs");
        while (s.row()) stamps[s.str(0)] = s.str(1);
    }
    std::set<std::string> present;
    for (auto& p : found) present.insert(p.slug);
    const bool looked = ready;
    std::map<std::string, std::string> now;
    for (auto& was : seen)
        if (looked && !present.count(was.first) && !stamps.count(was.first)) others.insert(was.first);
    Value changed = Value::array();
    std::vector<Value> all = walkProblems;
    // When the library closes while this look goes on, it ends between two packs, between two files of the pack it is
    // reading, or in the middle of putting a pack's rows in; that pack is then in the catalog as it was. Each pack goes
    // in by a transaction of its own, so the catalog holds the ones done, under their stamps, and the next look reads
    // the others.
    bool closing = false;
    // Packs that are gone go first, so their places are free for the new ones.
    for (auto& st : stamps) {
        if (present.count(st.first)) continue;
        if ((closing = lookEnds())) break;
        std::string err;
        execSql(db, "BEGIN IMMEDIATE");
        bool out;
        {
            StopsWithLibrary stops(db, quit, lookStops);
            out = catalogRemoveRows(db, st.first, err);
        }
        if (!out && lookEnds()) {
            execSql(db, "ROLLBACK");
            closing = true;
            break;
        }
        Stmt del(db, "DELETE FROM meta WHERE key = ?");
        del.text("library:" + st.first).run();
        execSql(db, "COMMIT");
        changed.items.push_back(Value::string(st.first));
    }
    std::map<std::string, std::string> claimed;
    const int total = (int)found.size();
    int done = 0;
    for (auto& p : found) {
        if (closing || (closing = lookEnds())) break;
        Value record;
        bool have = false;
        {
            Stmt s(db, "SELECT value FROM meta WHERE key = ?");
            s.text("library:" + p.slug);
            if (s.row()) have = json::parse(s.str(0), record) && record.type == Value::Object;
        }
        const auto was = claimed;
        bool need = force || again.count(p.slug) || !have || !stamps.count(p.slug) || stamps[p.slug] != p.stamp;
        if (!need) {
            // Its rows hold unless a uid of its files is claimed now by another file, or freed.
            std::vector<std::string> demotedNow;
            if (const Value* uids = record.get("uids"))
                for (auto& u : uids->items) {
                    if (u.items.size() < 2) continue;
                    const std::string uid = u.items[1].str();
                    if (claimed.count(uid)) demotedNow.push_back(u.items[0].str());
                    else claimed[uid] = p.slug + ":" + u.items[0].str();
                }
            const Value* d = record.get("demoted");
            if ((d ? d->stringList() : std::vector<std::string>{}) != demotedNow) need = true;
            // A file another program held then may be let go now, its stamp the same.
            if (const Value* unread = record.get("unread"))
                for (auto& path : unread->items) need = need || canRead(absolute(p.source, inSource(p, path.str())));
        }
        if (need) {
            claimed = was;
            Value fresh = Value::object();
            CatalogPack cp;
            try {
                cp = rowsOf(p, claimed, fresh);
            } catch (Closing&) {
                closing = true;
                break;
            }
            std::string err;
            bool ok = execSql(db, "BEGIN IMMEDIATE", &err) && execSql(db, "PRAGMA defer_foreign_keys = ON", &err);
            if (ok) {
                int64_t place = 0;
                {
                    Stmt id(db, "SELECT id FROM packs WHERE slug = ?");
                    id.text(p.slug);
                    if (id.row()) place = id.i64(0);
                }
                if (!place) {
                    Stmt ids(db, "SELECT id FROM packs ORDER BY id");
                    place = 1;
                    while (ids.row() && ids.i64(0) == place) ++place;
                }
                {
                    StopsWithLibrary stops(db, quit, lookStops);
                    ok = catalogRemoveRows(db, p.slug, err) && catalogPutRows(db, cp, place, err);
                }
                if (ok) {
                    putAnswers(place * catalogPackSpan(), (place + 1) * catalogPackSpan());
                    Stmt put(db, "INSERT OR REPLACE INTO meta (key, value) VALUES (?, ?)");
                    ok = put.text("library:" + p.slug).text(json::stringify(fresh, 0)).run();
                }
                ok = ok && execSql(db, "COMMIT", &err);
                if (!ok) execSql(db, "ROLLBACK");
            }
            if (!ok && lookEnds()) {
                closing = true;   // stopped, and rolled back: not a problem of the pack's
                break;
            }
            if (!ok) all.push_back(problem(p.slug, "", "not put in the catalog: " + err));
            record = fresh;
            changed.items.push_back(Value::string(p.slug));
        }
        const Value* unread = record.get("unread");
        const std::string& is = now[p.slug] = p.stamp + (unread ? json::stringify(*unread, 0) : "");
        if (need) others.erase(p.slug);
        else if (looked && (!seen.count(p.slug) || seen[p.slug] != is)) others.insert(p.slug);
        if (const Value* probs = record.get("problems"))
            for (auto& pr : probs->items) all.push_back(pr);
        Value ev = Value::object();
        ev.set("event", Value::string("indexing"));
        ev.set("done", Value::number(++done));
        ev.set("total", Value::number(total));
        if (!ready) {
            send(ev);
            serveReads();
        }
    }
    packs = std::move(found);
    bySlug.clear();
    for (size_t k = 0; k < packs.size(); ++k) bySlug[packs[k].slug] = k;
    problems = all;
    // The packs put in have new rows, which the user's tags go on: also when the look ends here, since the next one
    // may find nothing changed and would leave them without.
    const bool freshTags = mayStop && freshState();
    if (!changed.items.empty() || freshTags) putUserTags();
    if (closing) throw Closing();
    seen = std::move(now);
    // The look that follows a write leaves what it finds of others' to the library's next one.
    if (!mayStop) {
        for (auto& slug : changed.items)
            if (!again.count(slug.str())) others.insert(slug.str());
    } else {
        for (auto& slug : others) changed.items.push_back(Value::string(slug));
        others.clear();
    }
    if (mayStop && otherState) {
        otherState = false;
        Value ev = Value::object();
        ev.set("event", Value::string("changed"));
        ev.set("packs", Value::array());
        ev.set("keys", Value::array());
        ev.set("why", Value::string("state"));
        send(ev);
    }
    Value out = Value::object();
    out.set("changed", changed);
    Value probs = Value::array();
    for (auto& pr : problems) probs.items.push_back(pr);
    out.set("problems", probs);
    return out;
}

// The state read again when another process wrote it; one that cannot be read now is for the next look.
bool Library::Core::freshState() {
    try {
        return readState(false);
    } catch (Failure&) {
        return false;
    }
}

void Library::Core::putUserTags() {
    execSql(db, "BEGIN IMMEDIATE");
    execSql(db, "DELETE FROM tags WHERE source = 'user'");
    Catalog cat(db);
    Stmt put(db, "INSERT INTO tags (item, source, key, value) VALUES (?, 'user', ?, ?)");
    for (auto& m : state.items().members) {
        const std::vector<std::string> tags = state.tags(m.first);
        if (tags.empty()) continue;
        for (int64_t id : cat.idsOfKeys({m.first}))
            for (auto& t : tags) {
                const Tag tag = parseTag(t);
                put.number(id).text(tag.key).text(tag.value).run();
            }
    }
    execSql(db, "COMMIT");
}

// ---- keys ----------------------------------------------------------------------------------------------------------

std::vector<Found> Library::Core::find(const std::string& key) {
    std::vector<Found> out;
    {
        Stmt s(db, "SELECT i.id, p.slug, f.path, i.entry FROM items i JOIN packs p ON p.id = i.pack JOIN files f ON f.id = i.file "
                   "WHERE i.key = ? ORDER BY i.id");
        s.text(key);
        while (s.row()) out.push_back({s.str(1), s.str(2), s.isNull(3) ? -1 : (int)s.i64(3), s.i64(0)});
    }
    if (!out.empty()) return out;
    const size_t hash = key.rfind('#');
    if (hash == std::string::npos || hash + 1 >= key.size() || key.find_first_not_of("0123456789", hash + 1) != std::string::npos) return out;
    const std::string base = key.substr(0, hash);
    const int n = std::stoi(key.substr(hash + 1));
    Stmt s(db, "SELECT e.id, p.slug, f.path FROM items i JOIN items e ON e.parent = i.id JOIN packs p ON p.id = i.pack JOIN files f ON f.id = i.file "
               "WHERE i.key = ? AND i.entry IS NULL AND e.entry = ? AND e.key IS NULL ORDER BY e.id");
    s.text(base).number(n);
    while (s.row()) out.push_back({s.str(1), s.str(2), n, s.i64(0)});
    return out;
}

Found Library::Core::findOne(const std::string& key) {
    const std::vector<Found> all = find(key);
    if (all.empty()) {
        Value extra = Value::object();
        extra.set("key", Value::string(key));
        fail("not-found", "no item has the key " + key, extra);
    }
    std::set<std::pair<std::string, std::string>> files;
    Value items = Value::array();
    for (auto& f : all)
        if (files.insert({f.slug, f.path}).second) {
            Value it = Value::object();
            it.set("pack", Value::string(f.slug));
            it.set("path", Value::string(f.path));
            items.items.push_back(it);
        }
    if (files.size() > 1) {
        Value extra = Value::object();
        extra.set("key", Value::string(key));
        extra.set("items", items);
        fail("ambiguous", "the key " + key + " names " + std::to_string(files.size()) + " files", extra);
    }
    return all.front();
}

Found Library::Core::findItem(const Value& item) {
    const std::string slug = item.get("pack") ? item.get("pack")->str() : "";
    const std::string path = item.get("path") ? item.get("path")->str() : "";
    if (slug.empty() || path.empty()) fail("bad-request", "an item needs pack and path");
    Stmt s(db, "SELECT i.id FROM items i JOIN packs p ON p.id = i.pack JOIN files f ON f.id = i.file "
               "WHERE p.slug = ? AND f.path = ? AND i.entry IS NULL ORDER BY i.id LIMIT 1");
    s.text(slug).text(path);
    if (!s.row()) {
        Value extra = Value::object();
        extra.set("pack", Value::string(slug));
        extra.set("path", Value::string(path));
        fail("not-found", "no patch at " + slug + " " + path, extra);
    }
    return {slug, path, -1, s.i64(0)};
}

std::vector<std::pair<int, std::string>> Library::Core::keysAt(const std::string& slug, const std::string& path) {
    std::vector<std::pair<int, std::string>> out;
    std::string patchKey;
    Stmt s(db, "SELECT i.entry, i.key FROM items i JOIN packs p ON p.id = i.pack JOIN files f ON f.id = i.file "
               "WHERE p.slug = ? AND f.path = ? ORDER BY i.id");
    s.text(slug).text(path);
    while (s.row()) {
        const int entry = s.isNull(0) ? -1 : (int)s.i64(0);
        std::string key = s.str(1);
        if (entry < 0) patchKey = key;
        else if (s.isNull(1)) key = patchKey + "#" + std::to_string(entry);
        out.push_back({entry, key});
    }
    return out;
}

bool Library::Core::keyListed(const std::string& key) { return !find(key).empty(); }

} // namespace synp
