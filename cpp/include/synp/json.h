// SPDX-License-Identifier: MIT
// synp/json.h - JSON read and written as a web page reads and writes it.
//
// A patch file's meta.json is written by this library and by the TypeScript one, which writes it with
// JavaScript's JSON.stringify. The same patch must give the same bytes from both, so this is JSON.parse and JSON.stringify
// to the byte: members kept in the order they came (a name that is an array index first, in its order, as a
// JavaScript object keeps them), a repeated name's last value at its first place, numbers written as JavaScript
// writes them (1, 0.1, 1e+21), strings escaped as it escapes them, two spaces a level.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace synp::json {

struct Value {
    // Bytes is no JSON: a binding's bytes as they are (spec/library.md, section 13), written as base64 text.
    enum Type { Null, Bool, Number, String, Array, Object, Bytes } type = Null;
    bool b = false;
    double n = 0;
    std::string s;                                       // UTF-8; a lone surrogate an escape made keeps its 3 bytes
    std::vector<Value> items;                            // Array
    std::vector<std::pair<std::string, Value>> members;  // Object, in the order they came
    std::vector<uint8_t> bytes;                          // Bytes

    Value() = default;
    static Value string(std::string v);
    static Value number(double v);
    static Value boolean(bool v);
    static Value array(std::vector<Value> v = {});
    static Value object();
    static Value strings(const std::vector<std::string>& v);   // an array of strings
    static Value binary(std::vector<uint8_t> v);

    const Value* get(const std::string& key) const;     // nullptr when missing or not an object
    Value* get(const std::string& key);
    void set(const std::string& key, Value v);          // in its place when it is there, else last
    bool erase(const std::string& key);
    std::string str(const std::string& def = "") const { return type == String ? s : def; }
    bool isStrings() const;                             // an array of strings only
    std::vector<std::string> stringList() const;        // the strings of an array, the rest passed over
};

// JSON.parse of text TextDecoder made from the bytes: a byte order mark dropped, a byte that is no UTF-8 read as
// U+FFFD. False, with why in error, for text that is not JSON.
bool parse(const std::vector<uint8_t>& bytes, Value& out, std::string* error = nullptr);
bool parse(const std::string& utf8, Value& out, std::string* error = nullptr);
// JSON.stringify(value, null, indent); Bytes as their base64 text.
std::string stringify(const Value& v, int indent = 2);
// A number as JavaScript's String(n) writes it.
std::string numberText(double v);
// UTF-8 as TextDecoder reads it: a leading byte order mark dropped, each bad sequence one U+FFFD.
std::string decodeUtf8(const uint8_t* p, size_t n);
// -1, 0 or 1 as a < b orders them in JavaScript, by UTF-16 code units.
int compareUtf16(const std::string& a, const std::string& b);
// Base64 (RFC 4648, with padding), and back; false for text that is not base64.
std::string base64(const uint8_t* p, size_t n);
inline std::string base64(const std::vector<uint8_t>& v) { return base64(v.data(), v.size()); }
bool unbase64(const std::string& text, std::vector<uint8_t>& out);
// A value with every Bytes as its base64 text, so it is JSON; and back, every string member named "bytes" that
// is base64 as Bytes.
Value textForm(const Value& v);
Value bytesForm(const Value& v);

} // namespace synp::json
