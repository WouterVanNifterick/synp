// SPDX-License-Identifier: MIT
// library_tx.h - a write while it is made (spec/library.md, 8.1): the file operations carried out one by one and put
// back in reverse when one fails, the user's state carried to an item's new key, and the journal entry at its end.
// Shared by the writes and the management tools; not installed.
#pragma once
#include "library_core.h"
#include <algorithm>
#include <fstream>
#include <map>

namespace synp {

namespace lib {

std::string needString(const Value& r, const char* name);
std::string optString(const Value& r, const char* name);
bool optBool(const Value& r, const char* name, bool def);
int64_t optNumber(const Value& r, const char* name, int64_t def);
std::vector<std::string> optStrings(const Value& r, const char* name);
std::vector<std::string> needStrings(const Value& r, const char* name);


inline bool sameValue(const Value& a, const Value& b) { return json::stringify(a, 0) == json::stringify(b, 0); }

// What the user's state holds for a member when it holds nothing.
inline Value stateDefault(const std::string& member) {
    if (member == "star") return Value::boolean(false);
    if (member == "rating" || member == "mark") return Value::number(0);
    if (member == "junk") return Value::boolean(false);
    if (member == "tags" || member == "hidden") return Value::array();
    return Value();
}

inline std::vector<uint8_t> bytesOfText(const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); }

// A member named bytes as the binding passes it, or as base64 text.
inline std::vector<uint8_t> bytesMember(const Value& v, const char* name) {
    const Value* b = v.get(name);
    if (b && b->type == Value::Bytes) return b->bytes;
    std::vector<uint8_t> out;
    if (b && b->type == Value::String && json::unbase64(b->s, out)) return out;
    fail("bad-request", std::string("needs ") + name + ", bytes");
}

// A request as the journal keeps it: each bytes member the SHA-256 of its bytes.
inline Value hashedRequest(const Value& v) {
    if (v.type == Value::Bytes) return Value::string(sha256Hex(v.bytes));
    Value out = v;
    if (v.type == Value::Array)
        for (auto& item : out.items) item = hashedRequest(item);
    if (v.type == Value::Object)
        for (auto& m : out.members) {
            if (m.first == "bytes" && m.second.type == Value::String) {
                std::vector<uint8_t> raw;
                if (json::unbase64(m.second.s, raw)) m.second = Value::string(sha256Hex(raw));
            } else {
                m.second = hashedRequest(m.second);
            }
        }
    return out;
}

// What a file holds, as a write's content says it: a patch's content hash, else the SHA-256 of its bytes.
inline std::string contentOfBytes(const std::vector<uint8_t>& bytes) {
    std::string c;
    if (zip::is(bytes) && fileContent(bytes, c)) return c;
    return sha256Hex(bytes);
}

// A pack file is no patch: what it holds is the SHA-256 of its bytes, not a hash of each of its entries (8.5).
inline bool packFileName(const std::string& name) {
    const std::string e = extOf(name);
    return e == "synpack" || e == "fs1xpack";
}

inline std::string contentAt(const fs::path& p) {
    std::error_code ec;
    if (fs::is_directory(p, ec)) {
        std::vector<zip::Entry> entries;
        if (!folderEntries(p, entries)) return "";
        return content(entries);
    }
    std::vector<uint8_t> bytes;
    if (!readBytes(p, bytes)) return "";
    return packFileName(p.filename().u8string()) ? sha256Hex(bytes) : contentOfBytes(bytes);
}

// On disk, or among a pack file's files a write has not put in its work folder yet (8.5).
inline bool there(const fs::path& p) {
    std::error_code ec;
    return fs::exists(fs::symlink_status(p, ec)) || (pending && pending->has(p));
}


[[noreturn]] inline void readOnly(const PackInfo& p) {
    Value extra = Value::object();
    extra.set("reason", Value::string(p.reason));
    extra.set("pack", Value::string(p.slug));
    fail("read-only", p.slug + " may not change (" + p.reason + ")", extra);
}

[[noreturn]] inline void notFoundPack(const std::string& slug) {
    Value extra = Value::object();
    extra.set("pack", Value::string(slug));
    fail("not-found", "no pack " + slug, extra);
}

[[noreturn]] inline void taken(const std::string& path) {
    Value extra = Value::object();
    extra.set("path", Value::string(path));
    fail("exists", path + " is taken", extra);
}


} // namespace lib

using namespace lib;

// ---- a write while it is made ---------------------------------------------------------------------------------------

