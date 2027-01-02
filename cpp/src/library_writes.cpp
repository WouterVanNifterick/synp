// SPDX-License-Identifier: MIT
// library_writes.cpp - the library's writes (spec/library.md, sections 8 and 9): each made of file operations carried
// out one by one and put back in reverse when one fails; what a write replaces or removes kept in the source's trash
// and a patch's earlier versions in its history; the user's state carried to an item's new key; one journal entry for
// each write that changed something, and undo and redo as writes of their own.
#include "library_tx.h"
#include <algorithm>
#include <chrono>
#include <memory>
#include <thread>

namespace synp {

using namespace lib;


namespace {

const char* const kNotInBatch[] = {"batch", "undo", "redo", "emptyTrash", "refresh"};

// A file of the library's own folder: false when there is none. One that is there and does not open is not taken for
// none, or the next write would save it as empty: it is tried for up to waitMs, and then fails.
bool readOwn(const fs::path& file, std::vector<uint8_t>& bytes, int waitMs) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
    for (int wait = 5;; wait = std::min(wait * 2, 200)) {
        if (readBytes(file, bytes)) return true;
        std::error_code ec;
        if (fs::symlink_status(file, ec).type() == fs::file_type::not_found) return false;
        if (std::chrono::steady_clock::now() >= until) fail("io", "cannot read " + u8s(file));
        std::this_thread::sleep_for(std::chrono::milliseconds(wait));
    }
}

constexpr int kReadWaitMs = 2000;

} // namespace


// ---- the state and the journal --------------------------------------------------------------------------------------

bool Library::Core::readState(bool always) {
    const fs::path file = u8(config.userData) / "library-state.json";
    const std::string stamp = treeStamp(file);
    if (!always && stamp == stateStamp) return false;
    std::vector<uint8_t> bytes;
    State fresh;
    std::string err;
    stateDamaged = readOwn(file, bytes, always ? kReadWaitMs : 0) && !fresh.read(bytes, err);
    if (!stateDamaged) state = fresh;   // else what it held before, which the next write puts back
    if (stamp != stateStamp) otherState = ready, tagsDue = true;
    stateStamp = stamp;
    return true;
}

void Library::Core::writeState() {
    const fs::path file = u8(config.userData) / "library-state.json";
    fs::path aside;
    std::error_code ec;
    if (stateDamaged)
        for (int n = 1; fs::exists(aside = file.parent_path() / u8("library-state.damaged-" + std::to_string(n) + ".json"), ec); ++n) {}
    try {
        if (stateDamaged && !fs::copy_file(file, aside, ec)) fail("io", "cannot write " + u8s(aside) + ": " + ec.message());
        writeWhole(file, bytesOfText(state.text()));
    } catch (Failure&) {
        if (stateDamaged) fs::remove(aside, ec);   // the damaged file is still there
        throw;
    }
    stateDamaged = false;
    stateStamp = treeStamp(file);
}

void Library::Core::readJournal(bool always) {
    const fs::path file = u8(config.userData) / "library-journal.jsonl";
    const std::string stamp = treeStamp(file);
    if (!always && stamp == journalStamp) return;
    std::vector<uint8_t> bytes;
    readOwn(file, bytes, kReadWaitMs);
    std::string text(bytes.begin(), bytes.end());
    journalStamp = stamp;
    if (text == journalText) return;
    journal.clear();
    journalText.clear();
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        Value line;
        if (end > at && json::parse(text.substr(at, end - at), line) && line.type == Value::Object && line.get("id")) {
            journal.push_back(std::move(line));
            journalText += text.substr(at, end - at) + "\n";
        }
        at = end + 1;
    }
}

// The entry put at the journal's end, which holds it once the file does.
void Library::Core::addToJournal(const Value& entry) {
    const size_t keep = (size_t)std::max(1, config.journal), over = journal.size() + 1 > keep ? journal.size() + 1 - keep : 0;
    size_t from = 0;
    for (size_t k = 0; k < over; ++k) from = journalText.find('\n', from) + 1;
    std::string text = journalText.substr(from) + json::stringify(entry, 0) + "\n";
    const fs::path file = u8(config.userData) / "library-journal.jsonl";
    writeWhole(file, bytesOfText(text));
    journal.erase(journal.begin(), journal.begin() + (std::ptrdiff_t)over);
    journal.push_back(entry);
    journalText = std::move(text);
    journalStamp = treeStamp(file);
}

int64_t Library::Core::nextJournalId() const {
    int64_t most = 0;
    for (auto& e : journal)
        if (const Value* id = e.get("id"); id && id->type == Value::Number) most = std::max(most, (int64_t)id->n);
    return most + 1;
}

bool Library::Core::undone(int64_t id) const {
    for (auto& e : journal) {
        const Value* u = e.get("undoes");
        if (u && u->type == Value::Number && (int64_t)u->n == id && !undone((int64_t)e.get("id")->n)) return true;
    }
    return false;
}

std::string Library::Core::summaryOf(const Value& e) const {
    const Value* req = e.get("request");
    std::string s = req && req->get("op") ? req->get("op")->str() : "";
    if (const Value* u = e.get("undoes"); u && u->type == Value::Number) return s + " " + json::numberText(u->n);
    const Value* ch = e.get("change");
    const Value* files = ch ? ch->get("files") : nullptr;
    const Value* st = ch ? ch->get("state") : nullptr;
    size_t n = 0;
    std::string first;
    if (files)
        for (auto& f : files->items)
            if (f.get("do") && f.get("do")->str() != "same" && n++ == 0) first = joinPath(f.get("pack") ? f.get("pack")->str() : "", f.get("path") ? f.get("path")->str() : "");
    if (n == 1) return s + " " + first;
    if (n > 1) return s + " " + std::to_string(n) + " files";
    if (st && !st->items.empty()) return s + " " + std::to_string(st->items.size()) + (st->items.size() == 1 ? " item" : " items");
    return s;
}


const PackInfo& Library::Core::writablePack(const std::string& slug, bool inside) {
    const PackInfo* p = packOf(slug);
    if (!p) notFoundPack(slug);
    if (!p->writable) readOnly(*p);
    if (inside && p->kind == PackInfo::PackFile && writing) return writing->stage(slug);
    return *p;
}

int Library::Core::sourceIndex(const std::string& id) const {
    for (size_t k = 0; k < config.sources.size(); ++k)
        if (config.sources[k].id == id) return (int)k;
    return -1;
}

