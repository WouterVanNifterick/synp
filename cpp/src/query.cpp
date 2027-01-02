// SPDX-License-Identifier: MIT
// synp/query.cpp - the catalog's questions (spec/catalog.md, section 3), as the TypeScript library asks them.
#include "synp/query.h"
#include "synp/catalog.h"
#include "synp/json.h"
#include "synp/synp.h"
#include "unicode_tables.h"
#include <sqlite3.h>
#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace synp {

namespace {

// ---- text as JavaScript sees it ----------------------------------------------------------------------------

constexpr uint32_t kBad = 0xFFFFFFFFu;   // a byte that starts no UTF-8 sequence

// The code point at at, and how many bytes it takes; a surrogate written as three bytes (as json.h keeps a lone
// one) is that surrogate; a byte that starts nothing valid is kBad, one byte long.
uint32_t decode(const std::string& s, size_t at, size_t& length) {
    const auto b = [&](size_t k) { return (uint8_t)s[at + k]; };
    const uint8_t c = b(0);
    length = 1;
    if (c < 0x80) return c;
    size_t n = c >= 0xF0 && c <= 0xF4 ? 4 : c >= 0xE0 ? 3 : c >= 0xC2 && c < 0xE0 ? 2 : 0;
    if (!n || at + n > s.size()) return kBad;
    uint32_t cp = c & (n == 2 ? 0x1F : n == 3 ? 0x0F : 0x07);
    for (size_t k = 1; k < n; ++k) {
        if ((b(k) & 0xC0) != 0x80) return kBad;
        cp = cp << 6 | (b(k) & 0x3F);
    }
    if ((n == 3 && cp < 0x800) || (n == 4 && (cp < 0x10000 || cp > 0x10FFFF))) return kBad;
    length = n;
    return cp;
}

void encode(uint32_t cp, std::string& out) {
    if (cp < 0x80) out += (char)cp;
    else if (cp < 0x800) {
        out += (char)(0xC0 | cp >> 6);
        out += (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += (char)(0xE0 | cp >> 12);
        out += (char)(0x80 | (cp >> 6 & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    } else {
        out += (char)(0xF0 | cp >> 18);
        out += (char)(0x80 | (cp >> 12 & 0x3F));
        out += (char)(0x80 | (cp >> 6 & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    }
}

template <size_t N>
bool in(const unicode::Range (&table)[N], uint32_t cp) {
    const unicode::Range* r = std::upper_bound(table, table + N, cp, [](uint32_t c, const unicode::Range& x) { return c < x.first; });
    return r != table && cp <= (r - 1)->last;
}

bool isSpace(uint32_t cp) { return cp != kBad && in(unicode::kSpace, cp); }
bool isWordChar(uint32_t cp) { return cp != kBad && in(unicode::kWordChar, cp); }

// JavaScript's toLowerCase: each code point's own lower case, and a capital sigma that ends a word a small final one.
std::string lower(const std::string& s) {
    std::vector<std::pair<uint32_t, size_t>> cps;   // code point and where it starts
    for (size_t at = 0, n; at < s.size(); at += n) cps.push_back({decode(s, at, n), at});
    std::string out;
    out.reserve(s.size());
    const auto cased = [](uint32_t cp) { return cp != kBad && in(unicode::kCased, cp); };
    const auto ignorable = [](uint32_t cp) { return cp != kBad && in(unicode::kCaseIgnorable, cp); };
    for (size_t k = 0; k < cps.size(); ++k) {
        const uint32_t cp = cps[k].first;
        if (cp == kBad) {
            out += s[cps[k].second];
            continue;
        }
        if (cp == 0x3A3) {
            size_t before = k;
            while (before > 0 && ignorable(cps[before - 1].first)) --before;
            size_t after = k + 1;
            while (after < cps.size() && ignorable(cps[after].first)) ++after;
            const bool final = before > 0 && cased(cps[before - 1].first) && !(after < cps.size() && cased(cps[after].first));
            encode(final ? 0x3C2 : 0x3C3, out);
            continue;
        }
        const unicode::Lower* l = std::lower_bound(std::begin(unicode::kLower), std::end(unicode::kLower), cp,
                                                   [](const unicode::Lower& x, uint32_t c) { return x.from < c; });
        if (l != std::end(unicode::kLower) && l->from == cp) {
            encode(l->to, out);
            if (l->to2) encode(l->to2, out);
        } else {
            encode(cp, out);
        }
    }
    return out;
}

// The words of a token: its runs of letters and digits.
void wordsOf(const std::string& token, std::vector<std::string>& out) {
    std::string word;
    for (size_t at = 0, n; at < token.size(); at += n) {
        const uint32_t cp = decode(token, at, n);
        if (isWordChar(cp)) word.append(token, at, n);
        else if (!word.empty()) out.push_back(std::move(word)), word.clear();
    }
    if (!word.empty()) out.push_back(std::move(word));
}

std::vector<std::string> lowered(std::vector<std::string> words) {
    for (std::string& word : words) word = lower(word);
    return words;
}

// A tag as the query takes it: split at its first colon when that is not first, the key in lower case.
std::pair<std::string, std::string> splitTag(const std::string& text) {
    const size_t colon = text.find(':');
    if (colon != std::string::npos && colon > 0) return {lower(text.substr(0, colon)), text.substr(colon + 1)};
    return {"", text};
}

// ---- statements ------------------------------------------------------------------------------------------------

struct Param {
    bool isText = true;
    std::string text;
    int64_t number = 0;
    Param(std::string s) : text(std::move(s)) {}
    Param(const char* s) : text(s) {}
    Param(int64_t n) : isText(false), number(n) {}
};

// One statement's rows, each column read by its name.
class Rows {
public:
    Rows(sqlite3* db, const std::string& sql, const std::vector<Param>& params, std::string& error) : error_(error) {
        if (!db) {
            error_ = "no catalog is open";
            return;
        }
        if (sqlite3_prepare_v2(db, sql.c_str(), (int)sql.size(), &s_, nullptr) != SQLITE_OK) {
            error_ = sqlite3_errmsg(db);
            s_ = nullptr;
            return;
        }
        for (size_t k = 0; k < params.size(); ++k) {
            const Param& p = params[k];
            if (p.isText) sqlite3_bind_text(s_, (int)k + 1, p.text.data(), (int)p.text.size(), SQLITE_TRANSIENT);
            else sqlite3_bind_int64(s_, (int)k + 1, p.number);
        }
        for (int c = 0; c < sqlite3_column_count(s_); ++c) columns_[sqlite3_column_name(s_, c)] = c;
        db_ = db;
    }
    ~Rows() { sqlite3_finalize(s_); }
    Rows(const Rows&) = delete;
    Rows& operator=(const Rows&) = delete;

    bool next() {
        if (!s_) return false;
        const int rc = sqlite3_step(s_);
        if (rc == SQLITE_ROW) return true;
        if (rc != SQLITE_DONE) error_ = sqlite3_errmsg(db_);
        return false;
    }
    int column(const char* name) const {
        auto it = columns_.find(name);
        return it == columns_.end() ? -1 : it->second;
    }
    bool null(const char* name) const {
        const int c = column(name);
        return c < 0 || sqlite3_column_type(s_, c) == SQLITE_NULL;
    }
    std::string text(const char* name) const {
        const int c = column(name);
        if (c < 0 || sqlite3_column_type(s_, c) == SQLITE_NULL) return {};
        const unsigned char* t = sqlite3_column_text(s_, c);
        return std::string((const char*)t, (size_t)sqlite3_column_bytes(s_, c));
    }
    int64_t number(const char* name, int64_t none = -1) const {
        const int c = column(name);
        return c < 0 || sqlite3_column_type(s_, c) == SQLITE_NULL ? none : sqlite3_column_int64(s_, c);
    }
    std::string text(int c) const {
        const unsigned char* t = sqlite3_column_text(s_, c);
        return t ? std::string((const char*)t, (size_t)sqlite3_column_bytes(s_, c)) : std::string();
    }
    int64_t number(int c) const { return sqlite3_column_int64(s_, c); }
    bool nullAt(int c) const { return sqlite3_column_type(s_, c) == SQLITE_NULL; }

private:
    sqlite3* db_ = nullptr;
    sqlite3_stmt* s_ = nullptr;
    std::map<std::string, int> columns_;
    std::string& error_;
};

const std::string& statement(const char* name) { return catalogStatements().at(name); }

// The conditions of a query on items i (section 3.2): sets put before the statement as WITH, worked out once, and
// clauses all of which must hold.
struct Where {
    std::vector<std::string> sets;
    std::vector<Param> setParams;
    std::vector<std::string> clauses;
    std::vector<Param> params;

    std::string with() const {
        std::string out;
        for (size_t k = 0; k < sets.size(); ++k) out += (k ? ", " : "WITH ") + sets[k];
        return out.empty() ? out : out + " ";
    }
    std::string where() const {
        std::string out;
        for (size_t k = 0; k < clauses.size(); ++k) out += (k ? " AND " : "WHERE ") + clauses[k];
        return out;
    }
    std::vector<Param> all() const {
        std::vector<Param> out = setParams;
        out.insert(out.end(), params.begin(), params.end());
        return out;
    }
};

// A word of three characters or more (code points) is searched anywhere in the item's words, by the trigrams index; a
// shorter one as the start of a word (spec/catalog.md, 3.2).
bool inner(const std::string& word) {
    size_t n = 0;
    for (char c : word) n += ((unsigned char)c & 0xC0) != 0x80;
    return n >= 3;
}

// A word as FTS5 takes it: quoted, its quotes doubled, and a short one searched as the start of a word.
std::string ftsWord(const std::string& word) {
    std::string out = "\"";
    for (char c : word) out += c == '"' ? std::string("\"\"") : std::string(1, c);
    return out + (inner(word) ? "\"" : "\"*");
}

std::vector<std::string> linesOf(const std::string& value) {
    std::vector<std::string> out;
    if (value.empty()) return out;
    size_t at = 0;
    for (;;) {
        const size_t end = value.find('\n', at);
        out.push_back(value.substr(at, end == std::string::npos ? std::string::npos : end - at));
        if (end == std::string::npos) break;
        at = end + 1;
    }
    return out;
}

CatalogRow rowOf(const Rows& r) {
    CatalogRow row;
    row.id = r.number("id", 0);
    row.parent = r.text("parent_key");
    row.entry = r.number("entry");
    row.key = r.null("key") ? row.parent + "#" + (r.null("entry") ? std::string("null") : std::to_string(row.entry)) : r.text("key");
    row.pack = r.text("slug");
    row.packTitle = r.text("title");
    row.root = r.text("root");
    row.packPath = r.text("pack_path");
    row.file = r.text("file_path");
    row.section = r.text("section");
    row.name = r.text("name");
    row.kind = r.text("kind");
    row.synth = r.text("synth");
    row.category = linesOf(r.text("category"));
    row.categoryNative = r.text("category_native");
    row.creators = linesOf(r.text("creators"));
    row.group = r.text("grp");
    row.variant = r.text("variant");
    row.primary = r.number("is_primary", 0) == 1;
    row.program = r.number("program");
    row.flags = (int)r.number("flags", 0);
    row.preview = r.number("preview", 0) == 1;
    row.part = r.number("part");
    row.variants = r.number("variants", 1);
    row.content = r.text("content");
    row.copies = r.number("copies", 1);
    row.payload = linesOf(r.text("payload"));
    return row;
}

// What a row holds, for the fold of copies: its content, and whether it is a group's row (it has a head or variants).
struct Held {
    std::string content;
    bool grouped = false;
};

// Where each row goes when rows that hold the same are one (spec/catalog.md, 3.3), the rows in ascending order: a
// group's row stays, so its variants stay in reach, and takes the other rows of its content; of a content no group's
// row has, the first row stays.
std::vector<int64_t> copiesFold(const std::vector<int64_t>& rows, const std::unordered_map<int64_t, Held>& held) {
    std::vector<int64_t> into(rows);
    std::unordered_map<std::string, int64_t> keeper;   // a content, and the row that stays for it
    for (int64_t id : rows)
        if (auto h = held.find(id); h != held.end() && h->second.grouped) keeper.emplace(h->second.content, id);
    for (size_t k = 0; k < rows.size(); ++k) {
        const auto h = held.find(rows[k]);
        if (h == held.end() || h->second.grouped) continue;
        const auto [at, fresh] = keeper.emplace(h->second.content, rows[k]);
        if (!fresh) into[k] = at->second;
    }
    return into;
}

std::string idList(const std::vector<int64_t>& ids) {
    std::string out = "[";
    for (size_t k = 0; k < ids.size(); ++k) out += (k ? "," : "") + std::to_string(ids[k]);
    return out + "]";
}

} // namespace

ParsedText parseText(const std::string& text) {
    ParsedText out;
    size_t at = 0;
    while (at < text.size()) {
        size_t n;
        if (isSpace(decode(text, at, n))) {
            at += n;
            continue;
        }
        // A run between double quotes, else a run of what is not space (which may hold a quote).
        std::string raw;
        const size_t close = text[at] == '"' ? text.find('"', at + 1) : std::string::npos;
        if (close != std::string::npos) {
            raw = text.substr(at, close + 1 - at);
            at = close + 1;
        } else {
            const size_t from = at;
            while (at < text.size() && !isSpace(decode(text, at, n))) at += n;
            raw = text.substr(from, at - from);
        }
        const size_t first = raw[0] == '"' ? 1 : 0;
        size_t end = raw.size();
        if (end > first && raw[end - 1] == '"') --end;
        const std::string token = raw.substr(first, end - first);
        if (token.empty()) continue;
        if (raw[0] == '#' && token.size() > 1) {
            out.categories.push_back(token.substr(1));
            continue;
        }
        if (raw[0] == '@' && token.size() > 1) {
            out.synths.push_back(lower(token.substr(1)));
            continue;
        }
        const size_t colon = token.find(':');
        if (colon != std::string::npos && colon > 0 && colon < token.size() - 1) {
            const std::string key = lower(token.substr(0, colon)), value = token.substr(colon + 1);
            if (key == "kind") out.kinds.push_back(lower(value));
            else if (key == "synth") out.synths.push_back(lower(value));
            else if (key == "pack") out.packs.push_back(value);
            else if (key == "creator") out.creators.push_back(value);
            else if (key == "cat" || key == "category") out.categories.push_back(value);
            else if (key == "tag" || key == "mytag") {
                auto [k, v] = splitTag(value);
                out.tags.push_back({key == "tag" ? "creator" : "user", k, v});
            } else {
                out.tags.push_back({"any", key, value});
            }
            continue;
        }
        wordsOf(token, out.words);
    }
    return out;
}

Catalog::~Catalog() { close(); }

bool Catalog::open(const std::string& path, std::string& err) {
    close();
    if (sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        err = db_ ? sqlite3_errmsg(db_) : "cannot open " + path;
        sqlite3_close(db_);
        db_ = nullptr;
        return false;
    }
    owned_ = true;
    return true;
}

void Catalog::close() {
    if (owned_) sqlite3_close(db_);
    db_ = nullptr;
    owned_ = false;
}

std::vector<int64_t> Catalog::idsOfKeys(const std::vector<std::string>& keys) {
    error_.clear();
    if (keys.empty()) return {};
    std::unordered_map<std::string, int64_t> found;
    {
        Rows r(db_, "SELECT j.value AS key, (SELECT i.id FROM items i WHERE i.key = j.value LIMIT 1) AS id FROM json_each(?) j",
               {json::stringify(json::Value::strings(keys), 0)}, error_);
        while (r.next())
            if (!r.null("id")) found[r.text("key")] = r.number("id");
    }
    // The others that end in #<n>: the entry n of the patch keyed by what comes before, that keeps no key of its own.
    json::Value entries = json::Value::array();
    for (const std::string& key : keys) {
        if (found.count(key)) continue;
        const size_t hash = key.rfind('#');
        if (hash == std::string::npos || hash + 1 == key.size() || hash + 1 + 15 < key.size()) continue;
        if (!std::all_of(key.begin() + (std::ptrdiff_t)hash + 1, key.end(), [](char c) { return c >= '0' && c <= '9'; })) continue;
        entries.items.push_back(json::Value::array({json::Value::string(key), json::Value::string(key.substr(0, hash)),
                                                     json::Value::number((double)std::stoll(key.substr(hash + 1)))}));
    }
    if (!entries.items.empty()) {
        Rows r(db_,
               "SELECT json_extract(j.value, '$[0]') AS key, (SELECT c.id FROM items c WHERE c.parent = "
               "(SELECT p.id FROM items p WHERE p.key = json_extract(j.value, '$[1]') LIMIT 1) AND c.entry = json_extract(j.value, '$[2]') "
               "AND c.key IS NULL) AS id FROM json_each(?) j",
               {json::stringify(entries, 0)}, error_);
        while (r.next())
            if (!r.null("id")) found[r.text("key")] = r.number("id");
    }
    std::vector<int64_t> out;
    for (const std::string& key : keys)
        if (auto it = found.find(key); it != found.end()) out.push_back(it->second);
    return out;
}

namespace {

// A word in the tags of some keys, as the indexes find it in an item's words: anywhere, or a short one at a word's start.
const char kTagsHolding[] = " UNION SELECT item FROM tags WHERE key IN (SELECT value FROM json_each(?)) AND instr(lower(value), lower(?)) > 0";
const char kTagsStarting[] = " UNION SELECT item FROM tags WHERE key IN (SELECT value FROM json_each(?)) "
                             "AND ' ' || lower(value) GLOB '*[^0-9a-z]' || lower(?) || '*'";

// What each row is sorted by: a statement over the ids (its one parameter, or the second after a tag's key) that gives
// an id and a value.
const std::map<std::string, std::string> kSorts = {
    {"name", "SELECT id, name FROM items WHERE id IN (SELECT value FROM json_each(?))"},
    {"category", "SELECT id, category FROM items WHERE id IN (SELECT value FROM json_each(?))"},
    {"creator", "SELECT id, creators FROM items WHERE id IN (SELECT value FROM json_each(?))"},
    {"kind", "SELECT id, kind FROM items WHERE id IN (SELECT value FROM json_each(?))"},
    {"synth", "SELECT id, synth FROM items WHERE id IN (SELECT value FROM json_each(?))"},
    {"pack", "SELECT i.id, p.title FROM items i JOIN packs p ON p.id = i.pack WHERE i.id IN (SELECT value FROM json_each(?))"},
};
const char kTagSort[] = "SELECT item, value FROM tags WHERE key = ? AND item IN (SELECT value FROM json_each(?)) ORDER BY rowid";

Where whereOf(Catalog& catalog, const CatalogQuery& query, const Facet* without) {
    Where w;
    const auto add = [&](std::string clause, std::vector<Param> values) {
        w.clauses.push_back(std::move(clause));
        w.params.insert(w.params.end(), values.begin(), values.end());
    };
    const auto set = [&](const std::string& name, const std::string& value, bool grams, const std::string& more = "") {
        w.sets.push_back(name + " AS MATERIALIZED (" + statement(grams ? "grams_matching" : "words_matching") + more + ")");
        w.setParams.push_back(value);
    };
    json::Value tagWords = json::Value::array();
    for (const std::string& key : query.tagWords) tagWords.items.push_back(json::Value::string(lower(key)));
    const auto skip = [&](Facet f) { return without && *without == f; };
    ParsedText parsed = parseText(query.text);
    if (!query.entries) w.clauses.push_back("i.entry IS NULL");
    // A bank's programs are rows; a sound's parts are not, nor what else its patch holds with them (its sequence).
    else if (query.programs) w.clauses.push_back("(i.entry IS NULL OR i.parent NOT IN (" + statement("sounds_with_parts") + "))");
    if (!parsed.words.empty() && !query.entries && tagWords.items.empty()) {
        // The short words at once, as starts of words, and the others at once, anywhere: every word must match.
        std::string shortWords, longWords;
        for (const std::string& word : parsed.words) {
            std::string& to = inner(word) ? longWords : shortWords;
            to += (to.empty() ? "" : " ") + ftsWord(word);
        }
        if (!shortWords.empty()) {
            set("matched", shortWords, false);
            add("i.id IN matched", {});
        }
        if (!longWords.empty()) {
            set("inside", longWords, true);
            add("i.id IN inside", {});
        }
    } else {
        // An entry has its own name's words and its patch's: each word in either. With tagWords, those tags' values too.
        for (size_t k = 0; k < parsed.words.size(); ++k) {
            const std::string name = "word" + std::to_string(k), &word = parsed.words[k];
            if (tagWords.items.empty()) {
                set(name, ftsWord(word), inner(word));
            } else {
                set(name, ftsWord(word), inner(word), inner(word) ? kTagsHolding : kTagsStarting);
                w.setParams.push_back(json::stringify(tagWords, 0));
                w.setParams.push_back(word);
            }
            add(query.entries ? "(i.id IN " + name + " OR i.parent IN " + name + ")" : "i.id IN " + name, {});
        }
    }
    const auto with = [](std::vector<std::string> list, const std::string& chosen) {
        if (!chosen.empty()) list.push_back(chosen);
        return list;
    };
    if (!skip(Facet::Kind))
        for (const std::string& kind : with(parsed.kinds, query.kind)) add("i.kind = ?", {kind});
    if (!skip(Facet::Synth))
        for (const std::string& synth : with(parsed.synths, query.synth)) add("i.synth = ?", {synth});
    if (!skip(Facet::Category) && !skip(Facet::CategoryNative))   // a category is either (3.2)
        for (const std::string& category : with(parsed.categories, query.category))
            add("(i.category_native = ? COLLATE NOCASE OR (char(10) || lower(coalesce(i.category, '')) || char(10)) LIKE '%' || char(10) "
                "|| lower(?) || char(10) || '%')",
                {category, category});
    if (!skip(Facet::Pack))
        for (const std::string& pack : with(parsed.packs, query.pack)) add("i.pack = (SELECT id FROM packs WHERE slug = ?)", {pack});
    if (!query.root.empty()) add("i.pack IN (SELECT id FROM packs WHERE root = ?)", {query.root});
    if (!skip(Facet::Creator))
        for (const std::string& creator : parsed.creators) add("lower(coalesce(i.creators, '')) LIKE '%' || lower(?) || '%'", {creator});
    if (query.plays) {
        std::string any = "i.payload IS NULL";
        std::vector<Param> values;
        for (const std::string& play : *query.plays) {
            const size_t colon = play.find(':');
            any += " OR ";
            if (colon != std::string::npos) {
                any += "i.synth = ? AND ";
                values.push_back(play.substr(colon + 1));
            }
            any += "instr(char(10) || i.payload || char(10), char(10) || ? || char(10)) > 0";
            values.push_back(play.substr(0, colon));
        }
        add("(" + any + ")", values);
    }
    std::vector<std::vector<std::string>> tags = parsed.tags;
    for (const std::string& tag : query.tags) {
        auto [key, value] = splitTag(tag);
        tags.push_back({"any", key, value});
    }
    for (const auto& t : tags) {
        if (t[0] == "any") add("i.id IN (SELECT item FROM tags WHERE key = ? AND value = ? COLLATE NOCASE)", {t[1], t[2]});
        else add("i.id IN (SELECT item FROM tags WHERE key = ? AND value = ? COLLATE NOCASE AND source = ?)", {t[1], t[2], t[0]});
    }
    if (query.keys) add("i.id IN (SELECT value FROM json_each(?))", {idList(catalog.idsOfKeys(*query.keys))});
    if (query.ids) add("i.id IN (SELECT value FROM json_each(?))", {idList(*query.ids)});
    if (query.notIds && !query.notIds->empty()) add("i.id NOT IN (SELECT value FROM json_each(?))", {idList(*query.notIds)});
    return w;
}

} // namespace

std::vector<int64_t> Catalog::hitsOf(const CatalogQuery& query, bool fold) {
    error_.clear();
    const Where w = whereOf(*this, query, nullptr);
    std::vector<int64_t> own;
    std::vector<std::pair<int64_t, int64_t>> folded;   // an item that has a head, and its head
    std::unordered_map<int64_t, Held> held;            // what each matched item that has a content holds
    {
        Rows r(db_, w.with() + "SELECT i.id, i.head, i.content, i.variants FROM items i " + w.where(), w.all(), error_);
        while (r.next()) {
            if (fold && !r.nullAt(2)) held[r.number(0)] = {r.text(2), !r.nullAt(1) || !r.nullAt(3)};
            if (fold && !r.nullAt(1)) folded.push_back({r.number(0), r.number(1)});
            else own.push_back(r.number(0));
        }
    }
    std::sort(own.begin(), own.end());
    if (!fold) return own;
    const auto copies = [&](std::vector<int64_t> rows) {
        if (held.size() < 2) return rows;
        const std::vector<int64_t> into = copiesFold(rows, held);
        std::vector<int64_t> out;
        for (size_t k = 0; k < rows.size(); ++k)
            if (into[k] == rows[k]) out.push_back(rows[k]);
        return out;
    };
    if (folded.empty()) return copies(std::move(own));
    // A group whose head matched is shown by it, which is among own; else by the least of its items that matched.
    std::map<int64_t, int64_t> shown;
    for (auto [id, head] : folded) {
        if (std::binary_search(own.begin(), own.end(), head)) continue;
        auto it = shown.find(head);
        if (it == shown.end()) shown[head] = id;
        else if (id < it->second) it->second = id;
    }
    for (auto& s : shown) own.push_back(s.second);
    std::sort(own.begin(), own.end());
    return copies(std::move(own));
}

bool sortable(const std::string& by) {
    const std::string what = by.substr(by.rfind('-', 0) == 0 ? 1 : 0);
    return kSorts.count(what) || (what.rfind("tag:", 0) == 0 && what.size() > 4);
}

void Catalog::sortHits(std::vector<int64_t>& hits, const std::vector<std::string>& sort) {
    struct Row {
        int64_t id;
        std::vector<int> places;   // its value's place among the values of each thing sorted by, from 0; none last
    };
    std::vector<Row> rows;
    for (int64_t id : hits) rows.push_back({id, {}});
    const std::string ids = idList(hits);
    for (const std::string& by : sort) {
        if (!sortable(by)) continue;
        const bool down = by[0] == '-';
        const std::string what = by.substr(down ? 1 : 0);
        const bool tag = !kSorts.count(what);
        std::unordered_map<int64_t, std::string> values;
        {
            std::vector<Param> params;
            if (tag) params.push_back(lower(what.substr(4)));
            params.push_back(ids);
            Rows r(db_, tag ? kTagSort : kSorts.at(what), params, error_);
            while (r.next()) {
                const std::string value = r.text(1);
                if (const std::string first = value.substr(0, value.find('\n')); !first.empty()) values.emplace(r.number(0), sortKey(first, false));
            }
        }
        const auto before = [](const std::string& a, const std::string& b) { return json::compareUtf16(a, b) < 0; };
        std::map<std::string, int, decltype(before)> places(before);
        for (auto& v : values) places.emplace(v.second, 0);
        int n = 0;
        for (auto& p : places) p.second = n++;
        for (Row& row : rows) {
            const auto v = values.find(row.id);
            const int place = v == values.end() ? n : places.at(v->second);
            row.places.push_back(down && place < n ? n - 1 - place : place);
        }
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.places < b.places; });
    for (size_t k = 0; k < rows.size(); ++k) hits[k] = rows[k].id;
}

std::vector<int64_t> Catalog::resultsOf(const CatalogQuery& query, bool fold) {
    std::vector<int64_t> hits = hitsOf(query, fold);
    if (!query.sort.empty()) {
        sortHits(hits, query.sort);
        return hits;
    }
    const std::vector<std::string> asked = lowered(parseText(query.text).words);
    if (asked.empty() || hits.size() < 2) return hits;
    std::unordered_set<int64_t> named;
    {
        Rows r(db_, "SELECT id, name FROM items WHERE id IN (SELECT value FROM json_each(?))", {idList(hits)}, error_);
        while (r.next()) {
            std::vector<std::string> words;
            wordsOf(r.text(1), words);
            if (words.size() == asked.size() && lowered(std::move(words)) == asked) named.insert(r.number(0));
        }
    }
    std::stable_partition(hits.begin(), hits.end(), [&](int64_t id) { return named.count(id) > 0; });
    return hits;
}

std::vector<int64_t> Catalog::copiesInto(const std::vector<int64_t>& rows) {
    error_.clear();
    std::unordered_map<int64_t, Held> held;
    {
        Rows r(db_, "SELECT id, head, content, variants FROM items WHERE content IS NOT NULL AND id IN (SELECT value FROM json_each(?))",
               {idList(rows)}, error_);
        while (r.next()) held[r.number(0)] = {r.text(2), !r.nullAt(1) || !r.nullAt(3)};
    }
    return copiesFold(rows, held);
}

std::vector<CatalogRow> Catalog::rowsOf(const std::vector<int64_t>& ids) {
    error_.clear();
    if (ids.empty()) return {};
    std::unordered_map<int64_t, CatalogRow> rows;
    {
        Rows r(db_, statement("rows") + " WHERE i.id IN (SELECT value FROM json_each(?))", {idList(ids)}, error_);
        while (r.next()) {
            CatalogRow row = rowOf(r);
            rows.emplace(row.id, std::move(row));
        }
    }
    std::vector<CatalogRow> out;
    for (int64_t id : ids)
        if (auto it = rows.find(id); it != rows.end()) out.push_back(it->second);
    return out;
}

Page Catalog::search(const CatalogQuery& query, const PageOptions& page) {
    const std::vector<int64_t> hits = resultsOf(query, page.fold);
    const int64_t limit = std::max<int64_t>(0, std::min<int64_t>(page.limit, 10000));
    const int64_t offset = std::max<int64_t>(0, page.offset);
    Page out;
    out.total = (int64_t)hits.size();
    if (offset < out.total) {
        const auto from = hits.begin() + offset;
        out.rows = rowsOf(std::vector<int64_t>(from, from + std::min(limit, out.total - offset)));
    }
    return out;
}

std::vector<CatalogRow> Catalog::groupItems(const std::string& pack, const std::string& group) {
    error_.clear();
    std::vector<CatalogRow> out;
    Rows r(db_, statement("rows") + " WHERE i.pack = (SELECT id FROM packs WHERE slug = ?) AND i.grp = ? AND i.entry IS NULL ORDER BY i.id",
           {pack, group}, error_);
    while (r.next()) out.push_back(rowOf(r));
    return out;
}

std::vector<CatalogRow> Catalog::entriesOf(const std::string& key) {
    error_.clear();
    const std::vector<int64_t> id = idsOfKeys({key});
    if (id.empty()) return {};
    std::vector<CatalogRow> out;
    Rows r(db_, statement("rows") + " WHERE i.parent = ? ORDER BY i.id", {id[0]}, error_);
    while (r.next()) out.push_back(rowOf(r));
    return out;
}

std::vector<CatalogRow> Catalog::copiesOf(const std::string& key) {
    error_.clear();
    const std::vector<int64_t> id = idsOfKeys({key});
    if (id.empty()) return {};
    std::vector<CatalogRow> out;
    Rows r(db_, statement("rows") + " WHERE i.id = ? OR i.content = (SELECT content FROM items WHERE id = ?) ORDER BY i.id", {id[0], id[0]},
           error_);
    while (r.next()) out.push_back(rowOf(r));
    return out;
}

std::vector<FacetCount> Catalog::facetCounts(const CatalogQuery& query, Facet facet) {
    error_.clear();
    const Where w = whereOf(*this, query, &facet);
    if (facet == Facet::Creator || facet == Facet::Category) {
        // Each line of an item's once, as written; most first, then by value.
        const std::string column = facet == Facet::Creator ? "i.creators" : "i.category";
        std::map<std::string, int64_t> counts;
        Rows r(db_, w.with() + "SELECT " + column + " AS lines, count(*) AS n FROM items i " + w.where() + " GROUP BY " + column, w.all(), error_);
        while (r.next()) {
            const std::vector<std::string> lines = linesOf(r.text("lines"));
            for (const std::string& line : std::set<std::string>(lines.begin(), lines.end()))
                if (!line.empty()) counts[line] += r.number("n", 0);
        }
        std::vector<FacetCount> out;
        for (auto& [value, n] : counts) out.push_back({value, n});
        std::stable_sort(out.begin(), out.end(), [](const FacetCount& a, const FacetCount& b) { return a.count > b.count; });
        return out;
    }
    std::string counted;
    if (facet == Facet::Pack) {
        counted = "SELECT p.slug AS value, c.n FROM (SELECT i.pack, count(*) AS n FROM items i " + w.where() +
                  " GROUP BY i.pack) c JOIN packs p ON p.id = c.pack";
    } else {
        const std::string value =
            facet == Facet::Kind    ? "i.kind"
            : facet == Facet::Synth ? "i.synth"
                                    : "i.category_native";
        counted = "SELECT " + value + " AS value, count(*) AS n FROM items i " + w.where() + " GROUP BY value HAVING value IS NOT NULL";
    }
    std::vector<FacetCount> out;
    Rows r(db_, w.with() + counted + " ORDER BY n DESC, value", w.all(), error_);
    while (r.next()) out.push_back({r.text("value"), r.number("n", 0)});
    return out;
}

std::vector<TagCount> Catalog::tagCounts(const CatalogQuery& query, int limit) {
    error_.clear();
    const Where w = whereOf(*this, query, nullptr);
    std::vector<Param> params = w.all();
    params.push_back((int64_t)limit);
    std::vector<TagCount> out;
    Rows r(db_,
           w.with() + "SELECT t.source, t.key, t.value, count(DISTINCT t.item) AS n FROM tags t JOIN items i ON i.id = t.item " + w.where() +
               " GROUP BY t.source, t.key, t.value ORDER BY n DESC, t.key, t.value LIMIT ?",
           params, error_);
    while (r.next()) out.push_back({r.text("source"), r.text("key"), r.text("value"), r.number("n", 0)});
    return out;
}

std::vector<PackListing> Catalog::listPacks() {
    error_.clear();
    std::vector<PackListing> out;
    Rows r(db_, statement("list_packs"), {}, error_);
    while (r.next())
        out.push_back({r.number("id", 0), r.text("slug"), r.text("title"), r.text("root"), r.text("owner"), r.number("items", 0), r.text("image"),
                       r.text("path")});
    return out;
}

std::vector<std::pair<std::string, std::string>> Catalog::packStamps() {
    error_.clear();
    std::vector<std::pair<std::string, std::string>> out;
    Rows r(db_, statement("pack_stamps"), {}, error_);
    while (r.next()) out.push_back({r.text("slug"), r.text("stamp")});
    return out;
}

} // namespace synp