struct Library::Core::Tx {
    Core& c;
    bool dry;
    int64_t id;
    std::vector<Op> ops;           // as the change lists them
    std::vector<Op> done;          // carried out, for a rollback
    Value state = Value::array();
    Value keys = Value::array();
    Value meta = Value::array();
    std::set<std::string> slugs;   // packs changed
    State stateBefore;
    bool stateWritten = false;
    std::map<Place, std::vector<std::pair<int, std::string>>> keysBefore;
    std::vector<std::pair<Place, Place>> carried;
    std::set<std::pair<int, std::string>> histories;   // source, uid
    bool carry = true;

    // ---- a pack file a write goes inside (8.5): its files in a work folder while the write is made
    struct Staged {
        std::string slug, finalSlug;     // finalSlug: the one it has when the write is done (renamePack)
        int source = 0;
        std::string fileIn, newFileIn;   // the pack file's path in its source, and the one it is written at
        std::string workIn;              // its files while the write is made
        std::string id;                  // the folder its entries go under
        PackInfo was;                    // as the look found it
        bool open = true, changed = false;
    };
    std::vector<Staged> staged;
    Pending pend;                        // their files not in the work folders yet
    bool hidden = false;                 // the ops recorded now are the journal's, not the answer's

    Tx(Core& core, bool dryRun, int64_t journalId) : c(core), dry(dryRun), id(journalId), stateBefore(core.state) {
        c.writing = this;
        pending = &pend;
    }
    ~Tx() {
        closeStaged(false);
        c.writing = nullptr;
        pending = nullptr;
    }
    // A pack file's files at a path or under it, put in its work folder before a write touches them.
    void materialize(int src, const std::string& in) {
        if (!pend.files.empty()) pend.materialize(abs(src, in));
    }
    Tx(const Tx&) = delete;
    Tx& operator=(const Tx&) = delete;

    static bool under(const std::string& path, const std::string& dir) { return path == dir || path.rfind(dir + "/", 0) == 0; }
    Staged* stagedAt(int src, const std::string& in) {
        for (auto& s : staged)
            if (s.source == src && under(in, s.workIn)) return &s;
        return nullptr;
    }

    // The pack taken as a folder, its work folder, until the write is done: the pack's own files beside its patches on
    // disk, the rest in pend until a write touches them.
    const PackInfo& stage(const std::string& slug) {
        PackInfo& p = c.packs[c.bySlug.at(slug)];
        for (auto& s : staged)
            if (s.open && s.slug == slug) return p;
        Staged s;
        s.slug = s.finalSlug = slug;
        s.source = p.source;
        s.fileIn = s.newFileIn = p.inSource;
        s.id = p.id;
        s.was = p;
        s.workIn = ".synp-work/" + std::to_string(id) + "/" + std::to_string(staged.size());
        std::error_code ec;
        if (std::none_of(staged.begin(), staged.end(), [&](const Staged& o) { return o.source == s.source; }))
            fs::remove_all(abs(s.source, ".synp-work"), ec);   // what a write that did not end left there
        std::vector<zip::Entry> entries;
        if (!packFileEntries(abs(s.source, s.fileIn), entries)) fail("io", "cannot read " + s.fileIn);
        staged.push_back(s);
        // Each exploded patch is put as one .synp, zipped, which the pack file is made of again exploded: a file is
        // what costs on a disk, and a patch is what a write changes.
        std::map<std::string, std::vector<zip::Entry>> files;   // by path: one entry, or an exploded patch's
        std::set<std::string> folders;
        for (auto& e : entries) {
            if (e.name == "index.json") continue;   // made again when the write is done
            if (e.name.find(':') != std::string::npos) fail("io", s.fileIn + " holds an entry no folder can: " + e.name);
            size_t cut = std::string::npos;
            for (size_t a = 0; a < e.name.size();) {
                const size_t slash = e.name.find('/', a);
                if (slash == std::string::npos) break;
                if (extOf(e.name.substr(a, slash - a)) == "synp") {
                    cut = slash;
                    break;
                }
                a = slash + 1;
            }
            if (cut == std::string::npos) files[e.name].push_back(std::move(e));
            else {
                folders.insert(e.name.substr(0, cut));
                files[e.name.substr(0, cut)].push_back({e.name.substr(cut + 1), std::move(e.data), e.modified});
            }
        }
        std::set<std::string> names;
        for (auto& [path, list] : files) {
            if (!names.insert(lowerAscii(path)).second || (!folders.count(path) && list.size() > 1))
                fail("io", s.fileIn + " holds two entries of one name: " + path);
            std::vector<uint8_t> bytes = folders.count(path) ? packZip(std::move(list), c.zipNow()) : std::move(list[0].data);
            const fs::path to = abs(s.source, joinPath(s.workIn, path));
            if (path.find('/') != std::string::npos || folders.count(path) || extOf(path) == "synp" || extOf(path) == "fsvr") {
                pend.add(to, std::move(bytes));   // on disk when a write touches it
                continue;
            }
            // The pack's own files beside its patches (its manifest, items.json, cover): on disk, as the walk reads them.
            fs::create_directories(to.parent_path(), ec);
            std::ofstream f(to, std::ios::binary | std::ios::trunc);
            if (!f || (!bytes.empty() && !f.write((const char*)bytes.data(), (std::streamsize)bytes.size())) || !f.flush())
                fail("io", "cannot write " + u8s(to));
        }
        if (!fs::is_directory(abs(s.source, s.workIn), ec)) fs::create_directories(abs(s.source, s.workIn), ec);
        p.kind = PackInfo::Folder;
        p.inSource = s.workIn;
        c.rewalk(p);
        return p;
    }