// A file name not yet taken in a folder of a source, A to Z folded: <stem>, <stem> 2, <stem> 3 ...
std::string Library::Core::uniqueIn(int src, const std::string& folder, const std::string& name) const {
    std::set<std::string> names;
#ifndef _WIN32   // where the disk takes two cases of a name for one, it is asked for each name below
    std::error_code ec;
    for (fs::directory_iterator it(absolute(src, folder), ec), end; !ec && it != end; it.increment(ec)) names.insert(lowerAscii(it->path().filename().u8string()));
#endif
    if (pending) pending->names(absolute(src, folder), names);   // a pack file's, not on disk yet (8.5)
    const std::string ext = baseOf(name).rfind('.') != std::string::npos && baseOf(name).rfind('.') > 0 ? name.substr(name.rfind('.')) : "";
    const std::string stem = name.substr(0, name.size() - ext.size());
    std::string out = name;
    for (int n = 2; names.count(lowerAscii(out)) || there(absolute(src, joinPath(folder, out))); ++n) out = stem + " " + std::to_string(n) + ext;
    return out;
}

std::string lib::Numbering::name(const std::string& kind, const std::string& name) {
    int n = 1;
    while (taken[kind].count(n)) ++n;
    if (!on || n > 999) return name;
    taken[kind].insert(n);
    const std::string digits = std::to_string(n);
    return std::string(3 - digits.size(), '0') + digits + " " + name;
}

lib::Numbering Library::Core::numberingOf(const PackInfo& p) const {
    Numbering out;
    out.on = p.kind != PackInfo::Loose && p.files.empty();
    if (std::none_of(p.files.begin(), p.files.end(), [](const FileInfo& f) { return programNumber(f.path) > 0; })) return out;
    Stmt s(db, "SELECT f.path, i.kind FROM items i JOIN files f ON f.id = i.file JOIN packs p ON p.id = i.pack "
               "WHERE p.slug = ? AND i.entry IS NULL AND f.format = 'synp'");
    s.text(p.slug);
    while (s.row())
        if (const int n = programNumber(s.str(0)); n > 0) out.taken[s.str(1)].insert(n);
    out.on = p.kind != PackInfo::Loose && !out.taken.empty();
    return out;
}

// The files a request names by keys or items, whole files only.
std::vector<Found> Library::Core::targets(const Value& r) {
    std::vector<Found> out;
    if (const Value* items = r.get("items"); items && items->type != Value::Null) {
        if (items->type != Value::Array) fail("bad-request", "items must be an array of { pack, path }");
        ItemIds read;
        for (auto& it : items->items) out.push_back(findItem(it, items->items.size() > 1 ? &read : nullptr));
    } else {
        for (auto& key : needStrings(r, "keys")) {
            const Found f = findOne(key);
            if (f.entry >= 0) {
                Value extra = Value::object();
                extra.set("key", Value::string(key));
                fail("bad-request", "an entry alone cannot be moved, copied, removed or exported: " + key, extra);
            }
            out.push_back(f);
        }
    }
    return out;
}

Found Library::Core::target(const Value& r) {
    if (const Value* item = r.get("item"); item && item->type == Value::Object) return findItem(*item);
    const std::string key = needString(r, "key");
    const Found f = findOne(key);
    if (f.entry >= 0) fail("bad-request", "an entry alone cannot be changed: " + key);
    return f;
}

// ---- the writes -----------------------------------------------------------------------------------------------------

namespace {

// A .synp's meta.json from a request's meta and what the library keeps of it.
Value metaOf(const Value& given, const std::string& uid) {
    Value m = Value::object();
    m.set("format", Value::string(kFormat));
    m.set("version", Value::number(kVersion));
    m.set("uid", Value::string(uid));
    if (given.type == Value::Object)
        for (auto& g : given.members)
            if (g.first != "format" && g.first != "version" && g.first != "uid" && g.first != "payload") m.set(g.first, g.second);
    return m;
}

// The payloads and media of a save as a patch's entries, with meta.payload listing the payloads.
void entriesOf(const Value& r, Patch& patch) {
    Value list = Value::array();
    if (const Value* pays = r.get("payloads"); pays && pays->type != Value::Null) {
        if (pays->type != Value::Array) fail("bad-request", "payloads must be an array");
        for (auto& pay : pays->items) {
            const std::string file = needString(pay, "file");
            Value l = Value::object();
            l.set("file", Value::string(file));
            l.set("type", Value::string(needString(pay, "type")));
            l.set("holds", Value::strings(optStrings(pay, "holds")));
            list.items.push_back(l);
            patch.put(file, bytesMember(pay, "bytes"));
        }
    }
    if (const Value* media = r.get("media"); media && media->type != Value::Null) {
        if (media->type != Value::Array) fail("bad-request", "media must be an array");
        for (auto& m : media->items) patch.put(needString(m, "file"), bytesMember(m, "bytes"));
    }
    patch.meta.set("payload", list);
}

} // namespace

