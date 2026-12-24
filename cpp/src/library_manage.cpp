// SPDX-License-Identifier: MIT
// library_manage.cpp - the management tools (spec/library.md, section 10): edits and renames of many patches at once,
// a check of the patches with its fixes, the items that hold the same, files brought in, and a pack or patches taken
// out as a .synpack or a bank. Each that changes files is one journal entry.
#include "library_tx.h"
#include <sqlite3.h>
#include <algorithm>
#include <regex>

namespace synp {

using namespace lib;

namespace {

Value itemValue(const std::string& key, const std::string& pack, const std::string& path, int entry = -1) {
    Value v = Value::object();
    v.set("key", Value::string(key));
    v.set("pack", Value::string(pack));
    v.set("path", Value::string(path));
    if (entry >= 0) v.set("entry", Value::number(entry));
    return v;
}

Value skippedValue(const std::string& key, const std::string& reason) {
    Value v = Value::object();
    v.set("key", Value::string(key));
    v.set("reason", Value::string(reason));
    return v;
}

std::string replaceAll(std::string s, const std::string& find, const std::string& with) {
    if (find.empty()) return s;
    for (size_t at = s.find(find); at != std::string::npos; at = s.find(find, at + with.size())) s.replace(at, find.size(), with);
    return s;
}

Value rowJson(const CatalogItem& r) {
    auto textOrNull = [](const std::string& s) { return s.empty() ? Value() : Value::string(s); };
    Value row = Value::array();
    row.items.push_back(Value::string(r.key));
    row.items.push_back(Value::number(r.file));
    row.items.push_back(r.entry < 0 ? Value() : Value::number(r.entry));
    row.items.push_back(r.parent < 0 ? Value() : Value::number(r.parent));
    row.items.push_back(Value());   // section, set below from the file
    row.items.push_back(Value::string(r.name));
    row.items.push_back(Value::string(r.kind));
    row.items.push_back(textOrNull(r.synth));
    row.items.push_back(Value::strings(r.category));
    row.items.push_back(textOrNull(r.categoryNative));
    row.items.push_back(Value::strings(r.creators));
    row.items.push_back(Value::strings(r.tags));
    row.items.push_back(textOrNull(r.group));
    row.items.push_back(textOrNull(r.variant));
    row.items.push_back(Value::number(r.primary ? 1 : 0));
    row.items.push_back(r.program < 0 ? Value() : Value::number(r.program));
    row.items.push_back(Value::number(r.flags));
    row.items.push_back(Value::number(r.preview ? 1 : 0));
    row.items.push_back(Value::strings(r.generated));
    row.items.push_back(r.part < 1 ? Value() : Value::number(r.part));
    row.items.push_back(textOrNull(r.content));
    row.items.push_back(r.payload.empty() ? Value() : Value::strings(r.payload));
    return row;
}

} // namespace

// The entries of a pack file or a .synpack being made: written as a patch's are (format.md 3.2), media stored; an
// entry with no date of its own takes the newest of the others', else at.
std::vector<uint8_t> lib::packZip(std::vector<zip::Entry> entries, const std::string& at) {
    const std::string newest = zip::newest(entries);
    for (auto& e : entries)
        if (e.modified.empty()) e.modified = newest.empty() ? at : newest;
    std::sort(entries.begin(), entries.end(), [](const zip::Entry& a, const zip::Entry& b) { return json::compareUtf16(a.name, b.name) < 0; });
    std::vector<bool> deflate;
    for (auto& e : entries) {
        const std::string ext = extOf(e.name);
        deflate.push_back(!(ext == "ogg" || ext == "jpg" || ext == "jpeg" || ext == "png" || ext == "webp"));
    }
    return zip::write(entries, deflate);
}

Value Library::Core::manage(const std::string& op, const Value& r, Tx& tx) {
    Value ok = Value::object();
    Catalog cat(db);

    // The patches a request names: by keys, every file a key names; by a query, every item it gives.
    auto named = [&](bool allowQuery) {
        std::vector<Found> out;
        if (const Value* q = r.get("query"); allowQuery && q && q->type != Value::Null && !r.get("keys")) {
            CatalogQuery query;
            stateQuery(q, query);
            for (auto& row : cat.rowsOf(cat.hitsOf(query, false))) out.push_back({row.pack, row.file, (int)row.entry, row.id});
            if (!cat.error().empty()) fail("io", "the catalog: " + cat.error());
            return out;
        }
        // Each key names one file, as editPatch's does: a key that names several is refused with ambiguous (section 4).
        for (auto& key : needStrings(r, "keys")) out.push_back(findOne(key));
        return out;
    };
    auto keyOf = [&](const Found& f) {
        const std::vector<CatalogRow> rows = cat.rowsOf({f.id});
        return rows.empty() ? std::string() : rows[0].key;
    };

    if (op == "bulk") {
        const Value* set = r.get("set");
        if (set && set->type != Value::Object && set->type != Value::Null) fail("bad-request", "set must be an object");
        const Value* setObj = set && set->type == Value::Object && !set->members.empty() ? set : nullptr;
        const std::vector<std::string> add = optStrings(r, "addTags"), take = optStrings(r, "removeTags");
        Value skipped = Value::array(), edited = Value::array();
        std::set<std::pair<std::string, std::string>> seen;
        for (auto& f : named(true)) {
            const std::string key = keyOf(f);
            if (f.entry >= 0) {
                skipped.items.push_back(skippedValue(key, "entry"));
                continue;
            }
            if (!seen.insert({f.slug, f.path}).second) continue;
            const PackInfo* p = packOf(f.slug);
            if (!p) continue;
            if (!p->writable) {
                // A read-only pack's patch takes the tags as the user's own; nothing else is done to it.
                if (!add.empty() || !take.empty()) {
                    std::vector<std::string> tags = state.tags(key);
                    for (auto& t : add)
                        if (std::find(tags.begin(), tags.end(), t) == tags.end()) tags.push_back(t);
                    for (auto& t : take) tags.erase(std::remove(tags.begin(), tags.end(), t), tags.end());
                    tx.setState(key, "tags", Value::strings(tags));
                }
                if (setObj) skipped.items.push_back(skippedValue(key, p->reason));
                continue;
            }
            edited.items.push_back(Value::string(editOne(f, setObj, {}, add, take, "", tx)));
        }
        ok.set("edited", edited);
        ok.set("skipped", skipped);
        return ok;
    }

    if (op == "rename") {
        const std::vector<std::string> keys = needStrings(r, "keys");
        const std::vector<std::string> names = optStrings(r, "names"), paths = optStrings(r, "paths");
        const std::string findText = optString(r, "find"), with = optString(r, "replace");
        const bool regex = optBool(r, "regex", false);
        if (!names.empty() && names.size() != keys.size()) fail("bad-request", "names needs one name for each key");
        if (names.empty() && findText.empty()) fail("bad-request", "needs names, or find and replace");
        if (!paths.empty() && paths.size() != keys.size()) fail("bad-request", "paths needs one path for each key");
        std::regex pattern;
        if (names.empty() && regex) {
            try {
                pattern = std::regex(findText, std::regex::ECMAScript);
            } catch (std::regex_error& e) {
                fail("bad-request", std::string("find is no regular expression: ") + e.what());
            }
        }
        Value renamed = Value::array(), skipped = Value::array();
        for (size_t k = 0; k < keys.size(); ++k) {
            const Found f = findOne(keys[k]);
            if (f.entry >= 0) {
                skipped.items.push_back(skippedValue(keys[k], "entry"));
                continue;
            }
            const std::vector<CatalogRow> rows = cat.rowsOf({f.id});
            const std::string was = rows.empty() ? "" : rows[0].name;
            const std::string name = !names.empty() ? names[k] : regex ? std::regex_replace(was, pattern, with) : replaceAll(was, findText, with);
            const PackInfo* p = packOf(f.slug);
            if (!p) continue;
            if (!p->writable) {
                skipped.items.push_back(skippedValue(keys[k], p->reason));
                continue;
            }
            std::string key = keys[k];
            if (name != was) {
                Value set = Value::object();
                set.set("name", Value::string(name));
                key = editOne(f, &set, {}, {}, {}, "", tx);
            }
            std::string path = f.path;
            if (!paths.empty() && !paths[k].empty() && paths[k] != f.path) {
                const PackInfo& w = writablePack(f.slug);   // a pack file's files in its work folder (8.5)
                const int src = w.source;
                const std::string from = inSource(w, f.path), to = inSource(w, paths[k]);
                if (there(absolute(src, to)) && lowerAscii(to) != lowerAscii(from)) taken(paths[k]);
                tx.carryFrom(src, from, src, to);
                tx.move(src, from, src, to);
                path = paths[k];
            }
            Value v = Value::object();
            v.set("key", Value::string(key));
            v.set("pack", Value::string(f.slug));
            v.set("path", Value::string(path));
            v.set("from", Value::string(was));
            v.set("to", Value::string(name));
            renamed.items.push_back(v);
        }
        ok.set("renamed", renamed);
        ok.set("skipped", skipped);
        return ok;
    }

    if (op == "validate") {
        const bool fix = optBool(r, "fix", false);
        std::vector<Found> files;
        if (const Value* pack = r.get("pack"); pack && pack->type != Value::Null) {
            const PackInfo* p = packOf(needString(r, "pack"));
            if (!p) {
                Value extra = Value::object();
                extra.set("pack", Value::string(pack->str()));
                fail("not-found", "no pack " + pack->str(), extra);
            }
            for (auto& f : p->files) files.push_back({p->slug, f.path, -1, 0});
            // A file the look could not take is a problem of the pack too.
        } else {
            for (auto& f : named(false))
                if (f.entry < 0) files.push_back(f);
        }
        Value problemsOut = Value::array();
        int fixed = 0;
        auto say = [&](const std::string& key, const std::string& slug, const std::string& path, const std::string& what, const Value& howFixed) {
            Value v = Value::object();
            v.set("key", Value::string(key));
            v.set("pack", Value::string(slug));
            v.set("path", Value::string(path));
            v.set("problem", Value::string(what));
            v.set("fix", howFixed);
            problemsOut.items.push_back(v);
        };
        for (auto& f : files) {
            const PackInfo* p = packOf(f.slug);
            if (!p) continue;
            std::string key;
            for (auto& [entry, k] : keysAt(f.slug, f.path))
                if (entry < 0) key = k;
            const std::string ext = extOf(f.path);
            if (ext != "synp" && ext != "fsvr") continue;
            std::vector<uint8_t> bytes;
            bool folder = false;
            Patch patch;
            std::string err;
            if (!fileBytes(*p, f.path, bytes, folder) || !synp::read(bytes, patch, err)) {
                say(key, f.slug, f.path, "a damaged file" + (err.empty() ? std::string() : ": " + err), Value());
                continue;
            }
            for (auto& pr : patch.problems) say(key, f.slug, f.path, "meta.json: " + pr, Value());
            if (ext != "synp") continue;
            Value set = Value::object();
            const std::string uid = patch.text("uid");
            bool newUidNeeded = false;
            if (!isUid(uid)) {
                say(key, f.slug, f.path, "no uid", Value::string("a new uid"));
                newUidNeeded = true;
            } else {
                for (auto& other : find(uidKey(uid)))
                    if (other.slug != f.slug || other.path != f.path) newUidNeeded = true;
                if (newUidNeeded) say(key, f.slug, f.path, "a duplicate uid", Value::string("a new uid"));
            }
            // What the adapter reads of the payload against what meta.json says.
            const std::vector<uint8_t> syx = sysex(patch);
            Adapter::Sniffed sniffed;
            const Adapter* a = syx.empty() ? nullptr : adapterForFile(kSysex, syx, &sniffed);
            if (a && !sniffed.kind.empty() && !patch.text("kind").empty() && sniffed.kind != patch.text("kind")) {
                say(key, f.slug, f.path, "kind is " + patch.text("kind") + ", the payload holds a " + sniffed.kind, Value::string("kind " + sniffed.kind));
                set.set("kind", Value::string(sniffed.kind));
            }
            if (a) {
                std::vector<Adapter::Item> items;
                const Value* contents = patch.meta.get("contents");
                if (contents && contents->type == Value::Array && a->contents(syx, items) && items.size() > 1 &&
                    items.size() != contents->items.size()) {
                    say(key, f.slug, f.path,
                        "contents lists " + std::to_string(contents->items.size()) + ", the payload holds " + std::to_string(items.size()),
                        Value::string("contents from the payload"));
                    Value list = Value::array();
                    for (auto& it : items) {
                        Value c = Value::object();
                        c.set("kind", Value::string(it.kind));
                        c.set("name", Value::string(it.name));
                        list.items.push_back(c);
                    }
                    set.set("contents", list);
                }
            }
            if (!fix || !p->writable || (set.members.empty() && !newUidNeeded)) continue;
            // editOne gives a .synp whose uid another file has a new one.
            editOne(f, set.members.empty() ? nullptr : &set, {}, {}, {}, "", tx);
            ++fixed;
        }
        ok.set("problems", problemsOut);
        ok.set("fixed", Value::number(fixed));
        return ok;
    }

    if (op == "dedupe") {
        const std::string pack = optString(r, "pack");
        if (!pack.empty() && !packOf(pack)) {
            Value extra = Value::object();
            extra.set("pack", Value::string(pack));
            fail("not-found", "no pack " + pack, extra);
        }
        Value groups = Value::array();
        auto group = [&](const char* by, const char* sql) {
            std::map<std::string, std::vector<Value>> found;
            std::vector<std::string> order;
            Stmt s(db, sql);
            while (s.row()) {
                const std::string value = s.str(0);
                if (!found.count(value)) order.push_back(value);
                found[value].push_back(itemValue(s.str(3), s.str(1), s.str(2), s.isNull(4) ? -1 : (int)s.i64(4)));
            }
            for (auto& value : order) {
                const auto& items = found[value];
                if (items.size() < 2) continue;
                bool mine = pack.empty();
                for (auto& it : items) mine |= it.get("pack")->str() == pack;
                if (!mine) continue;
                Value g = Value::object();
                g.set("by", Value::string(by));
                g.set("value", Value::string(value));
                g.set("items", Value::array(items));
                groups.items.push_back(g);
            }
        };
        group("content",
              "SELECT f.content, p.slug, f.path, i.key, i.entry FROM files f JOIN packs p ON p.id = f.pack "
              "JOIN items i ON i.file = f.id AND i.entry IS NULL WHERE f.content IS NOT NULL AND f.content != '' ORDER BY f.content, i.id");
        group("key",
              "SELECT i.key, p.slug, f.path, i.key, i.entry FROM items i JOIN packs p ON p.id = i.pack JOIN files f ON f.id = i.file "
              "WHERE i.key LIKE 'h:%' AND i.entry IS NULL AND i.key IN (SELECT key FROM items WHERE key LIKE 'h:%' GROUP BY key HAVING count(*) > 1) "
              "ORDER BY i.key, i.id");
        ok.set("groups", groups);
        return ok;
    }

    if (op == "import") {
        const PackInfo& p = writablePack(needString(r, "pack"));
        const int src = p.source;
        const std::string slug = p.slug, packIn = p.inSource, section = optString(r, "section");
        const std::string as = optString(r, "as").empty() ? "raw" : optString(r, "as");
        if (as != "raw" && as != "synp") fail("bad-request", "as is raw or synp");
        std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
        if (const Value* list = r.get("files"); list && list->type != Value::Null) {
            if (list->type != Value::Array) fail("bad-request", "files must be an array of { name, bytes }");
            if (list->items.size() > 2000) fail("limits", "an import takes at most 2,000 files");
            for (auto& f : list->items) files.push_back({baseOf(needString(f, "name")), bytesMember(f, "bytes")});
        } else {
            const std::vector<std::string> paths = needStrings(r, "paths");
            if (paths.size() > 2000) fail("limits", "an import takes at most 2,000 files");
            for (auto& path : paths) {
                std::vector<uint8_t> bytes;
                if (!readBytes(u8(path), bytes)) {
                    Value extra = Value::object();
                    extra.set("path", Value::string(path));
                    fail("not-found", "cannot read " + path, extra);
                }
                files.push_back({u8(path).filename().u8string(), std::move(bytes)});
            }
        }
        const std::string folder = joinPath(packIn, section);
        std::set<std::string> made;   // names this import gives, folded, so two files never take one
        auto freeName = [&](const std::string& name) {
            std::string out = uniqueIn(src, folder, name);
            const std::string ext = name.rfind('.') != std::string::npos ? name.substr(name.rfind('.')) : "";
            const std::string stem = name.substr(0, name.size() - ext.size());
            for (int n = 2; made.count(lowerAscii(out)) || there(absolute(src, joinPath(folder, out))); ++n) out = stem + " " + std::to_string(n) + ext;
            made.insert(lowerAscii(out));
            return out;
        };
        Value out = Value::array(), skipped = Value::array();
        Numbering& numbers = tx.numbersOf(p);
        for (auto& [name, bytes] : files) {
            if (as == "raw") {
                // The name as given, its extension's case kept.
                const size_t dot = name.rfind('.');
                const std::string file = freeName(safeName(stemOf(name)) + (dot == std::string::npos || dot == 0 ? "" : name.substr(dot)));
                tx.write(src, joinPath(folder, file), extOf(file) == "synp" ? ownUid(bytes, slug, joinPath(section, file)) : bytes);
                Value v = Value::object();
                v.set("name", Value::string(name));
                v.set("path", Value::string(joinPath(section, file)));
                out.items.push_back(v);
                continue;
            }
            Adapter::Sniffed sniffed;
            const Adapter* a = adapterForFile(name, bytes, &sniffed);
            if (!a) {
                Value v = Value::object();
                v.set("name", Value::string(name));
                v.set("reason", Value::string("no-adapter"));
                skipped.items.push_back(v);
                continue;
            }
            std::vector<Adapter::Item> items;
            if (!a->contents(bytes, items) || items.empty()) {
                Adapter::Item whole;
                whole.name = stemOf(name);
                whole.kind = sniffed.kind;
                whole.synth = sniffed.synth;
                whole.bytes = bytes;
                items = {whole};
            }
            for (auto& it : items) {
                Patch patch;
                const std::string uid = newUid();
                patch.meta = Value::object();
                patch.meta.set("format", Value::string(kFormat));
                patch.meta.set("version", Value::number(kVersion));
                patch.meta.set("uid", Value::string(uid));
                patch.meta.set("name", Value::string(it.name.empty() ? stemOf(name) : it.name));
                patch.meta.set("kind", Value::string(it.kind.empty() ? sniffed.kind : it.kind));
                const std::string synth = it.synth.empty() ? sniffed.synth : it.synth;
                if (!synth.empty()) patch.meta.set("synth", Value::string(synth));
                if (!it.category.empty()) patch.meta.set("category", Value::strings(it.category));
                if (!it.categoryNative.empty()) patch.meta.set("categoryNative", Value::string(it.categoryNative));
                patch.meta.set("created", Value::string(today()));
                patch.meta.set("modified", Value::string(today()));
                Value list = Value::array();
                std::vector<PayloadBytes> split;
                if (!a->split(it.bytes, split) || split.empty()) split = {{kSysex, "sysex", {it.kind.empty() ? sniffed.kind : it.kind}, it.bytes}};
                for (auto& pay : split) {
                    Value l = Value::object();
                    l.set("file", Value::string(pay.file));
                    l.set("type", Value::string(pay.type.empty() ? "sysex" : pay.type));
                    l.set("holds", Value::strings(pay.holds));
                    list.items.push_back(l);
                    patch.put(pay.file, pay.bytes);
                }
                patch.meta.set("payload", list);
                Value origin = Value::object();
                origin.set("file", Value::string(name));
                origin.set("imported", Value::string(today()));
                if (!config.builder.empty()) origin.set("tool", Value::string(config.builder));
                patch.meta.set("origin", origin);
                const std::string file = freeName(numbers.name(patch.text("kind"), safeName(patch.text("name"))) + ".synp");
                tx.write(src, joinPath(folder, file), write(patch, zipNow()));
                Value v = Value::object();
                v.set("name", Value::string(name));
                v.set("path", Value::string(joinPath(section, file)));
                v.set("key", Value::string(uidKey(uid)));
                out.items.push_back(v);
            }
        }
        ok.set("files", out);
        ok.set("skipped", skipped);
        return ok;
    }

    if (op == "export") {
        const std::string to = needString(r, "to");
        if (to != "synpack" && to != "bank") fail("bad-request", "to is synpack or bank");
        // The patches: a pack's, or the files the keys name.
        std::vector<Found> files;
        const PackInfo* whole = nullptr;
        if (const Value* pack = r.get("pack"); pack && pack->type != Value::Null) {
            whole = packOf(needString(r, "pack"));
            if (!whole) {
                Value extra = Value::object();
                extra.set("pack", Value::string(pack->str()));
                fail("not-found", "no pack " + pack->str(), extra);
            }
            if (to == "synpack" && whole->kind == PackInfo::PackFile) {
                // A pack file is a .synpack already: its bytes, as they are.
                std::vector<uint8_t> bytes;
                if (!readBytes(absolute(whole->source, whole->inSource), bytes)) fail("io", "cannot read " + whole->inSource);
                ok.set("bytes", Value::binary(std::move(bytes)));
                return ok;
            }
            if (whole->kind == PackInfo::Index) {
                // An index's pack has no folder to list: its files are the ones its index lists (format.md 7.4), each
                // read through the source's read by the path the index gives it, as get reads them (section 2).
                if (!config.sources[(size_t)whole->source].read) {
                    Value extra = Value::object();
                    extra.set("pack", Value::string(whole->slug));
                    fail("not-found", "the files of " + whole->slug + " are not where the library can read them", extra);
                }
                const Value* listed = indexDocs[(size_t)whole->source][(size_t)whole->indexDoc].get("files");
                if (listed && listed->type == Value::Array)
                    for (auto& f : listed->items)
                        if (f.type == Value::Array && !f.items.empty() && f.items[0].type == Value::String)
                            files.push_back({whole->slug, f.items[0].str(), -1, 0});
            } else {
                for (auto& f : whole->files) files.push_back({whole->slug, f.path, -1, 0});
            }
        } else {
            for (auto& f : named(false)) {
                if (f.entry >= 0) fail("bad-request", "an entry alone cannot be exported");
                files.push_back(f);
            }
        }
        if (to == "bank") {
            const std::string kind = optString(r, "kind");
            std::vector<PayloadBytes> pays;
            std::string bankKind = kind, synth;
            for (auto& f : files) {
                const PackInfo* p = packOf(f.slug);
                std::vector<uint8_t> bytes;
                bool folder = false;
                Patch patch;
                std::string err;
                if (!p || !fileBytes(*p, f.path, bytes, folder)) fail("io", "cannot read " + f.path);
                if (!synp::read(bytes, patch, err)) {
                    pays.push_back({baseOf(f.path), extOf(f.path), {}, bytes});
                    continue;
                }
                if (bankKind.empty()) bankKind = patch.text("kind");
                if (!kind.empty() && patch.text("kind") != kind) continue;
                if (synth.empty()) synth = patch.text("synth");
                for (auto& pay : payloads(patch))
                    if (const zip::Entry* e = patch.entry(pay.file)) pays.push_back({pay.file, pay.type, pay.holds, e->data});
            }
            const Adapter* a = adapterForSynth(synth);
            std::vector<uint8_t> bank;
            if (!a || !a->toBank(pays, bank)) {
                Value extra = Value::object();
                extra.set("kind", Value::string(bankKind));
                extra.set("call", Value::string("toBank"));
                fail("no-adapter", "no adapter makes a bank of " + (bankKind.empty() ? std::string("these") : bankKind), extra);
            }
            ok.set("bytes", Value::binary(std::move(bank)));
            return ok;
        }
        // A .synpack: pack.json, each file, patches exploded, and its index.json.
        Value manifest = whole && whole->hasManifest ? whole->manifest : Value::object();
        const std::string id = whole ? whole->id : "export";
        if (!manifest.get("id")) manifest.set("id", Value::string(id));
        if (!manifest.get("title")) manifest.set("title", Value::string(whole ? whole->title : "Export"));
        if (whole && whole->kind == PackInfo::Index) manifest.erase("items");   // the index's count, not pack.json's (format.md 7.1, 7.4)
        std::vector<zip::Entry> entries;
        // The rows of the patches as they go in: a pack of their own, read as a look reads one.
        PackInfo shape = whole ? *whole : PackInfo();
        {
            if (!whole) {
                shape.slug = "export";
                shape.id = id;
                shape.title = manifest.get("title")->str();
                shape.kind = PackInfo::Named;
                const PackInfo* first = files.empty() ? nullptr : packOf(files[0].slug);
                shape.source = first ? first->source : 0;
            }
            shape.files.clear();
            std::set<std::string> usedNames;
            for (auto& f : files) {
                const PackInfo* p = packOf(f.slug);
                if (!p) continue;
                bool folder = false;
                std::vector<uint8_t> bytes;
                if (!fileBytes(*p, f.path, bytes, folder)) fail("io", "cannot read " + f.path);
                std::string path = whole ? f.path : baseOf(f.path);
                if (!whole) {
                    // Patches of several packs may share a name: the later takes " 2", " 3" ... as 8.1 makes names.
                    const std::string ext = path.rfind('.') != std::string::npos ? path.substr(path.rfind('.')) : "";
                    const std::string stem = path.substr(0, path.size() - ext.size());
                    for (int n = 2; usedNames.count(lowerAscii(path)); ++n) path = stem + " " + std::to_string(n) + ext;
                    usedNames.insert(lowerAscii(path));
                }
                if (extOf(path) == "synp" && zip::is(bytes)) {
                    std::vector<zip::Entry> inner;
                    if (!zip::read(bytes, inner)) fail("io", "cannot read " + f.path);
                    for (auto& e : inner) entries.push_back({id + "/" + path + "/" + e.name, std::move(e.data), e.modified});
                } else {
                    entries.push_back({id + "/" + path, std::move(bytes)});
                }
                FileInfo fi;
                fi.path = path;
                fi.section = parentOf(path);
                fi.kind = extOf(path) == "synp" ? FileInfo::Synp : extOf(path) == "fsvr" ? FileInfo::Fsvr : FileInfo::Raw;
                shape.files.push_back(fi);
            }
            if (whole && whole->kind == PackInfo::Folder) {
                // The pack folder's own files beside its patches (format.md 7.2): its cover, the one pack.json's image
                // names or else the first of cover.jpg, .png, .webp, .svg (7.1); README.md; and items.json, which
                // the rows below read.
                std::vector<std::string> covers = {"cover.jpg", "cover.png", "cover.webp", "cover.svg"};
                if (const Value* image = manifest.get("image"); image && image->type == Value::String) {
                    const std::string& name = image->s;
                    const bool plain = !name.empty() && name != "." && name != ".." && name.find('/') == std::string::npos &&
                                       name.find('\\') == std::string::npos;
                    covers = plain ? std::vector<std::string>{name} : std::vector<std::string>{};
                }
                std::vector<std::string> own;
                for (auto& c : covers) {
                    bool folder = false;
                    std::vector<uint8_t> probe;
                    if (fileBytes(*whole, c, probe, folder) && !folder) {
                        own.push_back(c);
                        break;
                    }
                }
                own.push_back("README.md");
                own.push_back("items.json");
                for (auto& name : own) {
                    bool folder = false;
                    std::vector<uint8_t> bytes;
                    if (!fileBytes(*whole, name, bytes, folder) || folder) continue;
                    const std::string at = id + "/" + name;
                    if (std::any_of(entries.begin(), entries.end(), [&](const zip::Entry& e) { return e.name == at; })) continue;
                    entries.push_back({at, std::move(bytes)});
                }
            }
        }
        ok.set("bytes", Value::binary(synpackBytes(std::move(shape), whole && whole->kind == PackInfo::Index ? whole : nullptr, manifest,
                                                     id, std::move(entries))));
        return ok;
    }

    return Value();
}


std::vector<uint8_t> Library::Core::synpackBytes(PackInfo shape, const PackInfo* indexed, const Value& manifest, const std::string& id,
                                                 std::vector<zip::Entry> entries) {
    CatalogPack rows;
    std::map<std::string, std::string> claimed;
    Value record = Value::object();
    if (indexed) {
        // An index's pack is listed by its index (section 4): its rows go in as the library lists them, which
        // its files alone may not give (no adapter may read them).
        rows = rowsOf(*indexed, claimed, record);
    } else {
        // Read through a pack whose files come from these entries.
        std::map<std::string, std::vector<uint8_t>> byPath;
        for (auto& e : entries) byPath[e.name] = e.data;
        PackInfo reading = shape;
        reading.kind = PackInfo::Named;
        reading.indexDoc = -1;
        for (auto& f : reading.files)   // read through the entries, as a zipped .synp
            if (f.kind == FileInfo::Exploded) f.kind = FileInfo::Synp;
        // rowsOf reads Named packs through the source's read; give it these bytes for the time it runs.
        LibrarySource& s = config.sources[(size_t)reading.source];
        auto keepRead = s.read;
        const std::string prefix = id + "/";
        s.read = [&](const std::string& name, std::vector<uint8_t>& out) {
            const std::string path = reading.inSource.empty() ? name : name.substr(reading.inSource.size() + 1);
            if (auto it = byPath.find(prefix + path); it != byPath.end()) {
                out = it->second;
                return true;
            }
            std::vector<zip::Entry> under;
            const std::string folder = prefix + path + "/";   // an exploded patch: its entries, which sort together
            for (auto it = byPath.lower_bound(folder); it != byPath.end() && it->first.rfind(folder, 0) == 0; ++it)
                under.push_back({it->first.substr(folder.size()), it->second});
            if (under.empty()) return false;
            Patch patch;
            std::string err;
            const std::string at = zip::newest(under);
            if (!fromEntries(std::move(under), patch, err)) return false;
            out = writeStored(patch, at.empty() ? zipNow() : at);
            return true;
        };
        try {
            rows = rowsOf(reading, claimed, record);
        } catch (...) {
            s.read = keepRead;
            throw;
        }
        s.read = keepRead;
    }
    Value index = Value::object();
    index.set("format", Value::string("synpack-index"));
    index.set("version", Value::number(1));
    Value packInfo = manifest;
    packInfo.set("schema", Value::number(kPackSchema));
    int64_t patches = 0;
    for (auto& it : rows.items) patches += it.entry < 0 ? 1 : 0;
    packInfo.set("items", Value::number((double)patches));
    Value filesJson = Value::array();
    for (auto& f : rows.files) {
        Value row = Value::array();
        row.items.push_back(Value::string(f.path));
        row.items.push_back(Value::string(f.format));
        int64_t size = f.size;
        if (f.format == "synp") {
            size = 0;
            for (auto& e : entries)
                if (e.name.rfind(id + "/" + f.path + "/", 0) == 0) size += (int64_t)e.data.size();
        }
        row.items.push_back(Value::number((double)size));
        row.items.push_back(f.format == "synp" || f.hash.empty() ? Value() : Value::string(f.hash));
        row.items.push_back(f.content.empty() ? Value() : Value::string(f.content));
        filesJson.items.push_back(row);
    }
    Value items = Value::array();
    for (auto& it : rows.items) {
        Value row = rowJson(it);
        if (it.file >= 0 && (size_t)it.file < rows.files.size()) row.items[4] = Value::string(rows.files[(size_t)it.file].section);
        items.items.push_back(row);
    }
    Value columns = Value::strings({"key", "file", "entry", "parent", "section", "name", "kind", "synth", "category", "categoryNative",
                                    "creators", "tags", "group", "variant", "primary", "program", "flags", "preview", "generated",
                                    "part", "content", "payload"});
    const std::string listed = json::stringify(filesJson, 0) + json::stringify(items, 0);
    index.set("stamp", Value::string(sha256((const uint8_t*)listed.data(), listed.size()).substr(0, 16)));
    index.set("pack", packInfo);
    index.set("files", filesJson);
    index.set("columns", columns);
    index.set("items", items);
    const std::string indexText = json::stringify(index, 0) + "\n";
    entries.push_back({id + "/index.json", std::vector<uint8_t>(indexText.begin(), indexText.end())});
    const std::string packText = packJson(manifest);
    entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const zip::Entry& e) { return e.name == id + "/" + kPackManifest; }), entries.end());
    entries.push_back({id + "/" + kPackManifest, std::vector<uint8_t>(packText.begin(), packText.end())});
    if (entries.size() > 65535) fail("limits", "a .synpack holds at most 65,535 entries");
    return packZip(std::move(entries), zipNow());
}

} // namespace synp
