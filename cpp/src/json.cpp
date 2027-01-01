// SPDX-License-Identifier: MIT
// synp/json.cpp - JSON.parse and JSON.stringify to the byte.
#include "synp/json.h"
#include <algorithm>
#include <charconv>
#include <clocale>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <system_error>

namespace synp::json {

Value Value::string(std::string v) { Value j; j.type = String; j.s = std::move(v); return j; }
Value Value::number(double v) { Value j; j.type = Number; j.n = v; return j; }
Value Value::boolean(bool v) { Value j; j.type = Bool; j.b = v; return j; }
Value Value::array(std::vector<Value> v) { Value j; j.type = Array; j.items = std::move(v); return j; }
Value Value::object() { Value j; j.type = Object; return j; }
Value Value::binary(std::vector<uint8_t> v) { Value j; j.type = Bytes; j.bytes = std::move(v); return j; }

Value Value::strings(const std::vector<std::string>& v) {
    Value j = array();
    for (auto& s : v) j.items.push_back(string(s));
    return j;
}

const Value* Value::get(const std::string& key) const {
    if (type != Object) return nullptr;
    for (auto& m : members)
        if (m.first == key) return &m.second;
    return nullptr;
}

Value* Value::get(const std::string& key) {
    return const_cast<Value*>(static_cast<const Value*>(this)->get(key));
}

void Value::set(const std::string& key, Value v) {
    if (type != Object) { *this = object(); }
    if (Value* at = get(key)) { *at = std::move(v); return; }
    members.emplace_back(key, std::move(v));
}

bool Value::erase(const std::string& key) {
    if (type != Object) return false;
    for (auto it = members.begin(); it != members.end(); ++it)
        if (it->first == key) { members.erase(it); return true; }
    return false;
}

bool Value::isStrings() const {
    return type == Array && std::all_of(items.begin(), items.end(), [](const Value& v) { return v.type == String; });
}

std::vector<std::string> Value::stringList() const {
    std::vector<std::string> out;
    if (type == Array)
        for (auto& v : items)
            if (v.type == String) out.push_back(v.s);
    return out;
}

// ---- UTF-8 and UTF-16 ------------------------------------------------------------------------------------

static void put8(std::string& o, uint32_t c) {   // a code point; a surrogate as its own three bytes (WTF-8)
    if (c < 0x80) o += (char)c;
    else if (c < 0x800) { o += (char)(0xC0 | c >> 6); o += (char)(0x80 | (c & 63)); }
    else if (c < 0x10000) { o += (char)(0xE0 | c >> 12); o += (char)(0x80 | (c >> 6 & 63)); o += (char)(0x80 | (c & 63)); }
    else { o += (char)(0xF0 | c >> 18); o += (char)(0x80 | (c >> 12 & 63)); o += (char)(0x80 | (c >> 6 & 63)); o += (char)(0x80 | (c & 63)); }
}

// The WHATWG decoder: each byte that cannot start or continue a sequence, and each sequence cut short, is one
// U+FFFD, and the byte that cut it short is read again.
std::string decodeUtf8(const uint8_t* p, size_t n) {
    std::string o;
    o.reserve(n);
    size_t i = n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF ? 3 : 0;
    uint32_t cp = 0;
    int needed = 0, seen = 0;
    uint8_t lower = 0x80, upper = 0xBF;
    while (i < n) {
        const uint8_t b = p[i];
        if (needed == 0) {
            ++i;
            if (b <= 0x7F) o += (char)b;
            else if (b >= 0xC2 && b <= 0xDF) { needed = 1; cp = b & 0x1F; }
            else if (b >= 0xE0 && b <= 0xEF) {
                if (b == 0xE0) lower = 0xA0;
                if (b == 0xED) upper = 0x9F;
                needed = 2;
                cp = b & 0xF;
            } else if (b >= 0xF0 && b <= 0xF4) {
                if (b == 0xF0) lower = 0x90;
                if (b == 0xF4) upper = 0x8F;
                needed = 3;
                cp = b & 7;
            } else put8(o, 0xFFFD);
            continue;
        }
        if (b < lower || b > upper) {
            cp = 0;
            needed = seen = 0;
            lower = 0x80;
            upper = 0xBF;
            put8(o, 0xFFFD);
            continue;   // read again
        }
        ++i;
        lower = 0x80;
        upper = 0xBF;
        cp = cp << 6 | (b & 0x3F);
        if (++seen == needed) {
            put8(o, cp);
            cp = 0;
            needed = seen = 0;
        }
    }
    if (needed) put8(o, 0xFFFD);
    return o;
}

// The next code point of WTF-8 text, a surrogate's three bytes as the surrogate.
static uint32_t next8(const std::string& s, size_t& i) {
    const uint8_t b = (uint8_t)s[i++];
    auto more = [&](int k, uint32_t c) {
        for (; k > 0 && i < s.size(); --k) c = c << 6 | ((uint8_t)s[i++] & 63);
        return c;
    };
    if (b < 0x80) return b;
    if (b < 0xE0) return more(1, b & 0x1F);
    if (b < 0xF0) return more(2, b & 0xF);
    return more(3, b & 7);
}

static std::u16string utf16(const std::string& s) {
    std::u16string o;
    for (size_t i = 0; i < s.size();) {
        const uint32_t c = next8(s, i);
        if (c >= 0x10000) { o += (char16_t)(0xD800 + ((c - 0x10000) >> 10)); o += (char16_t)(0xDC00 + ((c - 0x10000) & 0x3FF)); }
        else o += (char16_t)c;
    }
    return o;
}

int compareUtf16(const std::string& a, const std::string& b) {
    // Settled by ASCII, as it nearly always is, without a copy of either.
    for (size_t k = 0;; ++k) {
        if (k == a.size() || k == b.size()) return k < b.size() ? -1 : k < a.size() ? 1 : 0;
        const unsigned char x = (unsigned char)a[k], y = (unsigned char)b[k];
        if (x >= 0x80 || y >= 0x80) break;
        if (x != y) return x < y ? -1 : 1;
    }
    const std::u16string x = utf16(a), y = utf16(b);
    return x < y ? -1 : y < x ? 1 : 0;
}

// ---- numbers --------------------------------------------------------------------------------------------

// A double from JSON's number text, correctly rounded, whatever the C locale's decimal point.
static double toDouble(const char* p, const char* end) {
#if defined(__cpp_lib_to_chars)
    double v = 0;
    const auto r = std::from_chars(p, end, v);
    if (r.ec == std::errc()) return v;
#endif
    std::string buf(p, end);
    const char dp = *std::localeconv()->decimal_point;
    for (char& c : buf)
        if (c == '.') c = dp;
    return std::strtod(buf.c_str(), nullptr);   // out of range: an infinity or a zero, as JavaScript reads it
}

// The fewest significant digits that read back as v, and where the point goes: v = 0.d1d2... * 10^point.
static void shortest(double v, std::string& digits, int& point) {
    char buf[64];
    auto split = [&](const char* text) {   // "d.ddde+xx" as printf or to_chars write it
        digits.clear();
        const char* e = text;
        for (; *e && *e != 'e' && *e != 'E'; ++e)
            if (*e >= '0' && *e <= '9') digits += *e;
        point = std::atoi(*e ? e + 1 : e) + 1;
        while (digits.size() > 1 && digits.back() == '0') digits.pop_back();
    };
#if defined(__cpp_lib_to_chars)
    const auto r = std::to_chars(buf, buf + sizeof buf - 1, v, std::chars_format::scientific);
    if (r.ec == std::errc()) {
        *r.ptr = 0;
        split(buf);
        return;
    }
#endif
    for (int precision = 1; precision <= 17; ++precision) {
        std::snprintf(buf, sizeof buf, "%.*e", precision - 1, v);
        std::string text(buf);
        const char dp = *std::localeconv()->decimal_point;
        for (char& c : text)
            if (c == dp) c = '.';
        if (toDouble(text.data(), text.data() + text.size()) == v || precision == 17) {
            split(text.c_str());
            return;
        }
    }
}

std::string numberText(double v) {
    if (std::isnan(v)) return "NaN";
    if (std::isinf(v)) return v < 0 ? "-Infinity" : "Infinity";
    if (v == 0) return "0";
    std::string sign = v < 0 ? "-" : "";
    std::string d;
    int n = 0;
    shortest(std::fabs(v), d, n);
    const int k = (int)d.size();
    if (k <= n && n <= 21) return sign + d + std::string((size_t)(n - k), '0');
    if (0 < n && n <= 21) return sign + d.substr(0, (size_t)n) + "." + d.substr((size_t)n);
    if (-6 < n && n <= 0) return sign + "0." + std::string((size_t)-n, '0') + d;
    const int e = n - 1;
    const std::string exp = std::string("e") + (e < 0 ? "-" : "+") + std::to_string(std::abs(e));
    return sign + (k == 1 ? d : d.substr(0, 1) + "." + d.substr(1)) + exp;
}

// ---- parse ----------------------------------------------------------------------------------------------

namespace {
struct Parser {
    const char* p;
    const char* end;
    std::string err;