Value Library::Core::doSave(const Value& r, Tx& tx) {
    std::optional<Found> old;
    if (r.get("replace") && r.get("replace")->type != Value::Null) {
        const std::string key = needString(r, "replace");
        old = findOne(key);
        if (old->entry >= 0) fail("bad-request", "an entry alone cannot be saved over: " + key);
    } else if (const Value* item = r.get("item"); item && item->type == Value::Object) {
        old = findItem(*item);
    }
    const std::string slug = old ? old->slug : needString(r, "pack");
    const PackInfo& p = writablePack(slug);
    const int src = p.source;
    const std::string packSlug = p.slug, packIn = p.inSource;
    const Value given = r.get("meta") && r.get("meta")->type == Value::Object ? *r.get("meta") : Value::object();
    if (r.get("meta") && r.get("meta")->type != Value::Object && r.get("meta")->type != Value::Null) fail("bad-request", "meta must be an object");

    Patch patch, was;   // was: the patch saved over, whose riffs a save keeps (8.2)
    std::string created, modifiedWas, uid, path, oldContent;
    bool hadModified = false;
    if (old) {
        if (extOf(old->path) != "synp") fail("bad-request", "only a .synp can be saved over: " + old->path);
        std::vector<uint8_t> bytes;
        bool folder = false;
        std::string err;
        if (!fileBytes(p, old->path, bytes, folder) || !synp::read(bytes, was, err)) fail("io", "cannot read " + old->path + (err.empty() ? "" : ": " + err));
        oldContent = contentAt(absolute(src, inSource(p, old->path)));
        if (const std::string want = optString(r, "ifContent"); !want.empty() && want != oldContent) {
            Value extra = Value::object();
            extra.set("path", Value::string(old->path));
            fail("conflict", old->path + " holds other content than expected", extra);
        }
        uid = was.text("uid");
        bool mine = isUid(uid);
        if (mine)
            for (auto& f : find(uidKey(uid)))
                if (f.slug != old->slug || f.path != old->path) mine = false;
        if (!mine) uid = newUid();
        created = was.text("created");
        modifiedWas = was.text("modified");
        hadModified = was.meta.get("modified") != nullptr;
        path = optString(r, "path").empty() ? old->path : optString(r, "path");
    } else {
        uid = newUid();
        const std::string name = given.get("name") ? given.get("name")->str() : "";
        const std::string section = optString(r, "section");
        path = optString(r, "path");
        const std::string kind = given.get("kind") ? given.get("kind")->str() : "";
        if (path.empty()) path = joinPath(section, uniqueIn(src, joinPath(packIn, section), tx.numbersOf(p).name(kind, safeName(name)) + ".synp"));
        else if (there(absolute(src, inSource(p, path)))) taken(path);
        created = today();
    }
    patch.meta = metaOf(given, uid);
    entriesOf(r, patch);
    if (old) {
        // Over a patch, its riffs stay: its meta.riffs when the request gives none, and each riff file named that media
        // does not give, as it was (library.md 8.2). "riffs": [] drops them.
        if (!given.get("riffs"))
            if (const Value* riffs = was.meta.get("riffs")) patch.meta.set("riffs", *riffs);
        if (const Value* riffs = patch.meta.get("riffs"); riffs && riffs->type == Value::Array)
            for (auto& one : riffs->items)
                if (const Value* file = one.get("file"); file && file->type == Value::String && !patch.entry(file->s))
                    if (const zip::Entry* e = was.entry(file->s)) patch.put(e->name, e->data);
    }
    if (!created.empty()) patch.meta.set("created", Value::string(created));
    const std::string in = inSource(p, path);

    if (old) {
        const std::string oldIn = inSource(p, old->path);
        // Unchanged: the file as it would be written with the dates it holds.
        if (hadModified) patch.meta.set("modified", Value::string(modifiedWas));
        if (contentOf(patch) == oldContent && path == old->path) {
            tx.same(src, oldIn);
            Value ok = Value::object();
            ok.set("key", Value::string(uidKey(uid)));
            ok.set("pack", Value::string(packSlug));
            ok.set("path", Value::string(path));
            ok.set("content", Value::string(oldContent));
            ok.set("written", Value::boolean(false));
            ok.set("file", Value::string(tx.answerFile(src, in)));
            return ok;
        }
        patch.meta.set("modified", Value::string(today()));
        if (path != old->path && there(absolute(src, in))) taken(path);
        tx.carryFrom(src, oldIn, src, in);
        tx.history(src, oldIn, uid);
    } else {
        patch.meta.set("modified", Value::string(today()));
    }
    const std::vector<uint8_t> bytes = write(patch, zipNow());
    if (bytes.size() > kMostBytes) fail("limits", "the patch is over format.md's limits");
    tx.write(src, in, bytes);
    Value ok = Value::object();
    ok.set("key", Value::string(uidKey(uid)));
    ok.set("pack", Value::string(packSlug));
    ok.set("path", Value::string(path));
    ok.set("content", Value::string(contentOf(patch)));
    ok.set("written", Value::boolean(true));
    ok.set("file", Value::string(tx.answerFile(src, in)));
    return ok;
}

// One patch edited as editPatch edits it: members set and removed, tags added and taken out; a .synp's meta.json
// with a name or category through the adapter, the old version in its history; a raw file's members in items.json.
// Answers its key.
std::string Library::Core::editOne(const Found& f, const Value* set, const std::vector<std::string>& remove,
                                   const std::vector<std::string>& addTags, const std::vector<std::string>& removeTags,
                                   const std::string& ifContent, Tx& tx) {
    if (f.entry >= 0) fail("bad-request", "an entry alone cannot be edited");
    const PackInfo& p = writablePack(f.slug);
    const int src = p.source;
    for (const char* fixed : {"format", "version", "uid", "payload"})
        if ((set && set->get(fixed)) || std::find(remove.begin(), remove.end(), fixed) != remove.end())
            fail("bad-request", std::string(fixed) + " cannot be edited");
    auto withTags = [&](Value& members) {
        if (addTags.empty() && removeTags.empty()) return;
        std::vector<std::string> tags = members.get("tags") ? members.get("tags")->stringList() : std::vector<std::string>{};
        for (auto& t : addTags)
            if (std::find(tags.begin(), tags.end(), t) == tags.end()) tags.push_back(t);
        for (auto& t : removeTags) tags.erase(std::remove(tags.begin(), tags.end(), t), tags.end());
        members.set("tags", Value::strings(tags));
    };
    auto noteMeta = [&](const std::string& key, const Value& before, const Value& after) {
        for (auto& m : after.members) {
            const Value* was = before.get(m.first);
            if (was && sameValue(*was, m.second)) continue;
            Value d = Value::object();
            d.set("key", Value::string(key));
            d.set("member", Value::string(m.first));
            d.set("from", was ? *was : Value());
            d.set("to", m.second);
            tx.meta.items.push_back(d);
        }
        for (auto& m : before.members)
            if (!after.get(m.first)) {
                Value d = Value::object();
                d.set("key", Value::string(key));
                d.set("member", Value::string(m.first));
                d.set("from", m.second);
                d.set("to", Value());
                tx.meta.items.push_back(d);
            }
    };
    if (extOf(f.path) != "synp") {
        // A raw file: its members in items.json.
        std::string key;
        for (auto& [entry, k] : keysAt(f.slug, f.path))
            if (entry < 0) key = k;
        Value& items = tx.itemsOf(p);
        const Value before = items.get(f.path) && items.get(f.path)->type == Value::Object ? *items.get(f.path) : Value::object();
        Value mine = before;
        if (set)
            for (auto& m : set->members) mine.set(m.first, m.second);
        for (auto& name : remove) mine.erase(name);
        withTags(mine);
        noteMeta(key, before, mine);
        items.set(f.path, mine);
        return key;
    }
    std::vector<uint8_t> bytes;
    bool folder = false;
    Patch patch;
    std::string err;
    if (!fileBytes(p, f.path, bytes, folder) || !synp::read(bytes, patch, err)) fail("io", "cannot read " + f.path);
    const std::string in = inSource(p, f.path);
    const std::string oldContent = contentAt(absolute(src, in));
    if (!ifContent.empty() && ifContent != oldContent) {
        Value extra = Value::object();
        extra.set("path", Value::string(f.path));
        fail("conflict", f.path + " holds other content than expected", extra);
    }
    const Value before = patch.meta;
    if (set)
        for (auto& m : set->members) patch.meta.set(m.first, m.second);
    for (auto& name : remove) patch.meta.erase(name);
    withTags(patch.meta);
    // A name or category goes through the adapter, so the payload says the same.
    if (set && (set->get("name") || set->get("category")))
        if (const Adapter* a = adapterForSynth(patch.text("synth"))) {
            std::vector<PayloadBytes> pays;
            for (auto& pay : payloads(patch))
                if (const zip::Entry* e = patch.entry(pay.file)) pays.push_back({pay.file, pay.type, pay.holds, e->data});
            std::string name = patch.text("name");
            std::vector<std::string> category = patch.list("category");
            if (a->apply(pays, name, category)) {
                for (auto& pay : pays) patch.put(pay.file, pay.bytes);
                patch.meta.set("name", Value::string(name));
                patch.meta.set("category", Value::strings(category));
            }
        }
    std::string uid = patch.text("uid");
    bool mine = isUid(uid);
    if (mine)
        for (auto& o : find(uidKey(uid)))
            if (o.slug != f.slug || o.path != f.path) mine = false;
    if (!mine) {
        uid = newUid();
        patch.meta.set("uid", Value::string(uid));
    }
    noteMeta(uidKey(uid), before, patch.meta);
    if (contentOf(patch) == oldContent) {
        tx.same(src, in);
        return uidKey(uid);
    }
    patch.meta.set("modified", Value::string(today()));
    tx.carryFrom(src, in, src, in);
    tx.history(src, in, uid);
    tx.write(src, in, write(patch, zipNow()));
    return uidKey(uid);
}

