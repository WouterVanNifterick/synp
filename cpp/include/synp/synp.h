// SPDX-License-Identifier: MIT
// synp/synp.h - the patch library's files: a patch as a .synp, a pack's pack.json, the user's
// library-state.json, and the keys, tags and categories they share.
//
// The format is revision 2 of spec/format.md: what this library writes, the TypeScript one reads, and the other
// way round. A .synp is a zip of meta.json and the payloads beside it, or a folder <name>.synp holding them; its
// entries deflated, but for media and what deflate does not shrink. FSVR's .fsvr preset, XML with the sysex in
// base64, is read as the format's version 0.
#pragma once
#include "synp/json.h"
#include "synp/zip.h"
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace synp {

constexpr const char* kFormat = "synp";
constexpr int kVersion = 1;
constexpr const char* kMeta = "meta.json";
constexpr const char* kSysex = "patch.syx";
constexpr const char* kFs1x = "fs1x.json";
constexpr size_t kMostFiles = 4096;          // a patch holds at most this many entries
constexpr size_t kMostBytes = 64u << 20;     // and this many bytes, unpacked

// meta.json's members in the order they are written; any other member follows them, as it was read.
extern const char* const kMetaOrder[];
extern const size_t kMetaOrderSize;

// What loads: an entry, its type (sysex, fs1x, vstpreset, clap-preset, fxp) and what it holds.
struct Payload {
    std::string file, type;
    std::vector<std::string> holds;
};

// One load: the payloads of one type, in the order they are sent.
struct Load {
    std::string type;
    std::vector<Payload> files;
};

struct Patch {
    json::Value meta = json::Value::object();   // every member of meta.json, as parseMeta leaves them
    std::vector<zip::Entry> entries;            // every entry but meta.json, as read
    std::vector<std::string> problems;          // what could not be taken as written

    std::string text(const char* member) const;            // a text member, "" when there is none
    std::vector<std::string> list(const char* member) const;   // a list of text, empty when there is none
    int version() const;                                   // 0 for an .fsvr or a zip with no meta.json, 1 for this format's first
    const zip::Entry* entry(const std::string& name) const;
    void put(const std::string& name, std::vector<uint8_t> data);   // an entry, in its place or added
};

// meta.json read. Older members become this format's: "author" (and "creator") the creators, a category given as a
// word the synth's own (categoryNative). A member of the wrong type is dropped and named in problems. False (err says
// why) for text that is not JSON, not an object, or not a patch's (FSVR's proof-of-concept "fsvr": 2 among them).
bool parseMeta(const std::vector<uint8_t>& bytes, json::Value& meta, std::vector<std::string>& problems, std::string& err);
// meta.json as written: format and version first, the members in kMetaOrder, the others after them as they came,
// two spaces a level and a line feed at the end. JSON.stringify's bytes, so the TypeScript library writes the same.
std::string metaJson(const json::Value& meta);
// The patch's generated tags: the strings of meta.analysis.tags, anything else there passed over.
std::vector<std::string> generatedTags(const json::Value& meta);

// Whether the bytes are a zip holding meta.json or patch.syx, or an .fsvr's version 1 XML.
bool looksLike(const std::vector<uint8_t>& bytes);
bool isFsvrXml(const std::vector<uint8_t>& bytes);
// Whether a folder named <name>.synp is a patch ("exploded") rather than a section of a pack: it holds meta.json or
// patch.syx. names are its files' paths under it, '/' between folders.
bool isPatchFolder(const std::string& folder, const std::vector<std::string>& names);
// A patch from a zip's entries, or an exploded patch's files by their paths under its folder, held to the limits
// a zip is (kMostFiles, kMostBytes); meta.json may be missing where patch.syx is there (an older zip).
bool fromEntries(std::vector<zip::Entry> entries, Patch& out, std::string& err);
// A .synp or an .fsvr from its bytes. False, with err saying why, for neither.
bool read(const std::vector<uint8_t>& bytes, Patch& out, std::string& err);
// The entries as written: meta.json from meta, then the rest, all in name order.
std::vector<zip::Entry> entriesOf(const Patch& p);
// A .synp as a writer should write it: in name order, every entry dated at (yyyy-mm-ddThh:mm:ss on the writer's
// clock; now when empty), each deflated but media (.ogg, .jpg, .jpeg, .png, .webp) and an entry deflate does not make
// smaller, which are stored. The same patch written at the same time always gives the same bytes here; another
// implementation's deflate may pack the same content otherwise.
std::vector<uint8_t> write(const Patch& p, const std::string& at = "");
// The same with every entry stored: the bytes every implementation gives alike.
std::vector<uint8_t> writeStored(const Patch& p, const std::string& at = "");
// A patch's content hash: the SHA-256 of one line "<SHA-256 of the entry's bytes> <name>\n" for each entry,
// meta.json among them, in name order. However a patch is packed, the same content gives the same hash.
std::string content(const std::vector<zip::Entry>& entries);
std::string contentOf(const Patch& p);   // the patch's as it would be written
bool fileContent(const std::vector<uint8_t>& file, std::string& out);   // a zip's as it is; false for no readable zip
// Whether the file holds the patch's content already: a writer must not write it again.
bool holds(const std::vector<uint8_t>& file, const Patch& p);
// The loads in the order a reader tries them: the payloads of meta.payload the patch has, by type, the types in
// the order they first appear; without a list, or when none of it is there, fs1x.json, then patch.syx or else
// every data/*.syx in name order. A patch holding patch.syx is read without its data/*.syx, listed or not. The system
// settings a patch holds are the user's, not the sound's: left out unless system is set.
std::vector<Load> loads(const Patch& p, bool system = false);
bool isSplitSysex(const std::string& name);       // data/<name>.syx: sysex split by what each file holds
std::vector<Payload> payloads(const Patch& p);   // each load's files, the loads in order, system settings too
// The patch's sysex load as one stream, its files one after another: what a synth loads. Empty when it has none.
std::vector<uint8_t> sysex(const Patch& p);

// ---- banks and program numbers (format.md, 7.5) ------------------------------------------------------------

// The number MIDI selects a bank by, from the name of its folder, or of its file without the extension: 0 for
// "Internal", -1 for none.
int bankNumber(const std::string& name);
// The program number a .synp's file name gives, from 1; -1 for none.
int programNumber(const std::string& path);
// The program numbers of a bank's .synp patches, each given as its path and kind: those of their names or, when none
// has one, their places among their kind.
std::vector<int> programNumbers(const std::vector<std::pair<std::string, std::string>>& patches);
// What any text sorts by, compared by json::compareUtf16: in lower case, each run of digits padded to 20.
std::string orderKey(const std::string& text);
// Below, at or above 0 as name a sorts before, with or after b: 2 before 10, either case.
int compareNames(const std::string& a, const std::string& b);
// What compareNames compares first, for a sort of many names.
std::string sortKey(const std::string& name);

// ---- tags ------------------------------------------------------------------------------------------------

// A tag split at its first colon: "character:Warm" is key "character", value "Warm"; a plain word's key is "".
struct Tag { std::string key, value; };
Tag parseTag(const std::string& tag);
std::string tagOf(const std::string& key, const std::string& value);

// ---- keys ------------------------------------------------------------------------------------------------

// A ULID: 48 bits of the time in milliseconds, then 80 random bits, in 26 characters of Crockford's base 32.
std::string newUid();
std::string newUid(uint64_t ms, const uint8_t random[10]);
bool isUid(const std::string& s);
std::string sha256(const uint8_t* p, size_t n);   // 64 lower-case hex digits
// An item's key, what a user's star, rating and tags hang on: u:<uid> a patch, u:<uid>/<n> the n-th of its
// contents, h:<the first 16 hex digits of the SHA-256 of its bytes> an entry of a file with no uid.
std::string uidKey(const std::string& uid, int entry = -1);
std::string hashKey(const std::vector<uint8_t>& bytes);

// ---- categories ------------------------------------------------------------------------------------------

// The FS1R's category byte 0..22 as its display shows it ("Pd"), "" for none.
extern const char* const kFs1rCodes[23];
// A category byte from its code, the Data List's name ("Synth Pad") or the owner's manual's; -1 for none of them.
int fs1rCategory(const std::string& text);
// The MIDI 2.0 program category an FS1R category maps onto ("SynPad"), "" for none.
const char* midiCategory(int fs1rByte);

// ---- packs -----------------------------------------------------------------------------------------------

constexpr const char* kPackManifest = "pack.json";
constexpr int kPackSchema = 2;
extern const char* const kPackOrder[];
extern const size_t kPackOrderSize;
// A pack's manifest: pack.json of schema 2 or 1, a collection.json, or an FSVR bank.json, as schema 2
// ("name" the title, "author" or "creator" the creators, "fsvr" dropped). False (err says why) for text that is
// not a JSON object.
bool parsePack(const std::vector<uint8_t>& bytes, json::Value& pack, std::vector<std::string>& problems, std::string& err);
std::string packJson(const json::Value& pack);   // schema 2, the members in kPackOrder, the others after them
std::string packId(const std::string& name);     // a folder's name as an id: lower-case letters, digits, hyphens

// ---- the user's state --------------------------------------------------------------------------------------

// library-state.json: what a user keeps about items, by key, apart from the files: a star, a rating 0 to 5, their
// own tags, the creator's tags they hide, a colour mark 1 to 7 and junk (read through member), and the names they
// gave the colours (markNames). Members it has no name for are kept.
class State {
public:
    bool read(const std::vector<uint8_t>& bytes, std::string& err);   // false: not a synp-state file; nothing changes
    std::string text() const;                                         // the file as written
    int rating(const std::string& key) const;
    void setRating(const std::string& key, int stars);                // 0 clears it
    bool star(const std::string& key) const;
    void setStar(const std::string& key, bool on);
    std::vector<std::string> tags(const std::string& key) const;
    void setTags(const std::string& key, const std::vector<std::string>& tags);
    std::vector<std::string> hidden(const std::string& key) const;
    // The user's name for a colour mark 1 to 7 (the top-level markNames), "" when it has none; set, "" takes it away.
    std::string markName(int color) const;
    void setMarkName(int color, const std::string& name);
    // markNames as an object, only the entries that are names.
    json::Value markNames() const;
    // What an item's key held, carried to another key (spec/library.md, section 4, keys that change): moved, or with
    // keep copied, as when another item still has the old key (an h: key's other copies). What the new key held
    // already stays.
    bool move(const std::string& from, const std::string& to, bool keep = false);
    // One member of a key's item (star, rating, tags, hidden or another), nullptr when it has none; and set, or with
    // nullptr taken away. An item left with nothing goes.
    const json::Value* member(const std::string& key, const std::string& name) const;
    void setMember(const std::string& key, const std::string& name, const json::Value* value);
    bool empty() const;
    const json::Value& items() const { return items_; }
private:
    json::Value doc_ = json::Value::object();     // the file's other members
    json::Value items_ = json::Value::object();
    json::Value* item(const std::string& key, bool make);
    void tidy(const std::string& key);           // an item left with nothing goes
};

} // namespace synp