    bool fail(const char* m) {
        if (err.empty()) err = m;
        return false;
    }
    void ws() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
    }
    bool literal(const char* w) {
        const size_t n = std::strlen(w);
        if ((size_t)(end - p) < n || std::memcmp(p, w, n) != 0) return fail("not JSON");
        p += n;
        return true;
    }
    bool hex4(uint32_t& c) {
        if (end - p < 4) return fail("a bad \\u escape");
        c = 0;
        for (int i = 0; i < 4; ++i) {
            const char h = *p++;
            const int d = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
            if (d < 0) return fail("a bad \\u escape");
            c = c * 16 + (uint32_t)d;
        }
        return true;
    }
    // A string as JavaScript holds it, in UTF-16 code units, then as UTF-8 with a lone surrogate's three bytes.
    bool string(std::string& out) {
        if (p >= end || *p != '"') return fail("a string expected");
        ++p;
        std::u16string units;
        while (p < end) {
            const uint8_t c = (uint8_t)*p;
            if (c == '"') {
                ++p;
                out.clear();
                for (size_t i = 0; i < units.size(); ++i) {
                    const uint32_t u = units[i];
                    if (u >= 0xD800 && u < 0xDC00 && i + 1 < units.size() && units[i + 1] >= 0xDC00 && units[i + 1] < 0xE000) {
                        put8(out, 0x10000 + ((u - 0xD800) << 10) + (units[i + 1] - 0xDC00u));
                        ++i;
                    } else put8(out, u);
                }
                return true;
            }
            if (c < 0x20) return fail("a control character in a string");
            if (c != '\\') {
                size_t i = 0;   // a whole code point: the text is valid UTF-8
                const std::string s(p, (size_t)std::min<std::ptrdiff_t>(end - p, 4));
                const uint32_t cp = next8(s, i);
                p += i;
                if (cp >= 0x10000) { units += (char16_t)(0xD800 + ((cp - 0x10000) >> 10)); units += (char16_t)(0xDC00 + ((cp - 0x10000) & 0x3FF)); }
                else units += (char16_t)cp;
                continue;
            }
            if (++p >= end) break;
            const char e = *p++;
            switch (e) {
            case '"': units += u'"'; break;
            case '\\': units += u'\\'; break;
            case '/': units += u'/'; break;
            case 'b': units += u'\b'; break;
            case 'f': units += u'\f'; break;
            case 'n': units += u'\n'; break;
            case 'r': units += u'\r'; break;
            case 't': units += u'\t'; break;
            case 'u': {
                uint32_t u;
                if (!hex4(u)) return false;
                units += (char16_t)u;
                break;
            }
            default: return fail("a bad escape");
            }
        }
        return fail("a string not closed");
    }
    bool number(double& out) {
        const char* s = p;
        if (p < end && *p == '-') ++p;
        if (p >= end || !(*p >= '0' && *p <= '9')) return fail("not JSON");
        if (*p == '0') ++p;
        else while (p < end && *p >= '0' && *p <= '9') ++p;
        if (p < end && *p == '.') {
            ++p;
            if (p >= end || !(*p >= '0' && *p <= '9')) return fail("a bad number");
            while (p < end && *p >= '0' && *p <= '9') ++p;
        }
        if (p < end && (*p == 'e' || *p == 'E')) {
            ++p;
            if (p < end && (*p == '+' || *p == '-')) ++p;
            if (p >= end || !(*p >= '0' && *p <= '9')) return fail("a bad number");
            while (p < end && *p >= '0' && *p <= '9') ++p;
        }
        out = toDouble(s, p);
        return true;
    }
    bool value(Value& v, int depth) {
        if (depth > 512) return fail("nested too deep");
        ws();
        if (p >= end) return fail("the text ends early");
        const char c = *p;
        if (c == '{') {
            ++p;
            v = Value::object();
            ws();
            if (p < end && *p == '}') { ++p; return true; }
            for (;;) {
                ws();
                std::string key;
                if (!string(key)) return false;
                ws();
                if (p >= end || *p != ':') return fail("a ':' expected");
                ++p;
                Value item;
                if (!value(item, depth + 1)) return false;
                v.set(key, std::move(item));   // a name given twice: the last value, in the first place
                ws();
                if (p < end && *p == ',') { ++p; continue; }
                if (p < end && *p == '}') { ++p; return true; }
                return fail("a ',' or '}' expected");
            }
        }
        if (c == '[') {
            ++p;
            v = Value::array();
            ws();
            if (p < end && *p == ']') { ++p; return true; }
            for (;;) {
                v.items.emplace_back();
                if (!value(v.items.back(), depth + 1)) return false;
                ws();
                if (p < end && *p == ',') { ++p; continue; }
                if (p < end && *p == ']') { ++p; return true; }
                return fail("a ',' or ']' expected");
            }
        }
        if (c == '"') { v.type = Value::String; return string(v.s); }
        if (c == 't') { v = Value::boolean(true); return literal("true"); }
        if (c == 'f') { v = Value::boolean(false); return literal("false"); }
        if (c == 'n') { v = Value(); return literal("null"); }
        v.type = Value::Number;
        return number(v.n);
    }
};
} // namespace