// A .synp's bytes with a uid of its own: its uid when no other file has it, else a new one.
std::vector<uint8_t> Library::Core::ownUid(const std::vector<uint8_t>& bytes, const std::string& slug, const std::string& path) {
    Patch patch;
    std::string err;
    if (!zip::is(bytes) || !synp::read(bytes, patch, err)) return bytes;
    const std::string uid = patch.text("uid");
    bool mine = isUid(uid);
    if (mine)
        for (auto& f : find(uidKey(uid)))
            if (f.slug != slug || f.path != path) mine = false;
    if (mine) return bytes;
    patch.meta.set("uid", Value::string(newUid()));
    return write(patch, zipNow());
}

Value Library::Core::doWrite(const std::string& op, const Value& r, Tx& tx) {
    Value ok = Value::object();

    if (op == "save") return doSave(r, tx);

    if (op == "put") {
        const PackInfo& p = writablePack(needString(r, "pack"));
        const int src = p.source;
        const std::string slug = p.slug, packIn = p.inSource;
        const std::string section = optString(r, "section");
        const bool unique = optBool(r, "unique", true);
        const Value* files = r.get("files");
        if (!files || files->type != Value::Array) fail("bad-request", "needs files, an array of { path, bytes }");
        Value out = Value::array();
        for (auto& f : files->items) {
            std::string path = joinPath(section, needString(f, "path"));
            if (there(absolute(src, joinPath(packIn, path)))) {
                if (!unique) taken(path);
                path = joinPath(parentOf(path), uniqueIn(src, joinPath(packIn, parentOf(path)), baseOf(path)));
            }
            std::vector<uint8_t> bytes = bytesMember(f, "bytes");
            if (extOf(path) == "synp") bytes = ownUid(bytes, slug, path);
            tx.write(src, joinPath(packIn, path), bytes);
            Value v = Value::object();
            v.set("path", Value::string(path));
            out.items.push_back(v);
        }
        ok.set("files", out);
        return ok;
    }

    if (op == "describe") {
        const PackInfo& p = writablePack(needString(r, "pack"));
        const std::string path = needString(r, "path");
        bool known = false;
        for (auto& f : p.files) known |= f.path == path && f.kind == FileInfo::Raw;
        if (!known && !there(absolute(p.source, inSource(p, path)))) {
            Value extra = Value::object();
            extra.set("path", Value::string(path));
            fail("not-found", "no file " + path, extra);
        }
        const Value* item = r.get("item");
        const Value* entries = r.get("entries");
        if (item && item->type != Value::Null && item->type != Value::Object) fail("bad-request", "item must be an object");
        if (entries && entries->type != Value::Null && entries->type != Value::Array) fail("bad-request", "entries must be an array");
        Value& items = tx.itemsOf(p);
        if (item && item->type == Value::Object) items.set(path, *item);
        if (entries && entries->type == Value::Array) {
            std::vector<std::string> drop;
            for (auto& m : items.members)
                if (m.first.rfind(path + "#", 0) == 0) drop.push_back(m.first);
            for (auto& d : drop) items.erase(d);
            for (size_t n = 0; n < entries->items.size(); ++n) {
                if (entries->items[n].type != Value::Object) fail("bad-request", "each entry must be an object");
                items.set(path + "#" + std::to_string(n), entries->items[n]);
            }
        }
        return ok;
    }

    if (op == "editPatch") {
        const Found f = target(r);
        const Value* set = r.get("set");
        if (set && set->type != Value::Object && set->type != Value::Null) fail("bad-request", "set must be an object");
        ok.set("key", Value::string(editOne(f, set && set->type == Value::Object ? set : nullptr, optStrings(r, "remove"), {}, {},
                                            optString(r, "ifContent"), tx)));
        return ok;
    }

    if (op == "createPack") {
        const std::string sid = needString(r, "source");
        const int src = sourceIndex(sid);
        if (src < 0) fail("not-found", "no source " + sid);
        const LibrarySource& s = config.sources[(size_t)src];
        if (!s.writable || s.path.empty()) {
            Value extra = Value::object();
            extra.set("reason", Value::string("source"));
            fail("read-only", "the source " + sid + " may not change", extra);
        }
        const std::string id = needString(r, "id");
        if (packId(id) != id) fail("bad-request", "an id is lower-case letters, digits and hyphens: " + id);
        if (s.layout == "pack") fail("bad-request", "the source " + sid + " is one pack");
        const std::string slug = (s.hasPrefix ? s.prefix : s.id + "/") + id;
        bool clash = std::find(s.reserved.begin(), s.reserved.end(), id) != s.reserved.end() || packOf(slug) != nullptr ||
                     there(absolute(src, id));
        if (clash) {
            Value extra = Value::object();
            extra.set("pack", Value::string(slug));
            fail("exists", "the id " + id + " is taken", extra);
        }
        Value manifest = Value::object();
        manifest.set("schema", Value::number(kPackSchema));
        manifest.set("id", Value::string(id));
        manifest.set("uid", Value::string(newUid()));
        if (const Value* m = r.get("manifest"); m && m->type == Value::Object)
            for (auto& g : m->members)
                if (g.first != "schema" && g.first != "id" && g.first != "uid" && g.first != "owner") manifest.set(g.first, g.second);
        if (!manifest.get("title")) manifest.set("title", Value::string(id));
        manifest.set("owner", Value::string("own"));
        tx.mkdir(src, id, slug, "");
        tx.write(src, id + "/" + kPackManifest, bytesOfText(packJson(manifest)), slug, kPackManifest);
        ok.set("pack", Value::string(slug));
        ok.set("dir", Value::string(u8s(absolute(src, id))));
        return ok;
    }

    if (op == "editPack") {
        const std::string slug = needString(r, "pack");
        const PackInfo* p = packOf(slug);
        if (!p) notFoundPack(slug);
        const Value* set = r.get("set");
        if (set && set->type != Value::Object && set->type != Value::Null) fail("bad-request", "set must be an object");
        const std::vector<std::string> remove = optStrings(r, "remove");
        const Value* cover = r.get("cover");
        const bool hasCover = cover && cover->type != Value::Null;
        // Taking a pack over: owner set to own, alone, on a pack read-only only for its owner.
        const bool takeOver = p->reason == "owner" && set && set->members.size() == 1 && set->get("owner") &&
                              set->get("owner")->str() == "own" && remove.empty() && !hasCover;
        if (!p->writable && !takeOver) readOnly(*p);
        if (set && set->get("id") && set->get("id")->str() != p->id) fail("bad-request", "a new id is renamePack's");
        if (set && set->get("schema")) fail("bad-request", "schema cannot be edited");
        if (p->kind == PackInfo::PackFile) p = &tx.stage(slug);   // its pack.json and cover, in its work folder (8.5)
        if (p->kind != PackInfo::Folder) fail("bad-request", "the loose patches have no pack.json");
        const int src = p->source;
        const std::string packIn = p->inSource, packSlug = p->slug;
        Value manifest = p->hasManifest ? p->manifest : Value::object();
        if (!manifest.get("id")) manifest.set("id", Value::string(p->id));
        if (!manifest.get("title")) manifest.set("title", Value::string(p->title));
        if (!p->hasManifest) manifest.set("uid", Value::string(newUid()));
        if (set)
            for (auto& m : set->members) manifest.set(m.first, m.second);
        for (auto& name : remove)
            if (name != "schema" && name != "id") manifest.erase(name);
        if (hasCover) {
            if (cover->type != Value::Object) fail("bad-request", "cover must be { file, bytes }");
            const std::string file = needString(*cover, "file");
            tx.replace(src, joinPath(packIn, file), bytesMember(*cover, "bytes"), packSlug, file);
            manifest.set("image", Value::string(file));
        }
        tx.replace(src, joinPath(packIn, kPackManifest), bytesOfText(packJson(manifest)), packSlug, kPackManifest);
        return ok;
    }

    if (op == "renamePack") {
        const PackInfo& p0 = writablePack(needString(r, "pack"), false);
        if ((p0.kind != PackInfo::Folder && p0.kind != PackInfo::PackFile) || p0.inSource.empty())
            fail("bad-request", "only a pack's folder or pack file can be renamed");
        const std::string id = needString(r, "id");
        if (packId(id) != id) fail("bad-request", "an id is lower-case letters, digits and hyphens: " + id);
        const LibrarySource& s = config.sources[(size_t)p0.source];
        const std::string slug = (s.hasPrefix ? s.prefix : s.id + "/") + id;
        if (std::find(s.reserved.begin(), s.reserved.end(), id) != s.reserved.end() || (packOf(slug) && slug != p0.slug)) {
            Value extra = Value::object();
            extra.set("pack", Value::string(slug));
            fail("exists", "the id " + id + " is taken", extra);
        }
        if (p0.kind == PackInfo::PackFile) {
            // Written again whole as <id>.synpack, its entries under <id>/ (8.5).
            const int src = p0.source;
            const std::string oldFile = p0.inSource, oldSlug = p0.slug, file = id + ".synpack";
            if (lowerAscii(file) != lowerAscii(oldFile) && there(absolute(src, file))) taken(file);
            const PackInfo& p = tx.stage(oldSlug);
            Value manifest = p.hasManifest ? p.manifest : Value::object();
            manifest.set("id", Value::string(id));
            if (!manifest.get("title")) manifest.set("title", Value::string(p.title));
            if (const std::string title = optString(r, "title"); !title.empty()) manifest.set("title", Value::string(title));
            const std::string work = p.inSource;
            for (auto& f : p.files) {
                tx.noteKeys(src, joinPath(work, f.path));
                tx.carried.push_back({{src, joinPath(work, f.path)}, {src, joinPath(work, f.path)}});
            }
            for (auto& st : tx.staged)
                if (st.open && st.slug == oldSlug) {
                    st.id = id;
                    st.finalSlug = slug;
                    st.newFileIn = file;
                    st.changed = true;
                }
            tx.replace(src, joinPath(work, kPackManifest), bytesOfText(packJson(manifest)), slug, kPackManifest);
            tx.slugs.insert(oldSlug);
            tx.slugs.insert(slug);
            ok.set("pack", Value::string(slug));
            return ok;
        }
        const PackInfo& p = p0;
        const int src = p.source;
        const std::string oldIn = p.inSource, oldSlug = p.slug;
        Value manifest = p.hasManifest ? p.manifest : Value::object();
        manifest.set("id", Value::string(id));
        if (!manifest.get("title")) manifest.set("title", Value::string(p.title));
        if (const std::string title = optString(r, "title"); !title.empty()) manifest.set("title", Value::string(title));
        std::vector<std::string> files;
        for (auto& f : p.files) files.push_back(f.path);
        for (auto& f : files) tx.noteKeys(src, joinPath(oldIn, f));
        if (oldIn != id) {
            if (lowerAscii(oldIn) != lowerAscii(id) && there(absolute(src, id))) taken(id);
            tx.move(src, oldIn, src, id);
            for (auto& f : files) tx.carried.push_back({{src, joinPath(oldIn, f)}, {src, joinPath(id, f)}});
        }
        tx.replace(src, joinPath(id, kPackManifest), bytesOfText(packJson(manifest)), slug, kPackManifest);
        tx.slugs.insert(oldSlug);
        ok.set("pack", Value::string(slug));
        return ok;
    }

    if (op == "removePack") {
        const PackInfo& p = writablePack(needString(r, "pack"), false);
        if ((p.kind != PackInfo::Folder && p.kind != PackInfo::PackFile) || p.inSource.empty())
            fail("bad-request", "only a pack's folder or pack file can be removed");
        tx.trash(p.source, p.inSource, p.slug, "");
        return ok;
    }

    if (op == "copyPack") {
        const PackInfo* from = packOf(needString(r, "pack"));
        if (!from) notFoundPack(needString(r, "pack"));
        const std::string sid = needString(r, "source");
        const int src = sourceIndex(sid);
        if (src < 0) fail("not-found", "no source " + sid);
        const LibrarySource& s = config.sources[(size_t)src];
        if (!s.writable || s.path.empty()) {
            Value extra = Value::object();
            extra.set("reason", Value::string("source"));
            fail("read-only", "the source " + sid + " may not change", extra);
        }
        const std::string id = needString(r, "id");
        if (packId(id) != id) fail("bad-request", "an id is lower-case letters, digits and hyphens: " + id);
        const std::string slug = (s.hasPrefix ? s.prefix : s.id + "/") + id;
        if (std::find(s.reserved.begin(), s.reserved.end(), id) != s.reserved.end() || packOf(slug) || there(absolute(src, id))) {
            Value extra = Value::object();
            extra.set("pack", Value::string(slug));
            fail("exists", "the id " + id + " is taken", extra);
        }
        // Every file of the pack, as it is: a folder's files, or a pack file's entries under its top.
        std::vector<zip::Entry> files;
        if (from->kind == PackInfo::PackFile) {
            std::vector<uint8_t> bytes;
            std::vector<zip::Entry> all;
            if (!readBytes(absolute(from->source, from->inSource), bytes) || !zip::read(bytes, all)) fail("io", "cannot read " + from->inSource);
            std::string top;
            bool atTop = false;
            for (auto& e : all) atTop |= e.name == kPackManifest || e.name == "index.json";
            if (!atTop) {
                std::set<std::string> firsts;
                for (auto& e : all) firsts.insert(e.name.substr(0, e.name.find('/')));
                if (firsts.size() == 1) top = *firsts.begin() + "/";
            }
            for (auto& e : all)
                if (e.name.rfind(top, 0) == 0 && e.name.size() > top.size() && e.name.back() != '/' && e.name.substr(top.size()) != "index.json")
                    files.push_back({e.name.substr(top.size()), std::move(e.data)});
        } else if (from->kind == PackInfo::Folder || from->kind == PackInfo::Loose) {
            const fs::path dir = absolute(from->source, from->inSource);
            if (from->kind == PackInfo::Loose) {
                for (auto& f : from->files) {
                    bool folder = false;
                    std::vector<uint8_t> bytes;
                    if (!fileBytes(*from, f.path, bytes, folder)) fail("io", "cannot read " + f.path);
                    files.push_back({f.path, std::move(bytes)});
                }
            } else if (!folderEntries(dir, files)) {
                fail("io", "cannot read " + from->inSource);
            }
        } else {
            for (auto& f : from->files) {
                bool folder = false;
                std::vector<uint8_t> bytes;
                if (!fileBytes(*from, f.path, bytes, folder)) fail("io", "cannot read " + f.path);
                files.push_back({f.path, std::move(bytes)});
            }
        }
        Value manifest = from->hasManifest ? from->manifest : Value::object();
        manifest.set("id", Value::string(id));
        manifest.set("uid", Value::string(newUid()));
        if (!manifest.get("title")) manifest.set("title", Value::string(from->title));
        manifest.set("owner", Value::string("own"));
        tx.mkdir(src, id, slug, "");
        for (auto& f : files) {
            if (f.name == kPackManifest || f.name == "collection.json" || f.name == "bank.json") continue;
            tx.write(src, joinPath(id, f.name), f.data, slug, f.name);
        }
        tx.write(src, joinPath(id, kPackManifest), bytesOfText(packJson(manifest)), slug, kPackManifest);
        ok.set("pack", Value::string(slug));
        return ok;
    }

    if (op == "createSection" || op == "renameSection" || op == "removeSection") {
        if (writablePack(needString(r, "pack"), false).kind == PackInfo::PackFile && op == "createSection")
            fail("bad-request", "a pack file holds no empty section: save a patch into it");
        const PackInfo& p = writablePack(needString(r, "pack"));
        if (p.kind == PackInfo::Loose) fail("bad-request", "the loose patches have no sections");
        const std::string path = needString(r, "path");
        const int src = p.source;
        const std::string in = inSource(p, path), slug = p.slug;
        if (op == "createSection") {
            if (there(absolute(src, in))) taken(path);
            tx.mkdir(src, in, slug, path);
            return ok;
        }
        if (std::find(p.sections.begin(), p.sections.end(), path) == p.sections.end()) {
            Value extra = Value::object();
            extra.set("path", Value::string(path));
            fail("not-found", "no section " + path, extra);
        }
        if (op == "removeSection") {
            tx.trash(src, in);
            return ok;
        }
        const std::string to = needString(r, "to");
        const std::string toIn = inSource(p, to);
        if (lowerAscii(to) != lowerAscii(path) && there(absolute(src, toIn))) taken(to);
        std::vector<std::string> under;
        for (auto& f : p.files)
            if (f.path.rfind(path + "/", 0) == 0) under.push_back(f.path.substr(path.size() + 1));
        for (auto& f : under) tx.noteKeys(src, joinPath(in, f));
        tx.move(src, in, src, toIn);
        for (auto& f : under) tx.carried.push_back({{src, joinPath(in, f)}, {src, joinPath(toIn, f)}});
        return ok;
    }

    if (op == "move" || op == "copy" || op == "duplicate") {
        const std::vector<Found> found = targets(r);
        Value out = Value::array();
        std::string toSlug, section, toPath;
        if (op != "duplicate") {
            const Value* to = r.get("to");
            if (!to || to->type != Value::Object) fail("bad-request", "needs to, an object { pack, section, path }");
            toSlug = needString(*to, "pack");
            section = optString(*to, "section");
            toPath = optString(*to, "path");
            if (!toPath.empty() && found.size() != 1) fail("bad-request", "to.path names one file only");
        }
        for (auto& f : found) {
            const PackInfo* from = packOf(f.slug);
            if (!from) notFoundPack(f.slug);
            if (op == "move") from = &writablePack(f.slug);   // a pack file's files in its work folder (8.5)
            const PackInfo& dest = op == "duplicate" ? writablePack(f.slug) : writablePack(toSlug);
            const int fromSrc = from->source, destSrc = dest.source;
            const std::string fromIn = inSource(*from, f.path), destSlug = dest.slug, destPackIn = dest.inSource;
            std::string path;
            if (op == "duplicate") path = joinPath(parentOf(f.path), uniqueIn(destSrc, joinPath(destPackIn, parentOf(f.path)), baseOf(f.path)));
            else if (!toPath.empty()) path = toPath;
            else if (op == "copy") path = joinPath(section, uniqueIn(destSrc, joinPath(destPackIn, section), baseOf(f.path)));
            else path = joinPath(section, baseOf(f.path));
            const std::string destIn = joinPath(destPackIn, path);
            if (op == "move") {
                tx.carryFrom(fromSrc, fromIn, destSrc, destIn);
                tx.move(fromSrc, fromIn, destSrc, destIn);
            } else {
                if (there(absolute(destSrc, destIn))) taken(path);
                std::vector<uint8_t> bytes;
                bool folder = false;
                if (!fileBytes(*from, f.path, bytes, folder)) fail("io", "cannot read " + f.path);
                Patch patch;
                std::string err;
                if (extOf(f.path) == "synp" && synp::read(bytes, patch, err)) {
                    // A copied patch is a new one, derived from the original.
                    const std::string was = patch.text("uid");
                    patch.meta.set("uid", Value::string(newUid()));
                    patch.meta.set("created", Value::string(today()));
                    patch.meta.set("modified", Value::string(today()));
                    if (isUid(was)) {
                        Value links = patch.meta.get("links") && patch.meta.get("links")->type == Value::Array ? *patch.meta.get("links") : Value::array();
                        Value link = Value::object();
                        link.set("rel", Value::string("derived-from"));
                        link.set("uid", Value::string(was));
                        links.items.push_back(link);
                        patch.meta.set("links", links);
                    }
                    bytes = write(patch, zipNow());
                    if (folder && extOf(path) != "synp") path += ".synp";
                }
                tx.write(destSrc, destIn, bytes, destSlug, path);
            }
            Value v = Value::object();
            v.set("pack", Value::string(destSlug));
            v.set("path", Value::string(path));
            out.items.push_back(v);
        }
        ok.set("items", out);
        return ok;
    }

    if (op == "remove") {
        const std::vector<Found> found = targets(r);
        for (auto& f : found) {
            const PackInfo& p = writablePack(f.slug);
            tx.trash(p.source, inSource(p, f.path));
        }
        return ok;
    }

    if (op == "restore") {
        const Found f = target(r);
        const PackInfo& p = writablePack(f.slug);
        const int src = p.source;
        const std::string in = inSource(p, f.path);
        const int64_t version = optNumber(r, "version", -1);
        if (version < 1) fail("bad-request", "needs version, a number from 1");
        std::vector<uint8_t> bytes, old;
        bool folder = false;
        Patch patch;
        std::string err;
        if (!fileBytes(p, f.path, bytes, folder) || !synp::read(bytes, patch, err) || !isUid(patch.text("uid")))
            fail("not-found", "no history for " + f.path);
        const std::string uid = patch.text("uid");
        const std::string at = ".synp-history/" + uid + "/" + std::to_string(version) + ".synp";
        if (!readBytes(absolute(src, at), old)) {
            Value extra = Value::object();
            extra.set("path", Value::string(f.path));
            fail("not-found", "no version " + std::to_string(version) + " of " + f.path, extra);
        }
        if (const std::string want = optString(r, "ifContent"); !want.empty() && want != contentAt(absolute(src, in))) {
            Value extra = Value::object();
            extra.set("path", Value::string(f.path));
            fail("conflict", f.path + " holds other content than expected", extra);
        }
        tx.carryFrom(src, in, src, in);
        tx.history(src, in, uid);
        tx.write(src, in, old);
        ok.set("key", Value::string(uidKey(uid)));
        return ok;
    }

    if (op == "markName") {
        const Value* color = r.get("color");
        if (!color || color->type != Value::Number || color->n < 1 || color->n > 7 || color->n != (double)(int)color->n)
            fail("bad-request", "needs color, 1 to 7");
        const Value* name = r.get("name");
        if (!name || name->type != Value::String) fail("bad-request", "needs name, a string");
        size_t a = 0, b = name->s.size();
        while (a < b && name->s[a] == ' ') ++a;
        while (b > a && name->s[b - 1] == ' ') --b;
        const std::string trimmed = name->s.substr(a, b - a);
        size_t points = 0;
        for (unsigned char ch : trimmed) points += (ch & 0xC0) != 0x80;
        if (points > 32) fail("bad-request", "name is at most 32 characters");
        tx.setMarkName((int)color->n, trimmed);
        return ok;
    }

    if (op == "star" || op == "rate" || op == "tag" || op == "hide" || op == "mark" || op == "junk") {
        const std::vector<std::string> keys = needStrings(r, "keys");
        for (auto& key : keys) {
            if (op == "star" || op == "junk") {
                const Value* on = r.get("on");
                if (!on || on->type != Value::Bool) fail("bad-request", "needs on, true or false");
                tx.setState(key, op, Value::boolean(on->b));
            } else if (op == "mark") {
                const Value* color = r.get("color");
                if (!color || color->type != Value::Number || color->n < 0 || color->n > 7 || color->n != (double)(int)color->n)
                    fail("bad-request", "needs color, 1 to 7, or 0 to clear it");
                tx.setState(key, "mark", Value::number(color->n));
            } else if (op == "rate") {
                const int64_t rating = optNumber(r, "rating", -1);
                if (rating < 0 || rating > 5) fail("bad-request", "needs rating, 0 to 5");
                tx.setState(key, "rating", Value::number((double)rating));
            } else if (op == "tag") {
                std::vector<std::string> tags = state.tags(key);
                for (auto& t : optStrings(r, "add"))
                    if (std::find(tags.begin(), tags.end(), t) == tags.end()) tags.push_back(t);
                for (auto& t : optStrings(r, "remove")) tags.erase(std::remove(tags.begin(), tags.end(), t), tags.end());
                tx.setState(key, "tags", Value::strings(tags));
            } else {
                const Value* on = r.get("on");
                if (!on || on->type != Value::Bool) fail("bad-request", "needs on, true or false");
                std::vector<std::string> hidden = state.hidden(key);
                for (auto& t : needStrings(r, "tags")) {
                    const auto at = std::find(hidden.begin(), hidden.end(), t);
                    if (on->b && at == hidden.end()) hidden.push_back(t);
                    if (!on->b && at != hidden.end()) hidden.erase(at);
                }
                tx.setState(key, "hidden", Value::strings(hidden));
            }
        }
        return ok;
    }

    Value handled = manage(op, r, tx);
    if (handled.type == Value::Object) return handled;
    fail("unknown-op", "no op " + op);
}

