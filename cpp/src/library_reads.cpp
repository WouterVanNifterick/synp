// SPDX-License-Identifier: MIT
// library_reads.cpp - the library's reads (spec/library.md, section 7): the catalog's questions with the user's state
// in each row, the packs, a patch with its loads and bytes, its history, and two versions compared.
#include "library_core.h"
#include <sqlite3.h>
#include <algorithm>

namespace synp {

using namespace lib;

namespace lib {

const Value* member(const Value& r, const char* name) { return r.get(name); }

std::string needString(const Value& r, const char* name) {
    const Value* v = r.get(name);
    if (!v || v->type != Value::String || v->s.empty()) fail("bad-request", std::string("needs ") + name + ", a string");
    return v->s;
}

std::string optString(const Value& r, const char* name) {
    const Value* v = r.get(name);
    if (!v || v->type == Value::Null) return "";
    if (v->type != Value::String) fail("bad-request", std::string(name) + " must be a string");
    return v->s;
}

bool optBool(const Value& r, const char* name, bool def) {
    const Value* v = r.get(name);
    if (!v || v->type == Value::Null) return def;
    if (v->type != Value::Bool) fail("bad-request", std::string(name) + " must be true or false");
    return v->b;
}

int64_t optNumber(const Value& r, const char* name, int64_t def) {
    const Value* v = r.get(name);
    if (!v || v->type == Value::Null) return def;
    if (v->type != Value::Number) fail("bad-request", std::string(name) + " must be a number");
    return (int64_t)v->n;
}

std::vector<std::string> optStrings(const Value& r, const char* name) {
    const Value* v = r.get(name);
    if (!v || v->type == Value::Null) return {};
    if (!v->isStrings()) fail("bad-request", std::string(name) + " must be an array of strings");
    return v->stringList();
}

std::vector<std::string> needStrings(const Value& r, const char* name) {
    const Value* v = r.get(name);
    if (!v || !v->isStrings()) fail("bad-request", std::string("needs ") + name + ", an array of strings");
    return v->stringList();
}

Value textOrNull(const std::string& s) { return s.empty() ? Value() : Value::string(s); }
Value numberOrNull(int64_t n) { return n < 0 ? Value() : Value::number((double)n); }

} // namespace lib

// ---- rows ----------------------------------------------------------------------------------------------------------

Value Library::Core::rowValue(const CatalogRow& r) {
    Value v = Value::object();
    v.set("id", Value::number((double)r.id));
    v.set("key", Value::string(r.key));
    v.set("pack", Value::string(r.pack));
    v.set("packTitle", Value::string(r.packTitle));
    v.set("root", Value::string(r.root));
    v.set("packPath", Value::string(r.packPath));
    v.set("file", Value::string(r.file));
    v.set("entry", numberOrNull(r.entry));
    v.set("parent", textOrNull(r.parent));
    v.set("section", Value::string(r.section));
    v.set("name", Value::string(r.name));
    v.set("kind", Value::string(r.kind));
    v.set("synth", textOrNull(r.synth));
    v.set("category", Value::strings(r.category));
    v.set("categoryNative", textOrNull(r.categoryNative));
    v.set("creators", Value::strings(r.creators));
    v.set("group", textOrNull(r.group));
    v.set("variant", textOrNull(r.variant));
    v.set("primary", Value::boolean(r.primary));
    v.set("program", numberOrNull(r.program));
    v.set("flags", Value::number(r.flags));
    v.set("preview", Value::boolean(r.preview));
    v.set("part", numberOrNull(r.part));
    v.set("variants", Value::number((double)r.variants));
    v.set("content", textOrNull(r.content));
    v.set("copies", Value::number((double)r.copies));
    v.set("payload", Value::strings(r.payload));
    v.set("star", Value::boolean(state.star(r.key)));
    v.set("rating", Value::number(state.rating(r.key)));
    v.set("userTags", Value::strings(state.tags(r.key)));
    v.set("mark", Value::number(markOf(r.key)));
    v.set("junk", Value::boolean(junkOf(r.key)));
    return v;
}

Value Library::Core::tagsOf(const CatalogRow& row) {
    std::set<std::pair<std::string, std::string>> hidden;
    for (auto& h : state.hidden(row.key)) {
        const Tag tag = parseTag(h);
        hidden.insert({tag.key, tag.value});
    }
    Value tags = Value::array();
    Stmt s(db, "SELECT source, key, value FROM tags WHERE item = ? AND source <> 'user' ORDER BY rowid");
    s.number(row.id);
    while (s.row()) {
        if (s.str(0) == "creator" && hidden.count({s.str(1), s.str(2)})) continue;
        Value t = Value::object();
        t.set("source", Value::string(s.str(0)));
        t.set("key", Value::string(s.str(1)));
        t.set("value", Value::string(s.str(2)));
        tags.items.push_back(t);
    }
    return tags;
}

int Library::Core::markOf(const std::string& key) const {
    const Value* m = state.member(key, "mark");
    return m && m->type == Value::Number && m->n >= 1 && m->n <= 7 ? (int)m->n : 0;
}

bool Library::Core::junkOf(const std::string& key) const {
    const Value* j = state.member(key, "junk");
    return j && j->type == Value::Bool && j->b;
}

// A request's query as the catalog takes it; the user's state turned into the ids it allows, and junk left out
// unless the query asks for it (section 7). A request with no query has junk left out too.
void Library::Core::stateQuery(const Value* given, CatalogQuery& q) {
    static const Value none = Value::object();
    const Value& query = given && given->type != Value::Null ? *given : none;
    if (query.type != Value::Object) fail("bad-request", "query must be an object");
    q.text = optString(query, "text");
    q.kind = optString(query, "kind");
    q.synth = optString(query, "synth");
    q.category = optString(query, "category");
    q.pack = optString(query, "pack");
    q.root = optString(query, "root");
    q.tags = optStrings(query, "tags");
    q.tagWords = optStrings(query, "tagWords");
    q.sort = optStrings(query, "sort");
    for (auto& by : q.sort)
        if (!sortable(by)) fail("bad-request", "sort is by name, category, creator, kind, synth, pack or tag:<key>, not " + by);
    // entries: true, false, or "programs", the entries that are no parts of one sound (catalog.md 3.2).
    if (const Value* e = query.get("entries"); e && e->type == Value::String) {
        if (e->s != "programs") fail("bad-request", "entries is true, false or \"programs\"");
        q.entries = q.programs = true;
    } else if (e && e->type != Value::Null && e->type != Value::Bool) {
        fail("bad-request", "entries is true, false or \"programs\"");
    } else {
        q.entries = optBool(query, "entries", false);
    }
    if (const Value* plays = query.get("plays"); plays && plays->type != Value::Null) q.plays = needStrings(query, "plays");
    if (const Value* keys = query.get("keys"); keys && keys->type != Value::Null) q.keys = needStrings(query, "keys");
    const bool starred = optBool(query, "starred", false);
    const int64_t rating = optNumber(query, "rating", 0);
    const std::vector<std::string> userTags = optStrings(query, "userTags");
    std::vector<int> marks;
    if (const Value* list = query.get("marks"); list && list->type != Value::Null) {
        if (list->type != Value::Array) fail("bad-request", "marks must be an array of colours, 1 to 7");
        for (auto& m : list->items) {
            if (m.type != Value::Number || m.n < 1 || m.n > 7 || m.n != (double)(int)m.n) fail("bad-request", "marks must be an array of colours, 1 to 7");
            marks.push_back((int)m.n);
        }
    }
    const std::string junk = optString(query, "junk").empty() ? "hide" : optString(query, "junk");
    if (junk != "hide" && junk != "show" && junk != "only") fail("bad-request", "junk is hide, show or only");
    auto idsOf = [&](auto&& keep) {
        std::vector<int64_t> ids;
        for (auto& m : state.items().members)
            if (keep(m.first))
                for (auto& f : find(m.first)) ids.push_back(f.id);
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        return ids;
    };
    if (starred || rating > 0 || !userTags.empty() || !marks.empty() || junk == "only")
        q.ids = idsOf([&](const std::string& key) {
            if (starred && !state.star(key)) return false;
            if (rating > 0 && state.rating(key) < rating) return false;
            if (!userTags.empty()) {
                const std::vector<std::string> has = state.tags(key);
                for (auto& t : userTags)
                    if (std::find(has.begin(), has.end(), t) == has.end()) return false;
            }
            if (!marks.empty() && std::find(marks.begin(), marks.end(), markOf(key)) == marks.end()) return false;
            if (junk == "only" && !junkOf(key)) return false;
            return true;
        });
    if (junk == "hide") q.notIds = idsOf([&](const std::string& key) { return junkOf(key); });
}

// ---- a pack's files ------------------------------------------------------------------------------------------------

bool Library::Core::fileBytes(const PackInfo& p, const std::string& path, std::vector<uint8_t>& out, bool& folder) {
    folder = false;
    const LibrarySource& src = config.sources[(size_t)p.source];
    if (p.kind == PackInfo::Named) return src.read && src.read(inSource(p, path), out);
    // An index's pack has no folder: a file is read through the source's read by the path the index gives (section 2).
    if (p.kind == PackInfo::Index) return src.read && src.read(path, out);
    if (p.kind == PackInfo::PackFile) {
        std::vector<uint8_t> bytes;
        std::vector<zip::Entry> all;
        if (!readBytes(absolute(p.source, p.inSource), bytes) || !zip::read(bytes, all)) return false;
        // The pack's files under the folder it starts in, as packFileEntries finds them.
        std::string top;
        bool atTop = false;
        for (auto& e : all) atTop |= e.name == kPackManifest || e.name == "index.json";
        if (!atTop) {
            std::set<std::string> firsts;
            for (auto& e : all) firsts.insert(e.name.substr(0, e.name.find('/')));
            if (firsts.size() == 1) top = *firsts.begin() + "/";
        }
        for (auto& e : all)
            if (e.name == top + path) {
                out = std::move(e.data);
                return true;
            }
        std::vector<zip::Entry> under;
        for (auto& e : all)
            if (e.name.rfind(top + path + "/", 0) == 0) under.push_back({e.name.substr(top.size() + path.size() + 1), e.data, e.modified});
        if (under.empty()) return false;
        folder = true;
        Patch patch;
        std::string err;
        const std::string at = zip::newest(under);   // an exploded patch in a pack file keeps its dates
        if (!fromEntries(std::move(under), patch, err)) return false;
        out = writeStored(patch, at.empty() ? zipNow() : at);
        return true;
    }
    const fs::path abs = absolute(p.source, inSource(p, path));
    if (pending) pending->materialize(abs);   // a pack file's, put in its work folder now (8.5)
    std::error_code ec;
    if (fs::is_directory(abs, ec)) {
        folder = true;
        std::vector<zip::Entry> entries;
        Patch patch;
        std::string err;
        if (!folderEntries(abs, entries) || !fromEntries(std::move(entries), patch, err)) return false;
        out = writeStored(patch, zipNow());
        return true;
    }
    return readBytes(abs, out);
}

bool Library::Core::coverOf(const PackInfo& p, std::string& file, std::vector<uint8_t>& bytes) {
    std::vector<std::string> names = {"cover.jpg", "cover.png", "cover.webp", "cover.svg"};
    if (const Value* image = p.manifest.get("image"); image && image->type == Value::String) names = {image->s};
    for (auto& name : names) {
        const bool plain = !name.empty() && name != "." && name != ".." && name.find_first_of("/\\") == std::string::npos;
        bool folder = false;
        if (!plain || !fileBytes(p, name, bytes, folder) || folder) continue;
        file = name;
        return true;
    }
    return false;
}

std::string Library::Core::fileOnDisk(const PackInfo& p, const std::string& path) const {
    if (p.kind == PackInfo::Named || p.kind == PackInfo::Index || config.sources[(size_t)p.source].path.empty()) return "";
    if (p.kind == PackInfo::PackFile) return u8s(absolute(p.source, p.inSource));
    return u8s(absolute(p.source, inSource(p, path)));
}

std::string Library::Core::dirOf(const PackInfo& p) const {
    if (p.kind == PackInfo::Named || p.kind == PackInfo::Index || p.kind == PackInfo::PackFile || config.sources[(size_t)p.source].path.empty())
        return "";
    return u8s(absolute(p.source, p.inSource));
}

// ---- history -------------------------------------------------------------------------------------------------------

std::vector<int> Library::Core::historyOf(int source, const std::string& uid) const {
    std::vector<int> ns;
    std::error_code ec;
    const fs::path dir = absolute(source, ".synp-history/" + uid);
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().u8string();
        if (extOf(name) != "synp") continue;
        const std::string stem = stemOf(name);
        if (stem.empty() || stem.find_first_not_of("0123456789") != std::string::npos || stem.size() > 9) continue;
        ns.push_back(std::stoi(stem));
    }
    std::sort(ns.begin(), ns.end());
    return ns;
}