bool parse(const std::string& utf8, Value& out, std::string* error) {
    const std::string text = decodeUtf8((const uint8_t*)utf8.data(), utf8.size());
    Parser ps{text.data(), text.data() + text.size(), {}};
    out = Value();
    bool ok = ps.value(out, 0);
    if (ok) {
        ps.ws();
        if (ps.p != ps.end) ok = ps.fail("more after the JSON");
    }
    if (!ok && error) *error = ps.err + " at line " + std::to_string(1 + std::count(text.data(), ps.p, '\n'));
    return ok;
}

bool parse(const std::vector<uint8_t>& bytes, Value& out, std::string* error) {
    return parse(std::string(bytes.begin(), bytes.end()), out, error);
}

// ---- stringify ------------------------------------------------------------------------------------------

static void quote(std::string& o, const std::string& s) {
    o += '"';
    for (size_t i = 0; i < s.size();) {
        const size_t at = i;
        const uint32_t c = next8(s, i);
        char buf[8];
        switch (c) {
        case '"': o += "\\\""; continue;
        case '\\': o += "\\\\"; continue;
        case '\b': o += "\\b"; continue;
        case '\f': o += "\\f"; continue;
        case '\n': o += "\\n"; continue;
        case '\r': o += "\\r"; continue;
        case '\t': o += "\\t"; continue;
        default: break;
        }
        if (c < 0x20 || (c >= 0xD800 && c < 0xE000)) {   // a control character, and a lone surrogate
            std::snprintf(buf, sizeof buf, "\\u%04x", (unsigned)c);
            o += buf;
        } else {
            o.append(s, at, i - at);
        }
    }
    o += '"';
}