// ---- undo and redo --------------------------------------------------------------------------------------------------

Value Library::Core::undoRedo(bool redo, Tx& tx) {
    auto opOf = [](const Value& e) {
        const Value* req = e.get("request");
        return req && req->get("op") ? req->get("op")->str() : std::string();
    };
    int target = -1;
    for (int k = (int)journal.size() - 1; k >= 0; --k) {
        const std::string op = opOf(journal[(size_t)k]);
        const int64_t id = (int64_t)journal[(size_t)k].get("id")->n;
        if (!redo) {
            if (op == "undo" || op == "redo" || undone(id)) continue;
            target = k;
            break;
        }
        if (op != "undo" && op != "redo") break;   // written after the undo: nothing to redo
        if (op == "undo" && !undone(id)) {
            target = k;
            break;
        }
    }
    if (target < 0) {
        const bool pruned = !journal.empty() && (int64_t)journal.front().get("id")->n > 1;
        if (pruned && !redo) fail("gone", "the entry to undo has left the journal");
        fail("not-found", redo ? "nothing to redo" : "nothing to undo");
    }
    const Value entry = journal[(size_t)target];
    const int64_t undoes = (int64_t)entry.get("id")->n;
    const Value* change = entry.get("change");
    tx.carry = false;
    if (const Value* files = change ? change->get("files") : nullptr) {
        for (auto it = files->items.rbegin(); it != files->items.rend(); ++it) {
            const Value& o = *it;
            const std::string op = o.get("do") ? o.get("do")->str() : "";
            const int src = sourceIndex(o.get("source") ? o.get("source")->str() : "");
            const std::string in = o.get("in") ? o.get("in")->str() : "";
            const std::string to = o.get("to") ? o.get("to")->str() : o.get("from") ? o.get("from")->str() : "";
            const std::string content = o.get("content") ? o.get("content")->str() : "";
            if (op == "same") continue;
            if (src < 0) fail("gone", "the source of " + in + " is no longer the library's");
            const fs::path at = absolute(src, in);
            auto changedSince = [&](const fs::path& p, const std::string& path) {
                if (!there(p)) {
                    Value extra = Value::object();
                    extra.set("path", Value::string(path));
                    fail("conflict", path + " is no longer there", extra);
                }
                if (!content.empty() && contentAt(p) != content) {
                    Value extra = Value::object();
                    extra.set("path", Value::string(path));
                    fail("conflict", path + " changed since", extra);
                }
            };
            if (op == "write") {
                changedSince(at, in);
                tx.trash(src, in);
            } else if (op == "history" && o.get("copy") && o.get("copy")->b) {
                if (there(absolute(src, to))) tx.trash(src, to);
            } else if (op == "history" || op == "trash") {
                tx.restore(src, in, to);
            } else if (op == "restore") {
                changedSince(at, in);
                tx.unrestore(src, in, to);
            } else if (op == "move") {
                const int toSrc = sourceIndex(o.get("toSource") ? o.get("toSource")->str() : "");
                const std::string toIn = o.get("toIn") ? o.get("toIn")->str() : "";
                if (toSrc < 0) fail("gone", "the source of " + toIn + " is no longer the library's");
                changedSince(absolute(toSrc, toIn), toIn);
                tx.move(toSrc, toIn, src, in);
            } else if (op == "mkdir") {
                tx.rmdir(src, in);
            } else if (op == "rmdir") {
                tx.mkdir(src, in);
            }
        }
    }
    if (const Value* st = change ? change->get("state") : nullptr)
        for (auto it = st->items.rbegin(); it != st->items.rend(); ++it)
            if (it->get("member") && it->get("member")->str() == "markName")
                tx.setMarkName(it->get("color") ? (int)it->get("color")->n : 0, it->get("from") ? it->get("from")->str() : "");
            else
                tx.setState(it->get("key") ? it->get("key")->str() : "", it->get("member") ? it->get("member")->str() : "",
                            it->get("from") ? *it->get("from") : Value());
    if (const Value* keys = change ? change->get("keys") : nullptr)
        for (auto& k : keys->items) {
            Value back = Value::object();
            back.set("from", k.get("to") ? *k.get("to") : Value());
            back.set("to", k.get("from") ? *k.get("from") : Value());
            tx.keys.items.push_back(back);
        }
    Value ok = Value::object();
    ok.set("undoes", Value::number((double)undoes));
    return ok;
}