namespace {

std::string contentHash(const std::vector<uint8_t>& bytes) {
    std::string c;
    if (zip::is(bytes) && fileContent(bytes, c)) return c;
    return sha256Hex(bytes);
}

Value entryValue(const std::vector<uint8_t>& data) {
    Value v = Value::object();
    v.set("size", Value::number((double)data.size()));
    v.set("sha256", Value::string(sha256Hex(data)));
    return v;
}

} // namespace

// ---- the reads -----------------------------------------------------------------------------------------------------

Value Library::Core::reads(const std::string& op, const Value& r, bool& handled) {
    handled = true;
    Catalog cat(db);
    auto checkCatalog = [&] {
        if (!cat.error().empty()) fail("io", "the catalog: " + cat.error());
    };
    Value ok = Value::object();

    if (op == "search") {
        CatalogQuery q;
        stateQuery(r.get("query"), q);
        PageOptions page;
        page.offset = std::max<int64_t>(0, optNumber(r, "offset", 0));
        page.limit = std::min<int64_t>(10000, std::max<int64_t>(0, optNumber(r, "limit", 100)));
        page.fold = optBool(r, "fold", true);
        const Page found = cat.search(q, page);
        checkCatalog();
        Value rows = Value::array();
        const bool tags = optBool(r, "tags", false);
        for (auto& row : found.rows) {
            rows.items.push_back(rowValue(row));
            if (tags) rows.items.back().set("tags", tagsOf(row));
        }
        ok.set("total", Value::number((double)found.total));
        ok.set("rows", rows);
        ok.set("ready", Value::boolean(ready));
        return ok;
    }
    if (op == "facets") {
        CatalogQuery q;
        stateQuery(r.get("query"), q);
        for (auto& name : needStrings(r, "facets")) {
            Facet f;
            if (name == "kind") f = Facet::Kind;
            else if (name == "synth") f = Facet::Synth;
            else if (name == "category") f = Facet::Category;
            else if (name == "categoryNative") f = Facet::CategoryNative;
            else if (name == "pack") f = Facet::Pack;
            else if (name == "creator") f = Facet::Creator;
            else fail("bad-request", "no facet " + name);
            Value list = Value::array();
            for (auto& c : cat.facetCounts(q, f)) {
                Value v = Value::object();
                v.set("value", Value::string(c.value));
                v.set("count", Value::number((double)c.count));
                list.items.push_back(v);
            }
            checkCatalog();
            ok.set(name, list);
        }
        ok.set("ready", Value::boolean(ready));
        return ok;
    }
    if (op == "tags") {
        CatalogQuery q;
        stateQuery(r.get("query"), q);
        Value list = Value::array();
        for (auto& t : cat.tagCounts(q, (int)optNumber(r, "limit", 200))) {
            Value v = Value::object();
            v.set("source", Value::string(t.source));
            v.set("key", Value::string(t.key));
            v.set("value", Value::string(t.value));
            v.set("count", Value::number((double)t.count));
            list.items.push_back(v);
        }
        checkCatalog();
        ok.set("tags", list);
        ok.set("markNames", state.markNames());
        ok.set("ready", Value::boolean(ready));
        return ok;
    }
    if (op == "step") {
        // 7.1: the row `by` places from `key` among a query's rows, in search's order.
        const std::string key = needString(r, "key");
        CatalogQuery q;
        stateQuery(r.get("query"), q);
        const int64_t by = optNumber(r, "by", 1);
        const std::vector<int64_t> hits = cat.resultsOf(q, optBool(r, "fold", true));
        checkCatalog();
        int64_t at = -1;   // the first place an item of the key has among the rows
        for (auto& f : find(key)) {
            const auto it = std::find(hits.begin(), hits.end(), f.id);
            if (it != hits.end() && (at < 0 || it - hits.begin() < at)) at = it - hits.begin();
        }
        if (at < 0) {
            Value extra = Value::object();
            extra.set("key", Value::string(key));
            fail("not-in-view", key + " is not among the query's rows", extra);
        }
        const int64_t place = at + by;
        ok.set("key", Value());
        ok.set("row", Value());
        ok.set("place", Value());
        if (place >= 0 && place < (int64_t)hits.size()) {
            const std::vector<CatalogRow> rows = cat.rowsOf({hits[(size_t)place]});
            checkCatalog();
            if (!rows.empty()) {
                ok.set("key", Value::string(rows[0].key));
                ok.set("row", rowValue(rows[0]));
                ok.set("place", Value::number((double)place));
            }
        }
        ok.set("total", Value::number((double)hits.size()));
        ok.set("ready", Value::boolean(ready));
        return ok;
    }
    if (op == "similar") {
        // 7.2: twice the character: and feature: tags shared, plus 1 for the first category, plus 1 for the synth.
        const std::string key = needString(r, "key");
        const std::vector<Found> self = find(key);
        if (self.empty()) {
            Value extra = Value::object();
            extra.set("key", Value::string(key));
            fail("not-found", "no item has the key " + key, extra);
        }
        CatalogQuery q;
        stateQuery(r.get("query"), q);
        const bool fold = optBool(r, "fold", true);
        const int64_t limit = std::min<int64_t>(10000, std::max<int64_t>(0, optNumber(r, "limit", 50)));
        struct Info {
            int64_t head = 0;   // its group's head, or itself
            std::string category, synth;
            std::string content;   // what it holds; "" for not known
        };
        auto infoOf = [&](const std::vector<int64_t>& ids) {
            std::map<int64_t, Info> out;
            std::string list = "[";
            for (size_t k = 0; k < ids.size(); ++k) list += (k ? "," : "") + std::to_string(ids[k]);
            Stmt s(db, "SELECT id, coalesce(head, id), coalesce(category, ''), coalesce(synth, ''), coalesce(content, '') FROM items "
                       "WHERE id IN (SELECT value FROM json_each(?))");
            s.text(list + "]");
            while (s.row()) {
                std::string category = s.str(2);
                category = category.substr(0, category.find('\n'));
                out[s.i64(0)] = {s.i64(1), category, s.str(3), s.str(4)};
            }
            return out;
        };
        const char* const kTagged = "source IN ('creator', 'generated') AND lower(key) IN ('character', 'feature')";
        const int64_t selfId = self.front().id;
        const Info me = infoOf({selfId})[selfId];
        std::string mine = "[";
        {
            Stmt s(db, (std::string("SELECT DISTINCT lower(key) || ':' || lower(value) FROM tags WHERE item = ? AND ") + kTagged).c_str());
            s.number(selfId);
            for (int n = 0; s.row(); ++n) mine += (n ? "," : "") + json::stringify(Value::string(s.str(0)), 0);
        }
        mine += "]";
        // Each item that shares a tag, with how many.
        std::map<int64_t, int64_t> shared;
        {
            Stmt s(db, (std::string("SELECT item, count(DISTINCT lower(key) || ':' || lower(value)) FROM tags WHERE ") + kTagged +
                        " AND lower(key) || ':' || lower(value) IN (SELECT value FROM json_each(?)) GROUP BY item")
                           .c_str());
            s.text(mine);
            while (s.row()) shared[s.i64(0)] = s.i64(1);
        }
        const std::vector<int64_t> hits = cat.hitsOf(q, false);
        // The rows search gives, which each scored item is shown by.
        const std::vector<int64_t> shown = fold ? cat.hitsOf(q, true) : std::vector<int64_t>();
        checkCatalog();
        std::vector<int64_t> scored;
        for (auto& [id, n] : shared)
            if (std::binary_search(hits.begin(), hits.end(), id)) scored.push_back(id);
        const std::map<int64_t, Info> info = infoOf(scored);
        std::map<int64_t, int64_t> score;   // by the row that shows it
        std::map<int64_t, int64_t> shownBy; // a group's head (or an item's -id - 1), and the row search folds it into
        for (int64_t id : scored) {
            const auto it = info.find(id);
            if (it == info.end() || it->second.head == me.head) continue;   // the item itself, and its group
            if (!me.content.empty() && it->second.content == me.content) continue;   // and its copies
            const Info& i = it->second;
            const int64_t s = 2 * shared[id] + (!me.category.empty() && i.category == me.category ? 1 : 0) +
                              (!me.synth.empty() && i.synth == me.synth ? 1 : 0);
            int64_t row = id;
            if (fold && !std::binary_search(shown.begin(), shown.end(), id)) {
                // As search folds: the row of the item's group, else the row its copies fold into.
                const bool member = i.head != id;
                const int64_t by = member ? i.head : -id - 1;
                auto at = shownBy.find(by);
                if (at == shownBy.end()) {
                    Stmt v(db, member ? "SELECT id FROM items WHERE id = ?1 OR head = ?1 ORDER BY id"
                                      : "SELECT id FROM items WHERE content = (SELECT content FROM items WHERE id = ?1) ORDER BY id");
                    v.number(member ? i.head : id);
                    int64_t found = -1;
                    while (found < 0 && v.row())
                        if (std::binary_search(shown.begin(), shown.end(), v.i64(0))) found = v.i64(0);
                    at = shownBy.emplace(by, found < 0 ? id : found).first;
                }
                row = at->second;
            }
            score[row] = std::max(score[row], s);
        }
        std::vector<std::pair<int64_t, int64_t>> order(score.begin(), score.end());   // by id
        std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        if ((int64_t)order.size() > limit) order.resize((size_t)limit);
        std::vector<int64_t> ids;
        for (auto& o : order) ids.push_back(o.first);
        Value rows = Value::array();
        for (auto& row : cat.rowsOf(ids)) {
            Value v = rowValue(row);
            v.set("score", Value::number((double)score[row.id]));
            rows.items.push_back(v);
        }
        checkCatalog();
        ok.set("rows", rows);
        ok.set("ready", Value::boolean(ready));
        return ok;
    }
    if (op == "packs") {
        std::map<std::string, int64_t> counts;
        for (auto& l : cat.listPacks()) counts[l.slug] = l.items;
        checkCatalog();
        Value list = Value::array();
        for (auto& p : packs) {
            Value v = Value::object();
            v.set("slug", Value::string(p.slug));
            v.set("id", Value::string(p.id));
            v.set("source", Value::string(config.sources[(size_t)p.source].id));
            v.set("root", Value::string(config.sources[(size_t)p.source].root));
            v.set("title", Value::string(p.title));
            v.set("bank", numberOrNull(p.kind == PackInfo::Index ? -1 : bankNumber(p.name)));
            v.set("items", Value::number((double)counts[p.slug]));
            v.set("writable", Value::boolean(p.writable));
            if (!p.writable) v.set("reason", Value::string(p.reason));
            v.set("stamp", Value::string(p.stamp));
            if (const std::string dir = dirOf(p); !dir.empty()) v.set("dir", Value::string(dir));
            else if (p.kind == PackInfo::PackFile) v.set("file", Value::string(fileOnDisk(p, "")));
            list.items.push_back(v);
        }
        ok.set("packs", list);
        ok.set("problems", Value::array(problems));
        ok.set("ready", Value::boolean(ready));
        return ok;
    }
    if (op == "pack") {
        const std::string slug = needString(r, "pack");
        const PackInfo* p = packOf(slug);
        if (!p) {
            Value extra = Value::object();
            extra.set("pack", Value::string(slug));
            fail("not-found", "no pack " + slug, extra);
        }
        Value manifest = p->manifest;
        if (!p->hasManifest) {
            manifest = Value::object();
            manifest.set("schema", Value::number(kPackSchema));
            manifest.set("id", Value::string(p->id));
            manifest.set("title", Value::string(p->title));
        }
        // One object: the manifest as read, and what the library knows of the pack after its members.
        Value& pack = manifest;
        pack.set("slug", Value::string(p->slug));
        pack.set("source", Value::string(config.sources[(size_t)p->source].id));
        pack.set("sections", Value::strings(p->sections));
        int64_t patches = 0, entries = 0;
        {
            Stmt s(db, "SELECT sum(i.entry IS NULL), sum(i.entry IS NOT NULL) FROM items i JOIN packs k ON k.id = i.pack WHERE k.slug = ?");
            s.text(slug);
            if (s.row()) patches = s.i64(0), entries = s.i64(1);
        }
        pack.set("patches", Value::number((double)patches));
        pack.set("entries", Value::number((double)entries));
        pack.set("files", Value::number((double)p->files.size()));
        pack.set("writable", Value::boolean(p->writable));
        if (!p->writable) pack.set("reason", Value::string(p->reason));
        if (const std::string dir = dirOf(*p); !dir.empty()) pack.set("dir", Value::string(dir));
        ok.set("pack", pack);
        std::string file;
        std::vector<uint8_t> bytes;
        if (optBool(r, "cover", false) && coverOf(*p, file, bytes)) {
            Value cover = Value::object();
            cover.set("file", Value::string(file));
            cover.set("bytes", Value::binary(std::move(bytes)));
            ok.set("cover", cover);
        }
        ok.set("ready", Value::boolean(ready));
        return ok;
    }
    if (op == "group") {
        Value rows = Value::array();
        for (auto& row : cat.groupItems(needString(r, "pack"), needString(r, "group"))) rows.items.push_back(rowValue(row));
        checkCatalog();
        ok.set("rows", rows);
        ok.set("ready", Value::boolean(ready));
        return ok;
    }
    if (op == "copies") {
        // 7: the items that hold what the key's item holds, itself among them (catalog.md, 3.5).
        const Found f = findOne(needString(r, "key"));
        Stmt s(db, "SELECT id FROM items WHERE id = ? OR content = (SELECT content FROM items WHERE id = ?) ORDER BY id");
        s.number(f.id);
        s.number(f.id);
        std::vector<int64_t> ids;
        while (s.row()) ids.push_back(s.i64(0));
        Value rows = Value::array();
        for (auto& row : cat.rowsOf(ids)) rows.items.push_back(rowValue(row));
        checkCatalog();
        ok.set("rows", rows);
        ok.set("ready", Value::boolean(ready));
        return ok;
    }
    if (op == "entries") {
        const std::string key = needString(r, "key");
        const Found f = findOne(key);
        Value rows = Value::array();
        // The entries of the file the key names, so that a key two files share gives one file's.
        Stmt s(db, "SELECT e.id FROM items e WHERE e.parent = ? ORDER BY e.id");
        s.number(f.id);
        std::vector<int64_t> ids;
        while (s.row()) ids.push_back(s.i64(0));
        for (auto& row : cat.rowsOf(ids)) rows.items.push_back(rowValue(row));
        checkCatalog();
        ok.set("rows", rows);
        ok.set("ready", Value::boolean(ready));
        return ok;
    }
    // A version of a patch from its history (8.3), in place of the bytes its file holds now.
    auto versionOf = [&](const PackInfo& p, const std::string& path, double n, std::vector<uint8_t>& bytes) {
        Patch now;
        std::string err;
        if (!synp::read(bytes, now, err) || !isUid(now.text("uid"))) fail("not-found", "no history for " + path);
        if (readBytes(absolute(p.source, ".synp-history/" + now.text("uid") + "/" + json::numberText(n) + ".synp"), bytes)) return;
        Value extra = Value::object();
        extra.set("path", Value::string(path));
        fail("not-found", "no version " + json::numberText(n) + " of " + path, extra);
    };
    if (op == "get") {
        const Value* version = r.get("version");
        const bool withFile = optBool(r, "file", false), withLoads = optBool(r, "loads", false), withRiffs = optBool(r, "riffs", false);
        auto one = [&](const Found& f) {
            Value out = Value::object();
            const std::vector<CatalogRow> rows = cat.rowsOf({f.id});
            checkCatalog();
            const PackInfo* p = packOf(f.slug);
            if (rows.empty() || !p) fail("not-found", "no item " + f.slug + " " + f.path);
            out.set("row", rowValue(rows[0]));
            out.set("key", Value::string(rows[0].key));
            out.set("pack", Value::string(f.slug));
            out.set("path", Value::string(f.path));
            out.set("entry", f.entry < 0 ? Value() : Value::number(f.entry));
            if (const std::string file = fileOnDisk(*p, f.path); !file.empty()) out.set("file", Value::string(file));
            if (withRiffs) out.set("riffs", Value::array());   // a .synp's own, below; any other item has none (7)
            if (!withFile && !withLoads && extOf(f.path) != "synp" && extOf(f.path) != "fsvr") return out;
            std::vector<uint8_t> bytes;
            bool folder = false;
            if (!fileBytes(*p, f.path, bytes, folder)) {
                if (withFile || withLoads) fail("io", "cannot read " + f.slug + " " + f.path);
                return out;
            }
            if (version && version->type == Value::Number) versionOf(*p, f.path, version->n, bytes);
            Patch patch;
            std::string err;
            const bool isPatch = extOf(f.path) == "synp" || extOf(f.path) == "fsvr" ? synp::read(bytes, patch, err) : false;
            if (isPatch) out.set("meta", patch.meta);
            if (withRiffs && isPatch && f.entry < 0) out.set("riffs", riffAnswers(patch));
            if (withLoads) {
                Value list = Value::array();
                if (isPatch) {
                    for (auto& load : loads(patch, optBool(r, "system", false))) {
                        Value l = Value::object();
                        l.set("type", Value::string(load.type));
                        std::vector<std::string> files;
                        std::vector<uint8_t> all;
                        for (auto& pay : load.files) {
                            files.push_back(pay.file);
                            if (const zip::Entry* e = patch.entry(pay.file)) all.insert(all.end(), e->data.begin(), e->data.end());
                        }
                        l.set("files", Value::strings(files));
                        l.set("bytes", Value::binary(std::move(all)));
                        list.items.push_back(l);
                    }
                } else {
                    // A raw file is one load of its own bytes, or of the entry's an adapter gives.
                    Value l = Value::object();
                    l.set("type", Value::string(extOf(f.path)));
                    l.set("files", Value::strings({baseOf(f.path)}));
                    l.set("bytes", Value::binary(loadOf(baseOf(f.path), "", bytes, f.entry)));
                    list.items.push_back(l);
                }
                out.set("loads", list);
            }
            if (withFile) out.set("bytes", Value::binary(std::move(bytes)));
            return out;
        };
        if (const Value* keys = r.get("keys"); keys && keys->type != Value::Null) {
            Value items = Value::array();
            for (auto& key : needStrings(r, "keys")) {
                const std::vector<Found> all = find(key);
                if (all.empty()) {
                    Value e = Value::object();
                    e.set("key", Value::string(key));
                    Value err = Value::object();   // as an error answers (6.1)
                    err.set("code", Value::string("not-found"));
                    err.set("message", Value::string("no item has the key " + key));
                    e.set("error", err);
                    items.items.push_back(e);
                } else {
                    items.items.push_back(one(all.front()));
                }
            }
            ok.set("items", items);
            return ok;
        }
        if (const Value* item = r.get("item"); item && item->type == Value::Object) return one(findItem(*item));
        const std::string key = needString(r, "key");
        const std::vector<Found> all = find(key);
        if (all.empty()) {
            Value extra = Value::object();
            extra.set("key", Value::string(key));
            fail("not-found", "no item has the key " + key, extra);
        }
        return one(all.front());
    }
    if (op == "history") {
        const Found f = findOne(needString(r, "key"));
        const PackInfo* p = packOf(f.slug);
        std::vector<uint8_t> bytes;
        bool folder = false;
        Patch patch;
        std::string err;
        Value versions = Value::array();
        if (p && fileBytes(*p, f.path, bytes, folder) && synp::read(bytes, patch, err) && isUid(patch.text("uid"))) {
            const std::string uid = patch.text("uid");
            std::vector<int> ns = historyOf(p->source, uid);
            std::reverse(ns.begin(), ns.end());
            for (int n : ns) {
                std::vector<uint8_t> old;
                Patch was;
                Value v = Value::object();
                v.set("n", Value::number(n));
                if (readBytes(absolute(p->source, ".synp-history/" + uid + "/" + std::to_string(n) + ".synp"), old)) {
                    if (synp::read(old, was, err)) v.set("modified", textOrNull(was.text("modified")));
                    v.set("size", Value::number((double)old.size()));
                    v.set("content", Value::string(contentHash(old)));
                }
                versions.items.push_back(v);
            }
        }
        ok.set("versions", versions);
        return ok;
    }
    if (op == "diff") {
        auto version = [&](const char* side, Patch& out) {
            const Value* s = r.get(side);
            if (!s || s->type != Value::Object) fail("bad-request", std::string("needs ") + side + ", an object");
            const Found f = findOne(needString(*s, "key"));
            const PackInfo* p = packOf(f.slug);
            std::vector<uint8_t> bytes;
            bool folder = false;
            std::string err;
            if (!p || !fileBytes(*p, f.path, bytes, folder)) fail("io", "cannot read " + f.slug + " " + f.path);
            if (const Value* v = s->get("version"); v && v->type == Value::Number) versionOf(*p, f.path, v->n, bytes);
            if (!synp::read(bytes, out, err)) {
                // A raw file compares as one entry of its bytes.
                out = Patch();
                out.entries.push_back({baseOf(f.path), bytes});
            }
        };
        Patch a, b;
        version("a", a);
        version("b", b);
        Value meta = Value::array();
        std::vector<std::string> names;
        for (auto& m : a.meta.members) names.push_back(m.first);
        for (auto& m : b.meta.members)
            if (!a.meta.get(m.first)) names.push_back(m.first);
        for (auto& name : names) {
            const Value* va = a.meta.get(name);
            const Value* vb = b.meta.get(name);
            const std::string ta = va ? json::stringify(*va, 0) : "", tb = vb ? json::stringify(*vb, 0) : "";
            if (ta == tb) continue;
            Value d = Value::object();
            d.set("member", Value::string(name));
            d.set("a", va ? *va : Value());
            d.set("b", vb ? *vb : Value());
            meta.items.push_back(d);
        }
        Value entries = Value::array();
        std::vector<std::string> enames;
        for (auto& e : a.entries) enames.push_back(e.name);
        for (auto& e : b.entries)
            if (!a.entry(e.name)) enames.push_back(e.name);
        for (auto& name : enames) {
            const zip::Entry* ea = a.entry(name);
            const zip::Entry* eb = b.entry(name);
            if (ea && eb && ea->data == eb->data) continue;
            Value d = Value::object();
            d.set("name", Value::string(name));
            d.set("a", ea ? entryValue(ea->data) : Value());
            d.set("b", eb ? entryValue(eb->data) : Value());
            entries.items.push_back(d);
        }
        ok.set("meta", meta);
        ok.set("entries", entries);
        // What an adapter reads of each payload's parameters, where one does.
        if (const Adapter* ad = adapterForSynth(b.text("synth"))) {
            Value params = Value::array();
            const std::vector<Payload> pa = payloads(a), pb = payloads(b);
            for (auto& pay : pb) {
                const zip::Entry* eb = b.entry(pay.file);
                const zip::Entry* ea = a.entry(pay.file);
                if (!eb) continue;
                std::vector<Adapter::Param> before, after;
                if (!ad->params({pay.file, pay.type, pay.holds, eb->data}, after)) continue;
                if (ea) ad->params({pay.file, pay.type, pay.holds, ea->data}, before);
                std::map<std::string, const Adapter::Param*> was;
                for (auto& x : before) was[x.path] = &x;
                for (auto& x : after) {
                    auto it = was.find(x.path);
                    if (it != was.end() && it->second->value == x.value) continue;
                    Value d = Value::object();
                    d.set("path", Value::string(x.path));
                    d.set("label", Value::string(x.label));
                    d.set("a", it == was.end() ? Value() : Value::number(it->second->value));
                    d.set("b", Value::number(x.value));
                    d.set("display", Value::string(x.display));
                    params.items.push_back(d);
                }
            }
            ok.set("params", params);
        }
        return ok;
    }
    if (op == "journal") {
        readJournal(true);
        const int64_t limit = std::max<int64_t>(0, optNumber(r, "limit", 50));
        Value entries = Value::array();
        for (size_t k = journal.size(); k-- > 0 && (int64_t)entries.items.size() < limit;) {
            const Value& e = journal[k];
            Value v = Value::object();
            const int64_t id = (int64_t)(e.get("id") ? e.get("id")->n : 0);
            v.set("id", Value::number((double)id));
            v.set("at", e.get("at") ? *e.get("at") : Value());
            const Value* req = e.get("request");
            v.set("op", Value::string(req && req->get("op") ? req->get("op")->str() : ""));
            v.set("summary", Value::string(summaryOf(e)));
            v.set("undone", Value::boolean(undone(id)));
            if (const Value* u = e.get("undoes"); u && u->type == Value::Number) v.set("undoes", *u);
            entries.items.push_back(v);
        }
        ok.set("entries", entries);
        return ok;
    }
    handled = false;
    return ok;
}

} // namespace synp