// An array index as a JavaScript object orders its names: digits, no leading zero, below 2^32 - 1.
static bool arrayIndex(const std::string& k, uint64_t& n) {
    if (k.empty() || k.size() > 10 || (k.size() > 1 && k[0] == '0')) return false;
    n = 0;
    for (char c : k) {
        if (c < '0' || c > '9') return false;
        n = n * 10 + (uint64_t)(c - '0');
    }
    return n < 0xFFFFFFFFull;
}

static void write(std::string& o, const Value& v, const std::string& gap, const std::string& indent) {
    switch (v.type) {
    case Value::Null: o += "null"; return;
    case Value::Bool: o += v.b ? "true" : "false"; return;
    case Value::Number: o += std::isfinite(v.n) ? numberText(v.n) : "null"; return;
    case Value::String: quote(o, v.s); return;
    case Value::Bytes: quote(o, base64(v.bytes)); return;
    case Value::Array: {
        if (v.items.empty()) { o += "[]"; return; }
        const std::string inner = indent + gap;
        o += gap.empty() ? "[" : "[\n" + inner;
        for (size_t i = 0; i < v.items.size(); ++i) {
            if (i) o += gap.empty() ? "," : ",\n" + inner;
            write(o, v.items[i], gap, inner);
        }
        o += gap.empty() ? "]" : "\n" + indent + "]";
        return;
    }
    case Value::Object: {
        if (v.members.empty()) { o += "{}"; return; }
        std::vector<const std::pair<std::string, Value>*> order;
        std::vector<std::pair<uint64_t, const std::pair<std::string, Value>*>> indexes;
        for (auto& m : v.members) {
            uint64_t n;
            if (arrayIndex(m.first, n)) indexes.push_back({n, &m});
        }
        std::sort(indexes.begin(), indexes.end(), [](auto& a, auto& b) { return a.first < b.first; });
        for (auto& x : indexes) order.push_back(x.second);
        for (auto& m : v.members) {
            uint64_t n;
            if (!arrayIndex(m.first, n)) order.push_back(&m);
        }
        const std::string inner = indent + gap;
        o += gap.empty() ? "{" : "{\n" + inner;
        for (size_t i = 0; i < order.size(); ++i) {
            if (i) o += gap.empty() ? "," : ",\n" + inner;
            quote(o, order[i]->first);
            o += gap.empty() ? ":" : ": ";
            write(o, order[i]->second, gap, inner);
        }
        o += gap.empty() ? "}" : "\n" + indent + "}";
        return;
    }
    }
}