// ---- the requests that write ---------------------------------------------------------------------------------------

Value Library::Core::writes(const std::string& op, const Value& r, bool& handled) {
    static const char* const kWrites[] = {"save", "put", "describe", "editPatch", "createPack", "editPack", "renamePack", "removePack",
                                          "copyPack", "createSection", "renameSection", "removeSection", "move", "copy", "duplicate",
                                          "remove", "restore", "emptyTrash", "refresh", "batch", "star", "rate", "tag", "hide", "mark", "junk", "markName", "undo",
                                          "redo", "bulk", "rename", "validate", "dedupe", "import", "export"};
    handled = false;
    for (const char* w : kWrites) handled |= op == w;
    if (!handled) return Value();

    if (op == "refresh") {
        Value out = look(optBool(r, "force", false), {}, true);
        const Value* changed = out.get("changed");
        if (changed && !changed->items.empty()) {
            Value ev = Value::object();
            ev.set("event", Value::string("changed"));
            ev.set("packs", *changed);
            ev.set("keys", Value::array());
            ev.set("why", Value::string("refresh"));
            send(ev);
        }
        return out;
    }

    const bool dry = optBool(r, "dryRun", false);
    std::unique_ptr<FileLock> lock;
    if (!dry) lock = std::make_unique<FileLock>(u8(config.userData) / "library.lock", [&] {
        if (quit) throw Closing();
    });
    readState(true);
    readJournal(true);

    if (op == "emptyTrash") {
        const int64_t before = optNumber(r, "before", -1);
        Value deleted = Value::array();
        double size = 0;
        std::set<int64_t> ids;
        for (size_t s = 0; s < config.sources.size(); ++s) {
            if (!config.sources[s].writable || config.sources[s].path.empty()) continue;
            std::error_code ec;
            const fs::path trash = absolute((int)s, ".synp-trash");
            for (fs::directory_iterator it(trash, ec), end; !ec && it != end; it.increment(ec)) {
                const std::string name = it->path().filename().u8string();
                if (name.empty() || name.find_first_not_of("0123456789") != std::string::npos || name.size() > 15) continue;
                const int64_t id = std::stoll(name);
                if (before >= 0 && id >= before) continue;
                ids.insert(id);
                for (fs::recursive_directory_iterator f(it->path(), ec), last; !ec && f != last; f.increment(ec))
                    if (f->is_regular_file(ec)) size += (double)f->file_size(ec);
                if (!dry) {
                    std::error_code rm;
                    fs::remove_all(it->path(), rm);
                    if (rm) fail("io", "cannot delete " + u8s(it->path()) + ": " + rm.message());
                }
            }
        }
        for (int64_t id : ids) deleted.items.push_back(Value::number((double)id));
        Value ok = Value::object();
        ok.set("deleted", deleted);
        ok.set("size", Value::number(size));
        return ok;
    }

    Tx tx(*this, dry, nextJournalId());
    try {
        Value ok;
        int64_t undoes = 0;
        if (op == "undo" || op == "redo") {
            ok = undoRedo(op == "redo", tx);
            undoes = (int64_t)ok.get("undoes")->n;
        } else if (op == "batch") {
            const Value* list = r.get("requests");
            if (!list || list->type != Value::Array) fail("bad-request", "needs requests, an array");
            Value results = Value::array();
            for (size_t k = 0; k < list->items.size(); ++k) {
                const Value& sub = list->items[k];
                try {
                    if (sub.type != Value::Object) fail("bad-request", "a request is an object");
                    const std::string subOp = needString(sub, "op");
                    for (const char* no : kNotInBatch)
                        if (subOp == no) fail("bad-request", "a batch cannot hold " + subOp);
                    bool sub_handled = false;
                    for (const char* w : kWrites) sub_handled |= subOp == w;
                    if (!sub_handled) fail("unknown-op", "no op " + subOp);
                    results.items.push_back(doWrite(subOp, sub, tx));
                    tx.settle();
                } catch (Failure& f) {
                    f.extra.set("at", Value::number((double)k));
                    throw;
                }
            }
            ok = Value::object();
            ok.set("results", results);
        } else {
            ok = doWrite(op, r, tx);
        }
        const Value change = tx.commit(r, undoes);
        ok.set("change", change);
        if (!dry && tx.changed()) {
            Value ev = Value::object();
            ev.set("event", Value::string("changed"));
            ev.set("packs", change.get("packs") ? *change.get("packs") : Value::array());
            Value keys = Value::array();
            for (auto& s : tx.state.items)
                if (s.get("key")) keys.items.push_back(*s.get("key"));
            for (auto& k : tx.keys.items) keys.items.push_back(*k.get("to"));
            ev.set("keys", keys);
            bool files = false;
            for (auto& o : tx.ops) files |= o.op != "same";
            ev.set("why", Value::string(files ? "write" : "state"));
            send(ev);
        }
        return ok;
    } catch (...) {
        tx.rollback();
        throw;
    }
}

} // namespace synp