    // The file on disk an answer names for a path: for one in a pack file's work folder, the pack file, as a read names
    // it (6, 8.5); the work folder is gone when the answer is read.
    std::string answerFile(int src, const std::string& in) {
        if (const Staged* s = stagedAt(src, in)) return u8s(abs(s->source, s->newFileIn));
        return u8s(abs(src, in));
    }

    // A work folder's files as a pack file's entries under <id>/: each .synp exploded (format.md 7.2); the pack's
    // index.json and manifest are synpackBytes's.
    void workEntries(const fs::path& dir, const std::string& id, std::vector<zip::Entry>& out) {
        auto put = [&](const std::string& rel, std::vector<uint8_t> bytes) {
            if (rel == "index.json" || rel == kPackManifest || rel == "collection.json" || rel == "bank.json") return;
            std::vector<zip::Entry> inner;
            if (extOf(rel) == "synp" && zip::is(bytes) && zip::read(bytes, inner)) {
                for (auto& e : inner) out.push_back({id + "/" + rel + "/" + e.name, std::move(e.data), e.modified});
                return;
            }
            out.push_back({id + "/" + rel, std::move(bytes)});
        };
        for (auto& f : pend.under(dir)) put(f.at.lexically_relative(dir).generic_u8string(), std::move(f.bytes));
        std::error_code ec;
        std::vector<fs::path> files;
        for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = it->path().filename().u8string();
            if (name.empty() || name[0] == '.' || isLink(*it)) {
                if (it->is_directory(ec)) it.disable_recursion_pending();
                continue;
            }
            if (it->is_regular_file(ec)) files.push_back(it->path());
        }
        if (ec) fail("io", "cannot read " + u8s(dir) + ": " + ec.message());
        for (auto& f : files) {
            const std::string rel = f.lexically_relative(dir).generic_u8string();
            std::vector<uint8_t> bytes;
            if (!readBytes(f, bytes)) fail("io", "cannot read " + rel);
            put(rel, std::move(bytes));
        }
    }

    // Each pack file the write changed, made again whole of its work folder (8.5): the old one to the trash.
    void writePackFiles() {
        for (size_t k = 0; k < staged.size(); ++k) {
            if (!staged[k].open || !staged[k].changed) continue;
            const Staged s = staged[k];
            PackInfo& p = c.packs[c.bySlug.at(s.slug)];
            c.rewalk(p);
            std::vector<zip::Entry> entries;
            workEntries(abs(s.source, s.workIn), s.id, entries);
            Value manifest = p.hasManifest ? p.manifest : Value::object();
            const std::vector<uint8_t> bytes = c.synpackBytes(p, nullptr, manifest, s.id, std::move(entries));
            hidden = true;
            trash(s.source, s.fileIn, s.slug, "");   // a pack file a write changed is never the same bytes
            write(s.source, s.newFileIn, bytes, s.finalSlug, "");
            hidden = false;
        }
    }

    // Each pack file as the look found it again, and the work folders gone. With keep, what the write took out of a pack
    // and put nothing in the place of stays in the trash, for longer than the pack file's copy does (pruneTrash).
    void closeStaged(bool keep) {
        std::set<int> sources;
        for (auto& s : staged) {
            sources.insert(s.source);
            if (!s.open) continue;
            s.open = false;
            if (auto it = c.bySlug.find(s.slug); it != c.bySlug.end() && c.packs[it->second].inSource == s.workIn) c.packs[it->second] = s.was;
            for (auto& o : ops)
                if (keep && o.op == "trash" && o.source == s.source && under(o.path, s.workIn) && !there(abs(o.source, o.path)) && there(abs(o.source, o.to)))
                    moveRetry(abs(o.source, o.to), abs(o.source, trashPath(o.source, stemOf(s.fileIn) + o.path.substr(s.workIn.size()))));
            pend.drop(abs(s.source, s.workIn));
            std::error_code ec;
            fs::remove_all(abs(s.source, s.workIn), ec);
        }
        for (int src : sources) {
            std::error_code ec;
            fs::remove(abs(src, ".synp-work/" + std::to_string(id)), ec);
            fs::remove(abs(src, ".synp-work"), ec);
            fs::remove_all(abs(src, ".synp-trash/" + std::to_string(id) + "/.synp-work"), ec);
            fs::remove(abs(src, ".synp-trash/" + std::to_string(id)), ec);
        }
    }

    // The names each bank gives its new patches, one count for all this write saves there.
    std::map<std::string, Numbering> numbers;
    Numbering& numbersOf(const PackInfo& p) {
        auto it = numbers.find(p.slug);
        return it != numbers.end() ? it->second : numbers.emplace(p.slug, c.numberingOf(p)).first->second;
    }

    // The items.json of each pack this write changes, as it will be written when the write settles.
    std::map<std::string, Value> items;
    std::map<std::string, Place> itemsAt;
    Value& itemsOf(const PackInfo& p) {
        auto it = items.find(p.slug);
        if (it != items.end()) return it->second;
        itemsAt[p.slug] = {p.source, c.inSource(p, "items.json")};
        return items[p.slug] = p.hasItemsJson ? p.itemsJson : Value::object();
    }
    void flushItems() {
        for (auto& [slug, v] : items) replace(itemsAt[slug].source, itemsAt[slug].path, bytesOfText(json::stringify(v, 2) + "\n"), slug, "items.json");
        items.clear();
        itemsAt.clear();
    }

    fs::path abs(int src, const std::string& in) const { return c.absolute(src, in); }

    // The pack a path is in, and its path there: a pack file's own path is that pack's.
    void resolve(int src, const std::string& path, std::string& pack, std::string& inPack) const {
        for (auto& p : c.packs)
            if (p.source == src && p.kind == PackInfo::PackFile && p.inSource == path) {
                pack = p.slug;
                inPack.clear();
                return;
            }
        try {
            pack = c.packAt({src, path}, inPack).slug;
        } catch (Failure&) {
            inPack = path;
        }
    }
    void place(Op& o) {
        if (o.pack.empty()) resolve(o.source, o.path, o.pack, o.inPack);
        if (o.op == "move" && o.toPack.empty()) resolve(o.toSource, o.to, o.toPack, o.toInPack);
        if (!o.pack.empty()) slugs.insert(o.pack);
        if (!o.toPack.empty()) slugs.insert(o.toPack);
    }

    // An op in a work folder is the answer's; the journal keeps the pack file's own ops instead (8.5).
    void mark(Op& o) {
        o.journalOnly = hidden;
        if (hidden) return;
        Staged* s = stagedAt(o.source, o.path);
        Staged* t = o.op == "move" ? stagedAt(o.toSource, o.to) : nullptr;
        if (!s && !t) return;
        o.answerOnly = true;
        if (o.op == "same") return;
        if (s) s->changed = true;
        if (t) t->changed = true;
    }

    Op& record(Op o, const std::string& pack = "", const std::string& inPack = "") {
        if (!pack.empty()) {
            o.pack = pack;
            o.inPack = inPack;
        }
        place(o);
        mark(o);
        if (!dry) done.push_back(o);
        ops.push_back(std::move(o));
        return ops.back();
    }

    // The keys a file has now, before a write changes it, so that its state can follow them.
    void noteKeys(int src, const std::string& in) {
        const Place at{src, in};
        if (keysBefore.count(at)) return;
        try {
            std::string inPack;
            const PackInfo& p = c.packAt(at, inPack);
            keysBefore[at] = c.keysAt(p.slug, inPack);
        } catch (Failure&) {
            keysBefore[at] = {};
        }
    }
    void carryFrom(int src, const std::string& in, int toSrc, const std::string& to) {
        noteKeys(src, in);
        carried.push_back({{src, in}, {toSrc, to}});
    }

    void write(int src, const std::string& in, const std::vector<uint8_t>& bytes, const std::string& pack = "", const std::string& inPack = "") {
        Op o;
        o.op = "write";
        o.source = src;
        o.path = in;
        o.content = packFileName(in) ? sha256Hex(bytes) : contentOfBytes(bytes);
        o.size = (int64_t)bytes.size();
        materialize(src, in);
        if (!dry) writeWhole(abs(src, in), bytes);
        record(o, pack, inPack);
    }
    void same(int src, const std::string& in) {
        Op o;
        o.op = "same";
        o.source = src;
        o.path = in;
        place(o);
        mark(o);
        ops.push_back(o);
    }
    std::string trashPath(int src, const std::string& in) const {
        std::string to = ".synp-trash/" + std::to_string(id) + "/" + in;
        for (int n = 2; there(abs(src, to)); ++n)
            to = ".synp-trash/" + std::to_string(id) + "/" + joinPath(parentOf(in), stemOf(in) + " " + std::to_string(n) +
                                                                       (extOf(in).empty() ? "" : "." + baseOf(in).substr(baseOf(in).rfind('.') + 1)));
        return to;
    }
    std::string trash(int src, const std::string& in, const std::string& pack = "", const std::string& inPack = "") {
        materialize(src, in);
        if (!there(abs(src, in))) fail("not-found", "nothing at " + in);
        Op o;
        o.op = "trash";
        o.source = src;
        o.path = in;
        o.to = trashPath(src, in);
        std::error_code ec;
        o.folder = fs::is_directory(abs(src, in), ec);
        o.content = contentAt(abs(src, in));
        if (!dry) moveRetry(abs(src, in), abs(src, o.to));
        record(o, pack, inPack);
        return o.to;
    }
    std::string history(int src, const std::string& in, const std::string& uid) {
        materialize(src, in);
        std::vector<int> ns = c.historyOf(src, uid);
        int n = ns.empty() ? 1 : ns.back() + 1;
        for (auto& o : ops)   // versions this write already put there, when a dry run did not
            if (o.op == "history" && o.source == src && o.to.rfind(".synp-history/" + uid + "/", 0) == 0) n = std::max(n, std::stoi(stemOf(o.to)) + 1);
        Op o;
        o.op = "history";
        o.source = src;
        o.path = in;
        o.to = ".synp-history/" + uid + "/" + std::to_string(n) + ".synp";
        std::error_code ec;
        o.copy = fs::is_directory(abs(src, in), ec);
        o.content = contentAt(abs(src, in));
        histories.insert({src, uid});
        if (o.copy) {
            // An exploded patch: a zip of it in the history, and the folder in the trash.
            if (!dry) {
                std::vector<zip::Entry> entries;
                Patch patch;
                std::string err;
                if (!folderEntries(abs(src, in), entries) || !fromEntries(std::move(entries), patch, err)) fail("io", "cannot read " + in);
                writeWhole(abs(src, o.to), writeStored(patch, c.zipNow()));
            }
            record(o);
            trash(src, in);
        } else {
            if (!dry) moveRetry(abs(src, in), abs(src, o.to));
            record(o);
        }
        if (const Staged* s = stagedAt(src, in); s && !hidden) {
            // In a pack file: the journal's undo takes the version out of the history again, as for an exploded patch.
            Op h = o;
            h.copy = true;
            h.path = s->fileIn;
            h.pack = s->slug;
            h.inPack = in.substr(s->workIn.size() + 1);
            h.journalOnly = true;
            ops.push_back(h);
        }
        return o.to;
    }
    void move(int src, const std::string& in, int toSrc, const std::string& to) {
        materialize(src, in);
        // A taken path refuses the move, but for the file's own name in another case.
        if (!(src == toSrc && lowerAscii(in) == lowerAscii(to)) && there(abs(toSrc, to))) {
            std::string inPack;
            const PackInfo& p = c.packAt({toSrc, to}, inPack);
            Value extra = Value::object();
            extra.set("pack", Value::string(p.slug));
            extra.set("path", Value::string(inPack));
            fail("exists", inPack + " is taken", extra);
        }
        const Staged* s = stagedAt(src, in);
        const Staged* t = stagedAt(toSrc, to);
        if (!s != !t) {
            moveAcross(src, in, toSrc, to, s != nullptr);
            return;
        }
        Op o;
        o.op = "move";
        o.source = src;
        o.path = in;
        o.toSource = toSrc;
        o.to = to;
        o.content = contentAt(abs(src, in));
        if (!dry) moveRetry(abs(src, in), abs(toSrc, to));
        record(o);
    }
    // A move across a pack file's edge (8.5): the file is copied, and its side out of the pack file is journaled as a
    // folder's trash or write is. The answer lists the move.
    void moveAcross(int src, const std::string& in, int toSrc, const std::string& to, bool outOf) {
        Op o;
        o.op = "move";
        o.source = src;
        o.path = in;
        o.toSource = toSrc;
        o.to = to;
        o.content = contentAt(abs(src, in));
        place(o);
        mark(o);
        ops.push_back(o);
        std::error_code ec;
        if (outOf) {
            std::vector<uint8_t> bytes;
            if (fs::is_directory(abs(src, in), ec)) {   // an exploded patch, zipped as a .synp is
                std::vector<zip::Entry> entries;
                if (!folderEntries(abs(src, in), entries)) fail("io", "cannot read " + in);
                bytes = packZip(std::move(entries), c.zipNow());
            } else if (!readBytes(abs(src, in), bytes)) {
                fail("io", "cannot read " + in);
            }
            hidden = true;
            write(toSrc, to, bytes);
            hidden = false;
            if (!dry) fs::remove_all(abs(src, in), ec);
        } else {
            if (!dry) {
                fs::create_directories(abs(toSrc, to).parent_path(), ec);
                fs::copy(abs(src, in), abs(toSrc, to), fs::copy_options::recursive, ec);
                if (ec) fail("io", "cannot copy " + in + ": " + ec.message());
            }
            hidden = true;
            trash(src, in);
            hidden = false;
        }
    }

    // A file put back from the trash or the history.
    void restore(int src, const std::string& in, const std::string& from) {
        if (!there(abs(src, from))) {
            Value extra = Value::object();
            extra.set("path", Value::string(from));
            fail("gone", from + " is no longer there", extra);
        }
        if (there(abs(src, in))) {
            Value extra = Value::object();
            extra.set("path", Value::string(in));
            fail("conflict", in + " is taken", extra);
        }
        Op o;
        o.op = "restore";
        o.source = src;
        o.path = in;
        o.to = from;
        o.content = contentAt(abs(src, from));
        if (!dry) moveRetry(abs(src, from), abs(src, in));
        record(o);
    }
    // A file sent back to where a restore took it from.
    void unrestore(int src, const std::string& in, const std::string& to) {
        if (there(abs(src, to))) {
            Value extra = Value::object();
            extra.set("path", Value::string(to));
            fail("conflict", to + " is taken", extra);
        }
        Op o;
        o.op = to.rfind(".synp-history/", 0) == 0 ? "history" : "trash";
        o.source = src;
        o.path = in;
        o.to = to;
        o.content = contentAt(abs(src, in));
        if (!dry) moveRetry(abs(src, in), abs(src, to));
        record(o);
    }
    bool mkdir(int src, const std::string& in, const std::string& pack = "", const std::string& inPack = "") {
        if (there(abs(src, in))) return false;
        Op o;
        o.op = "mkdir";
        o.source = src;
        o.path = in;
        o.folder = true;
        if (!dry) {
            std::error_code ec;
            fs::create_directories(abs(src, in), ec);
            if (ec) fail("io", "cannot make " + in + ": " + ec.message());
        }
        record(o, pack, inPack);
        return true;
    }
    void rmdir(int src, const std::string& in) {
        std::error_code ec;
        if (!fs::is_directory(abs(src, in), ec) || !fs::is_empty(abs(src, in), ec) || pend.has(abs(src, in))) return;
        Op o;
        o.op = "rmdir";
        o.source = src;
        o.path = in;
        o.folder = true;
        if (!dry) fs::remove(abs(src, in), ec);
        record(o);
    }
    // A file replaced as a write replaces it: the same bytes are not written; others go to the trash first.
    bool replace(int src, const std::string& in, const std::vector<uint8_t>& bytes, const std::string& pack = "", const std::string& inPack = "") {
        materialize(src, in);
        if (there(abs(src, in))) {
            std::vector<uint8_t> now;
            if (readBytes(abs(src, in), now) && now == bytes) {
                same(src, in);
                return false;
            }
            trash(src, in, pack, inPack);
        }
        write(src, in, bytes, pack, inPack);
        return true;
    }

    // ---- the user's state
    void setState(const std::string& key, const std::string& member, const Value& to) {
        const Value* now = c.state.member(key, member);
        const Value from = now ? *now : stateDefault(member);
        if (sameValue(from, to)) return;
        c.state.setMember(key, member, sameValue(to, stateDefault(member)) ? nullptr : &to);
        Value s = Value::object();
        s.set("key", Value::string(key));
        s.set("member", Value::string(member));
        s.set("from", from);
        s.set("to", to);
        state.items.push_back(s);
    }

    // A colour's name, kept in the state's top level: an entry of the change with no key.
    void setMarkName(int color, const std::string& to) {
        const std::string from = c.state.markName(color);
        if (from == to) return;
        c.state.setMarkName(color, to);
        Value s = Value::object();
        s.set("member", Value::string("markName"));
        s.set("color", Value::number(color));
        s.set("from", Value::string(from));
        s.set("to", Value::string(to));
        state.items.push_back(s);
    }

    // The keys of the files that moved or changed, followed to where they are now.
    void carryKeys() {
        for (auto& [from, to] : carried) {
            std::vector<std::pair<int, std::string>> after;
            try {
                std::string inPack, slug;
                if (const Staged* s = stagedAt(to.source, to.path)) {   // in a pack file, written again
                    slug = s->finalSlug;
                    inPack = to.path == s->workIn ? std::string() : to.path.substr(s->workIn.size() + 1);
                } else {
                    slug = c.packAt(to, inPack).slug;
                }
                after = c.keysAt(slug, inPack);
            } catch (Failure&) {
                continue;
            }
            for (auto& [entry, oldKey] : keysBefore[from])
                for (auto& [e2, newKey] : after) {
                    if (e2 != entry || newKey == oldKey) continue;
                    Value k = Value::object();
                    k.set("from", Value::string(oldKey));
                    k.set("to", Value::string(newKey));
                    keys.items.push_back(k);
                    const Value* item = c.state.items().get(oldKey);
                    if (!item || item->type != Value::Object) continue;
                    const Value held = *item;
                    const bool copy = c.keyListed(oldKey);
                    for (auto& m : held.members) setState(newKey, m.first, m.second);
                    if (!copy)
                        for (auto& m : held.members) setState(oldKey, m.first, stateDefault(m.first));
                }
        }
        carried.clear();
        keysBefore.clear();
    }

    // What the write changed since a place in ops: the files and folders, and whether they are files alone.
    Written written(size_t from, bool& filesAlone) const {
        Written w;
        w.slugs = slugs;
        filesAlone = staged.empty();
        for (size_t k = from; k < ops.size(); ++k) {
            const Op& o = ops[k];
            if (o.op == "same") continue;
            filesAlone = filesAlone && !o.folder && o.op != "mkdir" && o.op != "rmdir";
            w.places.insert({o.source, o.path});
            if (o.op != "move") continue;
            w.places.insert({o.toSource, o.to});
            // Only the case of its name changed: on a disk that takes both for one, the old name is there still.
            if (o.source == o.toSource && lowerAscii(o.path) == lowerAscii(o.to)) filesAlone = false;
        }
        return w;
    }

    // The catalog as the files now are, and the state carried.
    size_t settled = 0;   // the ops the catalog has
    void settle() {
        flushItems();
        if (dry) return;
        writePackFiles();
        closeStaged(true);
        bool filesAlone = false;
        const Written w = written(settled, filesAlone);
        if (!filesAlone || (!w.places.empty() && !c.follow(w))) c.look(false, w);
        settled = ops.size();
        if (carry) carryKeys();
    }

    void putUserTags() {
        std::set<std::string> tagged;
        for (auto& s : state.items)
            if (s.get("member")->str() == "tags") tagged.insert(s.get("key")->str());
        if (tagged.empty()) return;
        if (!c.begin()) {
            c.tagsDue = true;
            return;
        }
        c.putUserTags(tagged);
        execSql(c.db, "COMMIT");
    }

    void rollback() {
        hidden = false;
        for (auto it = done.rbegin(); it != done.rend(); ++it) {
            const Op& o = *it;
            std::error_code ec;
            if (o.answerOnly && o.op != "history") continue;   // in a work folder, which goes
            try {
                if (o.op == "write") fs::remove_all(abs(o.source, o.path), ec);
                else if (o.op == "history" && o.copy) fs::remove(abs(o.source, o.to), ec);
                else if (o.op == "history" || o.op == "trash") moveRetry(abs(o.source, o.to), abs(o.source, o.path));
                else if (o.op == "move") moveRetry(abs(o.toSource, o.to), abs(o.source, o.path));
                else if (o.op == "restore") moveRetry(abs(o.source, o.path), abs(o.source, o.to));
                else if (o.op == "mkdir") fs::remove(abs(o.source, o.path), ec);
                else if (o.op == "rmdir") fs::create_directories(abs(o.source, o.path), ec);
            } catch (Failure&) {
            }
        }
        done.clear();
        closeStaged(false);
        c.state = stateBefore;
        try {
            if (stateWritten) c.writeState();
        } catch (Failure&) {
        }
        try {
            bool filesAlone;
            c.look(false, written(0, filesAlone));
        } catch (...) {
        }
    }

    Value opValue(const Op& o, bool internal) const {
        Value v = Value::object();
        v.set("do", Value::string(o.op));
        v.set("pack", Value::string(o.pack));
        v.set("path", Value::string(o.inPack));
        if (o.op == "move") {
            v.set("toPack", Value::string(o.toPack));
            v.set("toPath", Value::string(o.toInPack));
        } else if (o.op == "restore") {
            v.set("from", Value::string(o.to));
        } else if (!o.to.empty() && !((dry || o.answerOnly) && o.op == "trash")) {
            v.set("to", Value::string(o.to));
        }
        if (o.op == "write") {
            v.set("content", Value::string(o.content));
            v.set("size", Value::number((double)o.size));
        }
        if (internal) {
            v.set("source", Value::string(c.config.sources[(size_t)o.source].id));
            v.set("in", Value::string(o.path));
            if (o.op == "move") {
                v.set("toSource", Value::string(c.config.sources[(size_t)o.toSource].id));
                v.set("toIn", Value::string(o.to));
            }
            if (!o.content.empty()) v.set("content", Value::string(o.content));
            if (o.copy) v.set("copy", Value::boolean(true));
        }
        return v;
    }

    Value changeValue(bool internal, bool entry) const {
        Value ch = Value::object();
        Value files = Value::array();
        for (auto& o : ops)
            if (internal ? !o.answerOnly : !o.journalOnly) files.items.push_back(opValue(o, internal));
        ch.set("files", files);
        ch.set("meta", meta);
        ch.set("state", state);
        ch.set("keys", keys);
        ch.set("packs", Value::strings(std::vector<std::string>(slugs.begin(), slugs.end())));
        if (entry) ch.set("journal", Value::number((double)id));
        return ch;
    }

    bool changed() const {
        if (!state.items.empty()) return true;
        for (auto& o : ops)
            if (o.op != "same") return true;
        return false;
    }

    // The history past what the config keeps: the oldest version stays, the patch as it first was, and the newest (8.3).
    void pruneHistory() {
        const size_t keep = (size_t)std::max(0, c.config.history), first = keep > 1 ? 1 : 0;
        for (auto& [src, uid] : histories) {
            std::vector<int> ns = c.historyOf(src, uid);
            std::error_code ec;
            for (; ns.size() > keep; ns.erase(ns.begin() + (std::ptrdiff_t)first))
                fs::remove(abs(src, ".synp-history/" + uid + "/" + std::to_string(ns[first]) + ".synp"), ec);
        }
    }

    // The copies earlier entries left in the trash of each pack file this one wrote again (8.5). Runs before this write
    // is in the journal. An undo deletes none, so that the undo before it still works; a pack file that was only taken
    // away stays.
    void pruneTrash() {
        for (auto& o : ops) {
            if (o.op != "trash" || !packFileName(o.path) || !std::any_of(ops.begin(), ops.end(), [&](const Op& w) {
                    return w.op == "write" && w.source == o.source && w.path == o.path;
                }))
                continue;
            const std::string source = c.config.sources[(size_t)o.source].id;
            for (auto& entry : c.journal) {
                const Value* files = entry.get("change") ? entry.get("change")->get("files") : nullptr;
                std::vector<std::string> copies;
                bool again = false;
                for (auto& f : files ? files->items : std::vector<Value>{}) {
                    const Value *what = f.get("do"), *in = f.get("in"), *at = f.get("source"), *to = f.get("to");
                    if (!what || !in || !at || in->str() != o.path || at->str() != source) continue;
                    if (what->str() == "trash" && to) copies.push_back(to->str());
                    again |= what->str() == "write" || what->str() == "restore";
                }
                std::error_code ec;
                for (auto& copy : copies)
                    if (again) {
                        fs::remove(abs(o.source, copy), ec);
                        fs::remove(abs(o.source, copy).parent_path(), ec);   // its entry's folder, when it held nothing else
                    }
            }
        }
    }

    // Done: the catalog and state as the files now are, the journal entry written. Answers the change.
    Value commit(const Value& request, int64_t undoes) {
        flushItems();
        if (dry) return changeValue(false, false);
        settle();
        const bool entry = changed();
        if (!sameValue(Value::string(c.state.text()), Value::string(stateBefore.text()))) {
            c.writeState();
            stateWritten = true;
        }
        pruneTrash();
        if (entry) {
            Value e = Value::object();
            e.set("id", Value::number((double)id));
            e.set("at", Value::string(c.nowIso()));
            e.set("request", hashedRequest(request));
            e.set("change", changeValue(true, false));
            e.set("undoes", undoes > 0 ? Value::number((double)undoes) : Value());
            c.addToJournal(e);
        }
        putUserTags();
        pruneHistory();
        return changeValue(false, entry);
    }
};

} // namespace synp