static const char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64(const uint8_t* p, size_t n) {
    std::string o;
    o.reserve((n + 2) / 3 * 4);
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        o += kBase64[v >> 18 & 63];
        o += kBase64[v >> 12 & 63];
        o += i + 1 < n ? kBase64[v >> 6 & 63] : '=';
        o += i + 2 < n ? kBase64[v & 63] : '=';
    }
    return o;
}

bool unbase64(const std::string& text, std::vector<uint8_t>& out) {
    out.clear();
    if (text.size() % 4) return false;
    out.reserve(text.size() / 4 * 3);
    for (size_t i = 0; i < text.size(); i += 4) {
        uint32_t v = 0;
        int pad = 0;
        for (size_t k = 0; k < 4; ++k) {
            const char c = text[i + k];
            const char* at = c ? std::strchr(kBase64, c) : nullptr;
            if (c == '=' && i + 4 == text.size() && k >= 2) {
                ++pad;
                v <<= 6;
                continue;
            }
            if (!at || pad) return false;
            v = v << 6 | (uint32_t)(at - kBase64);
        }
        out.push_back((uint8_t)(v >> 16));
        if (pad < 2) out.push_back((uint8_t)(v >> 8));
        if (pad < 1) out.push_back((uint8_t)v);
    }
    return true;
}

Value textForm(const Value& v) {
    switch (v.type) {
    case Value::Bytes: return Value::string(base64(v.bytes));
    case Value::Array: {
        Value o = Value::array();
        o.items.reserve(v.items.size());
        for (auto& x : v.items) o.items.push_back(textForm(x));
        return o;
    }
    case Value::Object: {
        Value o = Value::object();
        o.members.reserve(v.members.size());
        for (auto& m : v.members) o.members.emplace_back(m.first, textForm(m.second));
        return o;
    }
    default: return v;
    }
}

Value bytesForm(const Value& v) {
    if (v.type == Value::Array) {
        Value o = Value::array();
        o.items.reserve(v.items.size());
        for (auto& x : v.items) o.items.push_back(bytesForm(x));
        return o;
    }
    if (v.type != Value::Object) return v;
    Value o = Value::object();
    o.members.reserve(v.members.size());
    for (auto& m : v.members) {
        std::vector<uint8_t> b;
        if (m.first == "bytes" && m.second.type == Value::String && unbase64(m.second.s, b)) o.members.emplace_back(m.first, Value::binary(std::move(b)));
        else o.members.emplace_back(m.first, bytesForm(m.second));
    }
    return o;
}

std::string stringify(const Value& v, int indent) {
    std::string o;
    write(o, v, std::string((size_t)std::clamp(indent, 0, 10), ' '), "");
    return o;
}

} // namespace synp::json
