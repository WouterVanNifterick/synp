// SPDX-License-Identifier: MIT
// library_tx.h - a write while it is made (spec/library.md, 8.1): the file operations carried out one by one and put
// back in reverse when one fails, the user's state carried to an item's new key, and the journal entry at its end.
// Shared by the writes and the management tools; not installed.
#pragma once
#include "library_core.h"
#include <algorithm>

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

inline std::string contentAt(const fs::path& p) {
    std::error_code ec;
    if (fs::is_directory(p, ec)) {
        std::vector<zip::Entry> entries;
        if (!folderEntries(p, entries)) return "";
        return content(entries);
    }
    std::vector<uint8_t> bytes;
    if (!readBytes(p, bytes)) return "";
    return contentOfBytes(bytes);
}

inline bool there(const fs::path& p) {
    std::error_code ec;
    return fs::exists(fs::symlink_status(p, ec));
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
    std::map<Place, std::vector<std::pair<int, std::string>>> keysBefore;
    std::vector<std::pair<Place, Place>> carried;
    std::set<std::pair<int, std::string>> histories;   // source, uid
    bool carry = true;

    Tx(Core& core, bool dryRun, int64_t journalId) : c(core), dry(dryRun), id(journalId), stateBefore(core.state) {}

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

    void place(Op& o) {
        if (o.pack.empty()) {
            try {
                std::string in;
                o.pack = c.packAt({o.source, o.path}, in).slug;
                o.inPack = in;
            } catch (Failure&) {
                o.inPack = o.path;
            }
        }
        if (o.op == "move" && o.toPack.empty()) {
            try {
                std::string in;
                o.toPack = c.packAt({o.toSource, o.to}, in).slug;
                o.toInPack = in;
            } catch (Failure&) {
                o.toInPack = o.to;
            }
        }
        if (!o.pack.empty()) slugs.insert(o.pack);
        if (!o.toPack.empty()) slugs.insert(o.toPack);
    }

    Op& record(Op o, const std::string& pack = "", const std::string& inPack = "") {
        if (!pack.empty()) {
            o.pack = pack;
            o.inPack = inPack;
        }
        place(o);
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
        o.content = contentOfBytes(bytes);
        o.size = (int64_t)bytes.size();
        if (!dry) writeWhole(abs(src, in), bytes);
        record(o, pack, inPack);
    }
    void same(int src, const std::string& in) {
        Op o;
        o.op = "same";
        o.source = src;
        o.path = in;
        place(o);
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
                writeWhole(abs(src, o.to), writeStored(patch));
            }
            record(o);
            trash(src, in);
        } else {
            if (!dry) moveRetry(abs(src, in), abs(src, o.to));
            record(o);
        }
        return o.to;
    }
    void move(int src, const std::string& in, int toSrc, const std::string& to) {
        // A taken path refuses the move, but for the file's own name in another case.
        if (!(src == toSrc && lowerAscii(in) == lowerAscii(to)) && there(abs(toSrc, to))) {
            std::string inPack;
            const PackInfo& p = c.packAt({toSrc, to}, inPack);
            Value extra = Value::object();
            extra.set("pack", Value::string(p.slug));
            extra.set("path", Value::string(inPack));
            fail("exists", inPack + " is taken", extra);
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
        if (!fs::is_directory(abs(src, in), ec) || !fs::is_empty(abs(src, in), ec)) return;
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
                std::string inPack;
                const PackInfo& p = c.packAt(to, inPack);
                after = c.keysAt(p.slug, inPack);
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

    // The catalog as the files now are, and the state carried.
    void settle() {
        flushItems();
        if (dry) return;
        c.look(false, slugs);
        if (carry) carryKeys();
    }

    void rollback() {
        for (auto it = done.rbegin(); it != done.rend(); ++it) {
            const Op& o = *it;
            std::error_code ec;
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
        c.state = stateBefore;
        try {
            c.look(false, slugs);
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
        } else if (!o.to.empty() && !(dry && o.op == "trash")) {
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
        for (auto& o : ops) files.items.push_back(opValue(o, internal));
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

    // The history's oldest versions past what the config keeps.
    void pruneHistory() {
        for (auto& [src, uid] : histories) {
            std::vector<int> ns = c.historyOf(src, uid);
            std::error_code ec;
            for (size_t k = 0; ns.size() > (size_t)std::max(0, c.config.history) && k < ns.size() - (size_t)std::max(0, c.config.history); ++k)
                fs::remove(abs(src, ".synp-history/" + uid + "/" + std::to_string(ns[k]) + ".synp"), ec);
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
            c.putUserTags();
        }
        if (entry) {
            Value e = Value::object();
            e.set("id", Value::number((double)id));
            e.set("at", Value::string(c.nowIso()));
            e.set("request", hashedRequest(request));
            e.set("change", changeValue(true, false));
            e.set("undoes", undoes > 0 ? Value::number((double)undoes) : Value());
            c.journal.push_back(e);
            c.writeJournal();
        }
        pruneHistory();
        return changeValue(false, entry);
    }
};

} // namespace synp
