// SPDX-License-Identifier: MIT
// synp/synp.cpp - the patch library's files, read and written as spec/format.md says.
#include "synp/synp.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>

namespace synp {

using json::Value;

const char* const kMetaOrder[] = {"format", "version", "uid", "name", "kind", "synth", "synths", "plugin", "category", "categoryNative",
                                  "creators", "description", "created", "modified", "tags", "flags", "group", "variant", "primary",
                                  "payload", "contents", "image", "imageCredit", "origin", "provenance", "licence", "links",
                                  "analysis", "knownFrom", "facts", "reference", "score", "steps", "riffs"};
const size_t kMetaOrderSize = sizeof kMetaOrder / sizeof *kMetaOrder;

const char* const kPackOrder[] = {"schema", "id", "uid", "title", "subtitle", "description", "vendor", "creators", "homepage", "image",
                                  "accent", "category", "tags", "version", "released", "flags", "owner", "licence", "commerce",
                                  "status", "origin", "include", "links", "make"};
const size_t kPackOrderSize = sizeof kPackOrder / sizeof *kPackOrder;

static std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

static std::string trim(const std::string& s) {
    const char* ws = " \t\r\n\v\f";
    const size_t a = s.find_first_not_of(ws);
    if (a == std::string::npos) return "";
    return s.substr(a, s.find_last_not_of(ws) - a + 1);
}

// ---- the patch ----------------------------------------------------------------------------------------------

std::string Patch::text(const char* member) const {
    const Value* v = meta.get(member);
    return v ? v->str() : "";
}

std::vector<std::string> Patch::list(const char* member) const {
    const Value* v = meta.get(member);
    return v ? v->stringList() : std::vector<std::string>{};
}

int Patch::version() const {
    const Value* v = meta.get("version");
    return v && v->type == Value::Number ? (int)v->n : 0;
}

const zip::Entry* Patch::entry(const std::string& name) const {
    for (auto& e : entries)
        if (e.name == name) return &e;
    return nullptr;
}

void Patch::put(const std::string& name, std::vector<uint8_t> data) {
    for (auto& e : entries)
        if (e.name == name) { e.data = std::move(data); return; }
    entries.push_back({name, std::move(data)});
}

// A list of text from a member: an array's strings, a word as a list of one; false for anything else.
static bool stringsOf(const Value& v, Value& out) {
    if (v.type == Value::Array) {
        out = Value::array();
        for (auto& item : v.items)
            if (item.type == Value::String) out.items.push_back(item);
        return true;
    }
    if (v.type == Value::String && !v.s.empty()) {
        out = Value::strings({v.s});
        return true;
    }
    return false;
}

bool parseMeta(const std::vector<uint8_t>& bytes, Value& meta, std::vector<std::string>& problems, std::string& err) {
    Value raw;
    std::string why;
    if (!json::parse(bytes, raw, &why)) { err = "meta.json is not JSON: " + why; return false; }
    if (raw.type != Value::Object) { err = "meta.json is not a JSON object"; return false; }
    meta = raw;
    problems.clear();
    const Value* format = meta.get("format");
    if (!format || format->type != Value::String || format->s != kFormat) {
        err = "meta.json is not a synp patch's (format " + (format ? json::stringify(*format, 0) : std::string("none")) + ")";
        return false;
    }
    if (const Value* version = meta.get("version"); !version || version->type != Value::Number) meta.set("version", Value::number(0));
    else if (version->n > kVersion) problems.push_back("meta.json version " + json::numberText(version->n) + ", newer than this reader's " + std::to_string(kVersion));

    for (const char* old : {"author", "creator"}) {
        const Value* v = meta.get(old);
        if (!v) continue;
        if (!meta.get("creators")) {
            Value list;
            if (!stringsOf(*v, list)) list = Value::array();
            meta.set("creators", std::move(list));
        }
        meta.erase(old);
    }
    if (const Value* c = meta.get("category"); c && c->type == Value::String) {
        const std::string word = c->s;
        if (!word.empty() && !meta.get("categoryNative")) meta.set("categoryNative", Value::string(word));
        meta.erase("category");
    }

    if (const Value* name = meta.get("name"); !name || name->type != Value::String) {
        if (name) problems.push_back("name is not text");
        meta.set("name", Value::string(""));
    }
    for (const char* key : {"category", "creators", "tags", "flags", "synths"}) {
        const Value* v = meta.get(key);
        if (!v || v->isStrings()) continue;
        problems.push_back(std::string(key) + " is not a list of text");
        Value kept;
        if (stringsOf(*v, kept)) meta.set(key, std::move(kept));
        else meta.erase(key);
    }
    for (const char* key : {"uid", "kind", "synth", "plugin", "categoryNative", "description", "created", "modified", "group", "variant", "image", "licence"}) {
        const Value* v = meta.get(key);
        if (v && v->type != Value::String) {
            problems.push_back(std::string(key) + " is not text");
            meta.erase(key);
        }
    }
    if (const Value* v = meta.get("primary"); v && v->type != Value::Bool) {
        problems.push_back("primary is not true or false");
        meta.erase("primary");
    }
    if (const Value* v = meta.get("payload")) {
        const std::vector<Value> list = v->type == Value::Array ? v->items : std::vector<Value>{};
        Value kept = Value::array();
        for (auto& p : list) {
            const Value *file = p.get("file"), *type = p.get("type");
            if (p.type == Value::Object && file && file->type == Value::String && type && type->type == Value::String) kept.items.push_back(p);
        }
        if (kept.items.size() != list.size() || v->type != Value::Array) problems.push_back("payload has entries without a file and a type");
        meta.set("payload", std::move(kept));
    }
    if (const Value* v = meta.get("riffs")) {   // a riff named by an id alone, an older form, cannot be played (format.md 4.1)
        const std::vector<Value> list = v->type == Value::Array ? v->items : std::vector<Value>{};
        Value kept = Value::array();
        for (auto& r : list) {
            const Value* file = r.get("file");
            if (r.type == Value::Object && file && file->type == Value::String) kept.items.push_back(r);
        }
        if (kept.items.size() != list.size() || v->type != Value::Array) problems.push_back("riffs has entries without a file");
        meta.set("riffs", std::move(kept));
    }
    if (const Value* v = meta.get("analysis"); v && v->type != Value::Object) {
        problems.push_back("analysis is not an object");
        meta.erase("analysis");
    }
    return true;
}

std::vector<std::string> generatedTags(const Value& meta) {
    std::vector<std::string> out;
    const Value* analysis = meta.get("analysis");
    const Value* tags = analysis && analysis->type == Value::Object ? analysis->get("tags") : nullptr;
    if (tags && tags->type == Value::Array)
        for (auto& t : tags->items)
            if (t.type == Value::String) out.push_back(t.s);
    return out;
}

std::string metaJson(const Value& meta) {
    Value out = Value::object();
    out.set("format", Value::string(kFormat));
    out.set("version", Value::number(kVersion));
    for (size_t k = 2; k < kMetaOrderSize; ++k)
        if (const Value* v = meta.get(kMetaOrder[k])) out.set(kMetaOrder[k], *v);
    for (auto& m : meta.members)
        if (!out.get(m.first)) out.set(m.first, m.second);
    return json::stringify(out, 2) + "\n";
}

// ---- an .fsvr's version 1: <fsvr version="1" type="..."><name/><category/><sysex encoding="base64"/></fsvr> -------

static bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; }
static bool isWord(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

// Where "<tag" opens an element of that name (not a longer one) at or after from; npos when it does not.
static size_t opening(const std::string& s, const std::string& tag, size_t from) {
    for (size_t at = s.find("<" + tag, from); at != std::string::npos; at = s.find("<" + tag, at + 1)) {
        const size_t after = at + 1 + tag.size();
        if (after >= s.size() || !isWord(s[after])) return at;
    }
    return std::string::npos;
}

// An attribute's value in an opening tag that starts at `at`: name="value", the name not part of a longer word.
static bool attribute(const std::string& s, size_t at, const std::string& name, std::string& value) {
    const size_t end = s.find('>', at);
    const std::string head = s.substr(at, end == std::string::npos ? std::string::npos : end - at);
    for (size_t k = head.find(name); k != std::string::npos; k = head.find(name, k + 1)) {
        if (k > 0 && isWord(head[k - 1])) continue;
        size_t i = k + name.size();
        while (i < head.size() && isSpace(head[i])) ++i;
        if (i >= head.size() || head[i] != '=') continue;
        ++i;
        while (i < head.size() && isSpace(head[i])) ++i;
        if (i >= head.size() || head[i] != '"') continue;
        const size_t close = head.find('"', i + 1);
        if (close == std::string::npos) continue;
        value = head.substr(i + 1, close - i - 1);
        return true;
    }
    return false;
}

bool isFsvrXml(const std::vector<uint8_t>& bytes) {
    std::string head = json::decodeUtf8(bytes.data(), std::min<size_t>(bytes.size(), 256));
    if (head.compare(0, 3, "\xEF\xBB\xBF") == 0) head.erase(0, 3);
    size_t i = 0;
    while (i < head.size() && isSpace(head[i])) ++i;
    if (head.compare(i, 5, "<?xml") == 0) {
        const size_t end = head.find('>', i);
        if (end == std::string::npos) return false;
        i = end + 1;
        while (i < head.size() && isSpace(head[i])) ++i;
    }
    if (opening(head, "fsvr", i) != i) return false;
    std::string version;
    return attribute(head, i, "version", version) && version == "1";
}

static std::string unescapeXml(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        const size_t semi = s[i] == '&' ? s.find(';', i) : std::string::npos;
        if (semi == std::string::npos || semi - i > 10) { o += s[i]; continue; }
        const std::string e = lower(s.substr(i + 1, semi - i - 1));
        uint32_t c = 0;
        if (e == "amp") c = '&';
        else if (e == "lt") c = '<';
        else if (e == "gt") c = '>';
        else if (e == "quot") c = '"';
        else if (e == "apos") c = '\'';
        else if (e.size() > 2 && e[0] == '#' && e[1] == 'x') c = (uint32_t)std::strtoul(e.c_str() + 2, nullptr, 16);
        else if (e.size() > 1 && e[0] == '#') c = (uint32_t)std::strtoul(e.c_str() + 1, nullptr, 10);
        if (!c) { o += s[i]; continue; }
        if (c < 0x80) o += (char)c;
        else if (c < 0x800) { o += (char)(0xC0 | c >> 6); o += (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { o += (char)(0xE0 | c >> 12); o += (char)(0x80 | (c >> 6 & 63)); o += (char)(0x80 | (c & 63)); }
        else { o += (char)(0xF0 | c >> 18); o += (char)(0x80 | (c >> 12 & 63)); o += (char)(0x80 | (c >> 6 & 63)); o += (char)(0x80 | (c & 63)); }
        i = semi;
    }
    return o;
}

// The text of the first element of that name, trimmed, its entities read; false when there is none.
static bool element(const std::string& s, const std::string& tag, std::string& out) {
    const size_t at = opening(s, tag, 0);
    if (at == std::string::npos) return false;
    const size_t open = s.find('>', at), close = open == std::string::npos ? open : s.find("</" + tag + ">", open);
    if (close == std::string::npos) return false;
    out = unescapeXml(trim(s.substr(open + 1, close - open - 1)));
    return true;
}

static void unbase64(const std::string& s, std::vector<uint8_t>& out) {
    static const char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    uint32_t v = 0;
    int bits = 0;
    for (char c : s) {
        const char* at = c ? std::strchr(kAlphabet, c) : nullptr;
        if (!at) continue;   // line breaks, padding
        v = v << 6 | (uint32_t)(at - kAlphabet);
        if ((bits += 6) >= 8) out.push_back((uint8_t)(v >> (bits -= 8)));
    }
}

static bool readXml(const std::vector<uint8_t>& bytes, Patch& out, std::string& err) {
    const std::string text = json::decodeUtf8(bytes.data(), bytes.size());
    const size_t sysexAt = opening(text, "sysex", 0);
    const size_t open = sysexAt == std::string::npos ? sysexAt : text.find('>', sysexAt);
    const size_t close = open == std::string::npos ? open : text.find("</sysex>", open);
    if (close == std::string::npos) { err = "an .fsvr with no sysex element"; return false; }
    out = Patch{};
    std::string name, type, category;
    element(text, "name", name);
    out.meta.set("format", Value::string(kFormat));
    out.meta.set("version", Value::number(0));
    out.meta.set("name", Value::string(name));
    if (const size_t root = opening(text, "fsvr", 0); root != std::string::npos && attribute(text, root, "type", type) && !type.empty())
        out.meta.set("kind", Value::string(type));
    if (element(text, "category", category) && !category.empty()) out.meta.set("categoryNative", Value::string(category));
    std::vector<uint8_t> syx;
    unbase64(text.substr(open + 1, close - open - 1), syx);
    out.entries.push_back({kSysex, std::move(syx)});
    return true;
}

// ---- the zip ------------------------------------------------------------------------------------------------

bool fromEntries(std::vector<zip::Entry> entries, Patch& out, std::string& err) {
    if (entries.size() > kMostFiles) { err = "more than 4,096 files"; return false; }
    size_t bytes = 0;
    for (auto& e : entries)
        if ((bytes += e.data.size()) > kMostBytes) { err = "more than 64 MB unpacked"; return false; }
    Patch p;
    std::vector<uint8_t> metaBytes;
    bool hasMeta = false;
    for (auto& e : entries) {
        if (e.name == kMeta) { metaBytes = std::move(e.data); hasMeta = true; }
        else p.put(e.name, std::move(e.data));
    }
    if (!hasMeta && !p.entry(kSysex)) { err = std::string("neither ") + kMeta + " nor " + kSysex + ": not a patch file"; return false; }
    if (!hasMeta) {
        p.meta.set("format", Value::string(kFormat));
        p.meta.set("version", Value::number(0));
        p.meta.set("name", Value::string(""));
    } else if (!parseMeta(metaBytes, p.meta, p.problems, err)) {
        return false;
    }
    out = std::move(p);
    return true;
}

bool read(const std::vector<uint8_t>& bytes, Patch& out, std::string& err) {
    if (zip::is(bytes)) {
        std::vector<zip::Entry> entries;
        if (!zip::read(bytes, entries)) { err = "a damaged zip archive, or one past 64 MB"; return false; }
        return fromEntries(std::move(entries), out, err);
    }
    if (isFsvrXml(bytes)) return readXml(bytes, out, err);
    err = "not a zip archive and not an .fsvr";
    return false;
}

bool looksLike(const std::vector<uint8_t>& bytes) {
    if (zip::is(bytes)) {
        std::vector<zip::Entry> entries;
        if (!zip::read(bytes, entries)) return false;
        return std::any_of(entries.begin(), entries.end(), [](const zip::Entry& e) { return e.name == kMeta || e.name == kSysex; });
    }
    return isFsvrXml(bytes);
}

std::vector<zip::Entry> entriesOf(const Patch& p) {
    const std::string m = metaJson(p.meta);
    std::vector<zip::Entry> all{{kMeta, std::vector<uint8_t>(m.begin(), m.end())}};
    for (auto& e : p.entries)
        if (e.name != kMeta) all.push_back(e);
    std::sort(all.begin(), all.end(), [](const zip::Entry& a, const zip::Entry& b) { return json::compareUtf16(a.name, b.name) < 0; });
    return all;
}

// Media, which deflate does not make smaller: stored.
static bool media(const std::string& name) {
    const size_t dot = name.rfind('.');
    if (dot == std::string::npos || name.find('/', dot) != std::string::npos) return false;
    const std::string ext = lower(name.substr(dot));
    return ext == ".ogg" || ext == ".jpg" || ext == ".jpeg" || ext == ".png" || ext == ".webp";
}

// The entries as written, each dated at, else now.
static std::vector<zip::Entry> datedEntriesOf(const Patch& p, const std::string& at) {
    std::vector<zip::Entry> entries = entriesOf(p);
    const std::string when = at.empty() ? zip::now() : at;
    for (auto& e : entries) e.modified = when;
    return entries;
}

std::vector<uint8_t> write(const Patch& p, const std::string& at) {
    const std::vector<zip::Entry> entries = datedEntriesOf(p, at);
    std::vector<bool> deflate;
    for (auto& e : entries) deflate.push_back(!media(e.name));
    return zip::write(entries, deflate);
}

std::vector<uint8_t> writeStored(const Patch& p, const std::string& at) { return zip::write(datedEntriesOf(p, at)); }

std::string content(const std::vector<zip::Entry>& entries) {
    std::vector<const zip::Entry*> sorted;
    for (auto& e : entries) sorted.push_back(&e);
    std::sort(sorted.begin(), sorted.end(), [](const zip::Entry* a, const zip::Entry* b) { return json::compareUtf16(a->name, b->name) < 0; });
    std::string lines;
    for (const zip::Entry* e : sorted) lines += sha256(e->data.data(), e->data.size()) + " " + e->name + "\n";
    return sha256((const uint8_t*)lines.data(), lines.size());
}

std::string contentOf(const Patch& p) { return content(entriesOf(p)); }

bool fileContent(const std::vector<uint8_t>& file, std::string& out) {
    std::vector<zip::Entry> entries;
    if (!zip::is(file) || !zip::read(file, entries)) return false;
    out = content(entries);
    return true;
}

bool holds(const std::vector<uint8_t>& file, const Patch& p) {
    std::string was;
    return fileContent(file, was) && was == contentOf(p);
}

bool isPatchFolder(const std::string& folder, const std::vector<std::string>& names) {
    if (folder.size() < 5 || lower(folder.substr(folder.size() - 5)) != ".synp") return false;
    return std::any_of(names.begin(), names.end(), [](const std::string& n) { return n == kMeta || n == kSysex; });
}

bool isSplitSysex(const std::string& name) {
    if (name.size() <= 9 || lower(name.substr(0, 5)) != "data/" || name.find('/', 5) != std::string::npos) return false;
    return lower(name.substr(name.size() - 4)) == ".syx";
}

static bool isSystem(const Payload& p) {
    return p.holds.empty() ? p.file == "data/system.syx" : std::all_of(p.holds.begin(), p.holds.end(), [](const std::string& h) { return h == "system"; });
}

std::vector<Load> loads(const Patch& p, bool system) {
    const bool whole = p.entry(kSysex) != nullptr;   // patch.syx: the split files beside it are not read
    auto present = [&](const std::string& file) { return p.entry(file) && !(whole && isSplitSysex(file)); };
    std::vector<Payload> listed;
    if (const Value* list = p.meta.get("payload"); list && list->type == Value::Array)
        for (auto& item : list->items) {
            const Value *file = item.get("file"), *type = item.get("type");
            if (!file || file->type != Value::String || !type || type->type != Value::String || !present(file->s)) continue;
            const Value* held = item.get("holds");
            listed.push_back({file->s, type->s, held ? held->stringList() : std::vector<std::string>{}});
        }
    if (listed.empty()) {
        if (p.entry(kFs1x)) listed.push_back({kFs1x, "fs1x", {}});
        if (whole) {
            listed.push_back({kSysex, "sysex", {}});
        } else {
            std::vector<std::string> data;
            for (auto& e : p.entries)
                if (isSplitSysex(e.name)) data.push_back(e.name);
            std::sort(data.begin(), data.end(), [](const std::string& a, const std::string& b) { return json::compareUtf16(a, b) < 0; });
            for (auto& file : data) listed.push_back({file, "sysex", {}});
        }
    }
    std::vector<Load> out;
    for (auto& one : listed) {
        if (!system && isSystem(one)) continue;
        auto load = std::find_if(out.begin(), out.end(), [&](const Load& l) { return l.type == one.type; });
        if (load == out.end()) out.push_back({one.type, {one}});
        else load->files.push_back(one);
    }
    return out;
}

std::vector<Payload> payloads(const Patch& p) {
    std::vector<Payload> out;
    for (auto& load : loads(p, true)) out.insert(out.end(), load.files.begin(), load.files.end());
    return out;
}

std::vector<uint8_t> sysex(const Patch& p) {
    std::vector<uint8_t> out;
    for (auto& load : loads(p)) {
        if (load.type != "sysex") continue;
        for (auto& payload : load.files)
            if (const zip::Entry* e = p.entry(payload.file)) out.insert(out.end(), e->data.begin(), e->data.end());
        break;
    }
    return out;
}

// ---- banks and program numbers --------------------------------------------------------------------------------

// The number of 1 to 3 digits a name starts with, a space or its end after them; 0 for none.
static int leadingNumber(const std::string& name, size_t& digits) {
    digits = std::min(name.find(' '), name.size());
    return digits <= 3 && name.find_first_not_of("0123456789") >= digits ? std::atoi(name.c_str()) : 0;
}

int bankNumber(const std::string& name) {
    if (name == "Internal") return 0;
    size_t digits;
    const int n = leadingNumber(name, digits);
    return n >= 1 && n <= 127 ? n : -1;
}

int programNumber(const std::string& path) {
    std::string name = path.substr(path.rfind('/') + 1);
    if (name.size() >= 5 && lower(name.substr(name.size() - 5)) == ".synp") name.resize(name.size() - 5);
    size_t digits;
    const int n = leadingNumber(name, digits);
    return n >= 1 && digits == 3 ? n : -1;
}

std::vector<int> programNumbers(const std::vector<std::pair<std::string, std::string>>& patches) {
    std::vector<int> out;
    for (auto& p : patches) out.push_back(programNumber(p.first));
    if (std::any_of(out.begin(), out.end(), [](int n) { return n > 0; })) return out;
    std::map<std::string, int> counts;
    for (size_t k = 0; k < out.size(); ++k) out[k] = ++counts[patches[k].second];
    return out;
}

std::string orderKey(const std::string& text) {
    const std::string stem = lower(text);
    std::string out;
    for (size_t at = 0; at < stem.size();) {
        const size_t end = std::min(stem.find_first_not_of("0123456789", at), stem.size());
        if (end > at && end - at < 20) out.append(20 - (end - at), '0');
        out.append(stem, at, std::max(end, at + 1) - at);
        at = std::max(end, at + 1);
    }
    return out;
}

// What a file's name sorts by: without its extension.
static std::string sortKey(const std::string& name) {
    const size_t dot = name.rfind('.');
    return orderKey(dot == 0 ? name : name.substr(0, dot));
}

int compareNames(const std::string& a, const std::string& b) {
    const int keys = json::compareUtf16(sortKey(a), sortKey(b));
    return keys ? keys : json::compareUtf16(a, b);
}

// ---- tags -----------------------------------------------------------------------------------------------------

Tag parseTag(const std::string& tag) {
    const size_t at = tag.find(':');
    if (at == std::string::npos || at == 0) return {"", trim(tag)};
    return {lower(trim(tag.substr(0, at))), trim(tag.substr(at + 1))};
}

std::string tagOf(const std::string& key, const std::string& value) { return key.empty() ? value : lower(key) + ":" + value; }

// ---- keys -----------------------------------------------------------------------------------------------------

static const char kCrockford[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

std::string newUid(uint64_t ms, const uint8_t random[10]) {
    std::string time(10, '0');
    for (int i = 9; i >= 0; --i) {
        time[(size_t)i] = kCrockford[ms % 32];
        ms /= 32;
    }
    std::string out;
    uint32_t value = 0;
    int bits = 0;
    for (int i = 0; i < 10; ++i) {
        value = value << 8 | random[i];
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            out += kCrockford[(value >> bits) & 31];
        }
        value &= (1u << bits) - 1;
    }
    return time + out;
}

std::string newUid() {
    static std::random_device device;
    uint8_t random[10];
    for (auto& b : random) b = (uint8_t)device();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    return newUid((uint64_t)std::max<long long>(0, ms), random);
}

bool isUid(const std::string& s) {
    return s.size() == 26 && std::all_of(s.begin(), s.end(), [](char c) { return c && std::strchr(kCrockford, c); });
}

std::string sha256(const uint8_t* p, size_t n) {
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
        0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
        0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
        0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
        0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
        0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    auto rotr = [](uint32_t x, int r) { return x >> r | x << (32 - r); };
    std::vector<uint8_t> m(p, p + n);
    m.push_back(0x80);
    while (m.size() % 64 != 56) m.push_back(0);
    const uint64_t bits = (uint64_t)n * 8;
    for (int i = 7; i >= 0; --i) m.push_back((uint8_t)(bits >> (8 * i)));
    for (size_t at = 0; at < m.size(); at += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) w[i] = (uint32_t)m[at + 4 * i] << 24 | (uint32_t)m[at + 4 * i + 1] << 16 | (uint32_t)m[at + 4 * i + 2] << 8 | m[at + 4 * i + 3];
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    char out[65];
    for (int i = 0; i < 8; ++i) std::snprintf(out + 8 * i, 9, "%08x", h[i]);
    return std::string(out, 64);
}

std::string uidKey(const std::string& uid, int entry) { return "u:" + uid + (entry >= 0 ? "/" + std::to_string(entry) : ""); }
std::string hashKey(const std::vector<uint8_t>& bytes) { return "h:" + sha256(bytes.data(), bytes.size()).substr(0, 16); }

// ---- categories -----------------------------------------------------------------------------------------------

const char* const kFs1rCodes[23] = {"", "Pf", "Cp", "Or", "Gt", "Ba", "St", "En", "Br", "Rd", "Pi", "Ld",
                                    "Pd", "Fx", "Et", "Pc", "Se", "Dr", "Sc", "Vo", "Co", "Wv", "Sq"};
// The Data List's names, and the owner's manual's where they differ.
static const char* const kDataListNames[23] = {"--", "Piano", "Chromatic", "Organ", "Guitar", "Bass", "Strings", "Ensemble",
                                               "Brass", "Reed", "Pipe", "Synth Lead", "Synth Pad", "Synth FX", "Ethnic", "Percussive",
                                               "Sound FX", "Drums", "Synth Comp", "Vocal", "Combination", "Material Wave", "Sequence"};
static const char* const kManualNames[23] = {"No Assign", "Piano", "Chromatic Percussion", "Organ", "Guitar", "Bass", "Strings/Orchestral",
                                             "Ensemble", "Brass", "Reed", "Pipe", "Synth Lead", "Synth Pad", "Synth Sound Effects", "Ethnic",
                                             "Percussive", "Sound Effects", "Drums", "Synth Comping", "Vocal", "Combination", "Material Wave",
                                             "Sequence"};
// MIDI 2.0's suggested program categories (M2-107-UM, Appendix A) for each, as the patch library maps them.
static const char* const kMidiCategories[23] = {"", "Piano", "Percussion", "Organ", "Guitar", "Bass", "Strings", "Ensemble",
                                                "Brass", "Winds", "Winds", "SynLead", "SynPad", "MFX", "Other", "Drums",
                                                "SFX", "Drums", "SynComp", "Vocal", "Ensemble", "Other", "Other"};

int fs1rCategory(const std::string& text) {
    const std::string t = lower(trim(text));
    if (t.empty() || t == "none") return t.empty() ? -1 : 0;
    for (int k = 0; k < 23; ++k)
        if (t == lower(kFs1rCodes[k]) || t == lower(kDataListNames[k]) || t == lower(kManualNames[k])) return k;
    return -1;
}

const char* midiCategory(int fs1rByte) { return fs1rByte >= 0 && fs1rByte < 23 ? kMidiCategories[fs1rByte] : ""; }

// ---- packs ----------------------------------------------------------------------------------------------------

bool parsePack(const std::vector<uint8_t>& bytes, Value& pack, std::vector<std::string>& problems, std::string& err) {
    std::string why;
    if (!json::parse(bytes, pack, &why)) { err = "not JSON: " + why; return false; }
    if (pack.type != Value::Object) { err = "not a JSON object"; return false; }
    problems.clear();
    auto rename = [&](const char* from, const char* to) {
        const Value* v = pack.get(from);
        if (!v) return;
        const Value value = *v;
        pack.erase(from);
        if (!pack.get(to)) pack.set(to, value);
    };
    pack.erase("fsvr");   // an FSVR bank.json's: its name, author and origin
    rename("name", "title");
    if (const Value* author = pack.get("author")) {
        Value list;
        if (!stringsOf(*author, list)) list = Value::array();
        pack.erase("author");
        if (!pack.get("creators")) pack.set("creators", list);
    }
    rename("creator", "vendor");   // schema 1
    rename("cover", "image");
    for (const char* key : {"id", "uid", "title", "subtitle", "description", "vendor", "homepage", "image", "accent", "version", "released", "owner", "licence", "status"})
        if (const Value* v = pack.get(key); v && v->type != Value::String) {
            problems.push_back(std::string(key) + " is not text");
            pack.erase(key);
        }
    for (const char* key : {"creators", "tags", "flags"})
        if (const Value* v = pack.get(key); v && !v->isStrings()) {
            problems.push_back(std::string(key) + " is not a list of text");
            Value kept;
            if (stringsOf(*v, kept)) pack.set(key, kept);
            else pack.erase(key);
        }
    if (const Value* c = pack.get("category"); c && c->type == Value::String) pack.set("category", Value::strings({c->s}));
    pack.set("schema", Value::number(kPackSchema));
    return true;
}

std::string packJson(const Value& pack) {
    Value out = Value::object();
    out.set("schema", Value::number(kPackSchema));
    for (size_t k = 1; k < kPackOrderSize; ++k)
        if (const Value* v = pack.get(kPackOrder[k])) out.set(kPackOrder[k], *v);
    for (auto& m : pack.members)
        if (!out.get(m.first)) out.set(m.first, m.second);
    return json::stringify(out, 2) + "\n";
}

std::string packId(const std::string& name) {
    std::string id;
    for (char c : lower(name)) {
        const bool keep = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        if (keep) id += c;
        else if (!id.empty() && id.back() != '-') id += '-';
    }
    while (!id.empty() && id.back() == '-') id.pop_back();
    return id.empty() ? "pack" : id;
}

// ---- the user's state -------------------------------------------------------------------------------------------

bool State::read(const std::vector<uint8_t>& bytes, std::string& err) {
    Value doc;
    std::string why;
    if (!json::parse(bytes, doc, &why)) { err = "not JSON: " + why; return false; }
    const Value* format = doc.get("format");
    if (doc.type != Value::Object || !format || format->str() != "synp-state") { err = "not a library-state file"; return false; }
    const Value* items = doc.get("items");
    items_ = items && items->type == Value::Object ? *items : Value::object();
    doc.erase("items");
    doc_ = doc;
    return true;
}

std::string State::text() const {
    Value out = Value::object();
    out.set("format", Value::string("synp-state"));
    out.set("version", Value::number(1));
    Value items = Value::object();
    std::vector<const std::pair<std::string, Value>*> order;
    for (auto& m : items_.members) order.push_back(&m);
    std::sort(order.begin(), order.end(), [](auto* a, auto* b) { return json::compareUtf16(a->first, b->first) < 0; });
    for (auto* m : order) {
        Value item = Value::object();   // its members in the spec's order, others after
        for (const char* key : {"star", "rating", "tags", "hidden"})
            if (const Value* v = m->second.get(key)) item.set(key, *v);
        for (auto& member : m->second.members)
            if (!item.get(member.first)) item.set(member.first, member.second);
        items.set(m->first, std::move(item));
    }
    out.set("items", std::move(items));
    for (auto& m : doc_.members)
        if (!out.get(m.first)) out.set(m.first, m.second);
    return json::stringify(out, 2) + "\n";
}

Value* State::item(const std::string& key, bool make) {
    if (Value* v = items_.get(key); v && v->type == Value::Object) return v;
    if (!make) return nullptr;
    items_.set(key, Value::object());
    return items_.get(key);
}

void State::tidy(const std::string& key) {
    if (const Value* v = items_.get(key); v && v->type == Value::Object && v->members.empty()) items_.erase(key);
}

int State::rating(const std::string& key) const {
    const Value* it = items_.get(key);
    const Value* r = it ? it->get("rating") : nullptr;
    return r && r->type == Value::Number ? std::clamp((int)r->n, 0, 5) : 0;
}

void State::setRating(const std::string& key, int stars) {
    stars = std::clamp(stars, 0, 5);
    if (!stars) {
        if (Value* it = item(key, false)) it->erase("rating");
        tidy(key);
        return;
    }
    item(key, true)->set("rating", Value::number(stars));
}

bool State::star(const std::string& key) const {
    const Value* it = items_.get(key);
    const Value* s = it ? it->get("star") : nullptr;
    return s && s->type == Value::Bool && s->b;
}

void State::setStar(const std::string& key, bool on) {
    if (!on) {
        if (Value* it = item(key, false)) it->erase("star");
        tidy(key);
        return;
    }
    item(key, true)->set("star", Value::boolean(true));
}

std::vector<std::string> State::tags(const std::string& key) const {
    const Value* it = items_.get(key);
    const Value* t = it ? it->get("tags") : nullptr;
    return t ? t->stringList() : std::vector<std::string>{};
}

void State::setTags(const std::string& key, const std::vector<std::string>& tags) {
    if (tags.empty()) {
        if (Value* it = item(key, false)) it->erase("tags");
        tidy(key);
        return;
    }
    item(key, true)->set("tags", Value::strings(tags));
}

std::vector<std::string> State::hidden(const std::string& key) const {
    const Value* it = items_.get(key);
    const Value* h = it ? it->get("hidden") : nullptr;
    return h ? h->stringList() : std::vector<std::string>{};
}

bool State::move(const std::string& from, const std::string& to, bool keep) {
    if (from == to) return false;
    const Value* was = items_.get(from);
    if (!was) return false;
    const Value moving = *was;
    if (!keep) items_.erase(from);
    Value* now = item(to, true);
    for (auto& m : moving.members)
        if (!now->get(m.first)) now->set(m.first, m.second);   // what the new key held already stays
    return true;
}

bool State::empty() const { return items_.members.empty(); }

std::string State::markName(int color) const {
    const Value* names = doc_.get("markNames");
    if (color < 1 || color > 7 || !names || names->type != Value::Object) return "";
    const Value* n = names->get(std::to_string(color));
    return n && n->type == Value::String ? n->s : "";
}

void State::setMarkName(int color, const std::string& name) {
    if (color < 1 || color > 7) return;
    Value names = Value::object();
    if (const Value* now = doc_.get("markNames"); now && now->type == Value::Object) names = *now;
    if (name.empty()) names.erase(std::to_string(color));
    else names.set(std::to_string(color), Value::string(name));
    if (names.members.empty()) doc_.erase("markNames");
    else doc_.set("markNames", names);
}

Value State::markNames() const {
    Value out = Value::object();
    for (int c = 1; c <= 7; ++c)
        if (const std::string n = markName(c); !n.empty()) out.set(std::to_string(c), Value::string(n));
    return out;
}

const Value* State::member(const std::string& key, const std::string& name) const {
    const Value* it = items_.get(key);
    return it ? it->get(name) : nullptr;
}

void State::setMember(const std::string& key, const std::string& name, const Value* value) {
    if (!value) {
        if (Value* it = item(key, false)) it->erase(name);
        tidy(key);
        return;
    }
    item(key, true)->set(name, *value);
}

} // namespace synp
