// SPDX-License-Identifier: MIT
// library_core.h - the library's insides, shared by its sources and not installed: what a look finds (the packs, their
// files and sections), the file operations a write is made of, and the core that owns the thread, the catalog, the
// state and the journal (spec/library.md).
#pragma once
#include "synp/catalog.h"
#include "synp/json.h"
#include "synp/library.h"
#include "synp/query.h"
#include "synp/riff.h"
#include "synp/synp.h"
#include "synp/zip.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

namespace synp {

namespace lib {

namespace fs = std::filesystem;
using json::Value;

// An error answer, thrown inside and answered as { "error": { code, message, ... } } (6.2).
struct Failure {
    std::string code, message;
    Value extra = Value::object();
};
[[noreturn]] void fail(const std::string& code, const std::string& message, Value extra = Value::object());
// The answer to a request: what ok gives, or the error it threw.
Value answered(const Value& request, const std::function<Value()>& ok);

// ---- names and paths ------------------------------------------------------------------------------------------

// A to Z in lower case.
std::string lowerAscii(std::string s);
std::string extOf(const std::string& name);     // lower case, without the dot; "" for none
std::string stemOf(const std::string& name);    // the name without its extension
std::string baseOf(const std::string& path);    // the last part
std::string parentOf(const std::string& path);  // "" at the top
std::string joinPath(const std::string& a, const std::string& b);
// A name as 8.1 makes a file's name of it: refused characters as _, no dot or space at its end, a device name with _
// after it, Untitled for nothing, cut to 100 characters. ext is put after it.
std::string safeName(const std::string& name);
fs::path u8(const std::string& s);
std::string u8s(const fs::path& p);

// ---- files ----------------------------------------------------------------------------------------------------

bool readBytes(const fs::path& p, std::vector<uint8_t>& out);
// Whether its bytes come: one may open and be locked.
bool canRead(const fs::path& p);
// Under a temporary name starting with '.' beside it, then renamed over it: a reader never sees half a file.
void writeWhole(const fs::path& p, const std::vector<uint8_t>& bytes);
// Renamed, retrying for up to 2 s while another process holds it; across volumes, copied and then removed.
void moveRetry(const fs::path& from, const fs::path& to);
// An exploded patch's files as zip entries, by their paths under it, hidden ones passed over.
bool folderEntries(const fs::path& dir, std::vector<zip::Entry>& out);
// A pack file's zip: its entries under the folder the pack starts in (format.md 7.2), by their paths there.
bool packFileEntries(const fs::path& file, std::vector<zip::Entry>& out);
// The entries of a pack file or a .synpack being made: written as a patch's are (format.md 3.2), media stored. An
// entry with no date of its own (a file of the pack beside its patches) takes the newest of the others', else at.
std::vector<uint8_t> packZip(std::vector<zip::Entry> entries, const std::string& at);

// The files of the pack files a write works in (spec/library.md 8.5) that are not in their work folders yet: put
// there only when the write touches them, as a file is what costs on a disk. there(), uniqueIn and a work folder's
// walk count them. By their absolute paths in lower case, '/' between parts.
struct Pending {
    struct File {
        fs::path at;
        std::vector<uint8_t> bytes;
    };
    std::map<std::string, File> files;
    static std::string keyOf(const fs::path& p) { return lowerAscii(p.generic_u8string()); }
    void add(const fs::path& at, std::vector<uint8_t> bytes) { files[keyOf(at)] = {at, std::move(bytes)}; }
    bool has(const fs::path& p) const;                                   // a file, or a folder some are in
    void materialize(const fs::path& p);                                 // those at p or under it, written
    void names(const fs::path& dir, std::set<std::string>& out) const;   // the names in dir, in lower case
    std::vector<File> under(const fs::path& dir) const;                  // those under dir
    std::vector<fs::path> pathsUnder(const fs::path& dir) const;         // their paths
    void drop(const fs::path& dir);                                      // those under dir, forgotten
};
extern thread_local Pending* pending;   // the write's, on the library's thread
// What is under a path, file or folder, as one value: paths, sizes and times.
std::string treeStamp(const fs::path& p);
// The line treeStamp has for a file, from its folder's listing.
std::string stampLine(const fs::directory_entry& e);
std::string sha256Hex(const std::vector<uint8_t>& bytes);
bool isLink(const fs::directory_entry& e);

// The library's lock between processes (2.2): held by the operating system, so a process that ends lets it go.
class FileLock {
public:
    // Waits for who holds it, for up to 10 seconds; waiting is called meanwhile, and may end it by throwing.
    FileLock(const fs::path& file, const std::function<void()>& waiting);
    ~FileLock();
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
private:
#ifdef _WIN32
    void* handle_ = nullptr;
#else
    int fd_ = -1;
#endif
};

// ---- what a look finds ----------------------------------------------------------------------------------------

struct FileInfo {
    std::string path;      // in the pack, '/' between parts
    std::string section;   // its folder in the pack, "" at the top
    enum Kind { Synp, Exploded, Fsvr, Raw } kind = Raw;
    std::string stamp = {};   // its treeStamp, as its folder's listing or stampOf found it before it was read
};

struct PackInfo {
    std::string slug, id, title;
    int source = -1;
    enum Kind { Folder, Loose, PackFile, Index, Named } kind = Folder;
    std::string inSource;          // its folder (or pack file) in the source; "" for the loose patches or a layout pack
    std::string name;              // its folder's or file's name
    bool hasManifest = false;
    Value manifest = Value::object();
    std::string manifestFile;      // pack.json, collection.json or bank.json; "" for one made from the name
    bool writable = false;
    std::string reason;            // why not (3.4)
    std::vector<std::string> sections;
    std::vector<FileInfo> files;
    Value itemsJson = Value::object();   // its items.json
    bool hasItemsJson = false;
    std::string stamp;             // what the catalog's rows of it were made of (section 5)
    std::string base;              // the part of that which is not its files, sections or items.json
    std::string manifestStamp, itemsStamp;   // of its manifests and its items.json, from before they were read
    int indexDoc = -1;             // the source's index document describing it
    std::vector<Value> problems;   // what the walk could not take in it
};

// A file operation of a write, in the source it is in (8.1). Undone, each becomes another.
struct Op {
    std::string op;        // write, history, trash, move, mkdir, rmdir, restore, same
    int source = -1;
    std::string path;      // in the source
    int toSource = -1;     // move: where it went
    std::string to;        // history, trash, move: where it went, in its source; restore: where it came from
    std::string content;   // what the file holds after (write, move, restore): a patch's content, else the SHA-256
    int64_t size = -1;
    bool copy = false;     // history of an exploded patch: a zip of it, the folder trashed apart
    bool folder = false;   // the path is a folder (a pack, a section, an exploded patch)
    // A write to a pack file (8.5): what it did to the patches in its work folder is answered and not journaled, and
    // what undo turns back instead (the pack file replaced, history written) is journaled and not answered.
    bool answerOnly = false, journalOnly = false;
    // As an answer gives it: the pack and the path in it, and where a move went.
    std::string pack, inPack, toPack, toInPack;
};

// A statement of the library's own on the catalog.
class Stmt {
public:
    Stmt(sqlite3* db, const char* sql);
    ~Stmt();
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;
    Stmt& text(const std::string& v);
    Stmt& number(int64_t v);
    Stmt& null();
    bool row();                 // the next row; false when done or failed
    bool run();                 // run to its end; true when it succeeded
    void reset();
    int64_t i64(int col) const;
    std::string str(int col) const;
    bool isNull(int col) const;
private:
    ::sqlite3_stmt* s_ = nullptr;
    int k_ = 0;
};
bool execSql(sqlite3* db, const char* sql, std::string* err = nullptr);

// An item's words taken out of the indexes before its tags change, and put in after (catalog.md, 2.5).
class Words {
public:
    explicit Words(sqlite3* db)
        : noWords_(db, sql("remove_words")), noGrams_(db, sql("remove_grams")), words_(db, sql("put_words")), grams_(db, sql("put_grams")) {}
    void out(int64_t id) { run(noWords_, id), run(noGrams_, id); }
    void in(int64_t id) { run(words_, id), run(grams_, id); }
private:
    Stmt noWords_, noGrams_, words_, grams_;
    static const char* sql(const char* name) { return catalogStatements().at(name).c_str(); }
    static void run(Stmt& s, int64_t id) { s.number(id).number(id + 1).run(); }
};

// A file or folder of a pack, in its source.
struct Place {
    int source = -1;
    std::string path;
    bool operator<(const Place& o) const { return source != o.source ? source < o.source : path < o.path; }
    bool operator==(const Place& o) const { return source == o.source && path == o.path; }
};

// What the files of a write changed: the packs, and the places of the files and folders in them.
struct Written {
    std::set<std::string> slugs;
    std::set<Place> places;
    bool has(int source, const std::string& path) const;   // the place itself, or in a folder that is one
};

// What the catalog keeps of a pack beside its rows, in its meta as library:<slug>, for the looks after the one that put
// it in.
struct PackRecord {
    std::vector<std::pair<std::string, std::string>> uids;   // its files with a uid, in the pack's order
    std::vector<std::string> demoted;                        // those whose uid an earlier file has
    std::vector<Value> problems;                             // the walk's first
    std::vector<std::string> unread;                         // files that could not be read
    static bool read(const std::string& text, PackRecord& out);
    std::string text() const;
};

// How many files have each uid.
using Uids = std::unordered_map<std::string, int>;

// Where a key is: a pack, a path in it, and the entry (-1 for the whole file).
struct Found {
    std::string slug, path;
    int entry = -1;
    int64_t id = 0;
};

// The names a bank gives its new patches (format.md 7.5): with the first free number of their kind, or none.
struct Numbering {
    bool on = false;
    std::map<std::string, std::set<int>> taken;   // the numbers in use, by kind
    std::string name(const std::string& kind, const std::string& name);
};

} // namespace lib

struct Library::Core {
    using Value = json::Value;
    explicit Core(LibraryConfig c);
    ~Core();

    LibraryConfig config;
    std::string registryKey;
    int opens = 0;

    // ---- the thread
    struct Job {
        Value request;
        std::function<void(Value)> answer;
        std::function<void()> then{};   // no request: the rest of one, back from the analysers' thread
    };
    std::thread thread;
    std::thread::id threadId;
    std::mutex m;
    std::condition_variable cv;
    std::deque<Job> jobs;
    std::atomic<bool> quit{false};                // written with m held; a look reads it as it goes
    std::mutex listenersLock;
    std::map<int, std::function<void(const Value&)>> listeners;
    int nextListener = 0;
    void run();
    void lookAround();                            // the library's own look
    void serveReads();
    std::chrono::steady_clock::time_point readsAgain;
    void giveWay();                               // between two files of a look: it ends there, or lets a read go first
    void post(Job job);
    void send(const Value& event);
    Value answer(const Value& request);

    // ---- the catalog and what a look finds (library_look.cpp)
    sqlite3* db = nullptr;
    bool ready = false;
    std::string openError;
    std::vector<lib::PackInfo> packs;
    std::map<std::string, size_t> bySlug;
    std::vector<Value> problems;
    std::vector<Value> walkProblems;              // those no pack's record has
    std::map<std::string, lib::PackRecord> records;   // as the catalog has them, by slug
    lib::Uids uids;                               // of every file of every pack, at the last look
    int64_t catalogVersion = -1;                  // another once another connection changed the catalog, and records with it
    CatalogRun lastPut;
    std::map<std::string, std::string> seen;      // each pack's stamp and what of it could not be read, at the last look
    std::set<std::string> others;                 // packs another process changed in the catalog, not told yet
    std::vector<std::vector<Value>> indexDocs;    // each source's index documents, parsed
    std::vector<std::string> rawExts;
    // ---- the catalog's file (library_catalog.cpp)
    bool openCatalog(std::string& err);
    int openCatalogAt(const std::string& file, std::string& err);
    bool openAnalysis(std::string& err);
    // The catalog looked through for damage beside the library's thread, which reads meanwhile: in a large one it takes
    // about a second. mendCatalog waits for that and makes what is damaged again; whatever writes calls it first.
    void checkCatalog();
    void mendCatalog();
    std::thread checking;
    bool brokenCatalog = false, brokenAnalysis = false;   // what it found, once it is joined
    bool begin(std::string* err = nullptr);
    bool catalogHeld = false;                     // another connection did not let go of it in this look
    bool tagsDue = false;                         // the user's tags are others than those in the catalog may be
    bool ownLook = false;                         // the library's own look goes on, not a request
    // { changed, problems }. Of a pack whose stamp changed, only the files that changed are read and put in again, those
    // a write names among them; the whole pack with force, or when more of it changed. One that mayStop ends
    // when the library closes: before the next pack or file it would read, or while a pack's rows go in, that pack
    // then left as the catalog had it. What it put in before is settled, and it throws Closing. The library's own
    // looks and a refresh may stop, never the look that follows a write.
    struct Closing {};
    Value look(bool force, const lib::Written& written = {}, bool mayStop = false);
    // The catalog after a write, of the files it names alone, the sources not walked: so it costs the same in a large
    // pack as in a small one. False, nothing changed, when a look has to do it: a pack or folder came or went, a file's
    // uid is another's too, or another process changed the catalog since the last look.
    bool follow(const lib::Written& written);
    bool lookStops = false;                       // the look under way mayStop
    bool lookEnds() const { return lookStops && quit; }
    void stopIfClosing() const {
        if (lookEnds()) throw Closing();
    }
    void walk(std::vector<lib::PackInfo>& out, std::vector<Value>& walkProblems);
    void walkFolder(lib::PackInfo& p, const lib::fs::path& dir, const std::string& rel, int depth, std::vector<Value>& walkProblems);
    void fileOf(lib::PackInfo& p, const std::string& path, const std::string& rel, const std::string& name);
    void stampOf(lib::PackInfo& p);
    CatalogPack columnsOf(const lib::PackInfo& p) const;
    CatalogPack rowsOf(const lib::PackInfo& p, lib::Uids& claimed, lib::PackRecord& record);
    void fileRows(const lib::PackInfo& p, const lib::FileInfo& f, lib::Uids& claimed, CatalogPack& cp, lib::PackRecord& record);
    bool putPack(const lib::PackInfo& p, const CatalogPack& cp, const lib::PackRecord& record, std::string& err);
    bool putFiles(const lib::PackInfo& p, const std::string& was, const std::set<std::string>& paths, lib::Uids& claimed);
    bool putRecord(const std::string& slug, const lib::PackRecord& record);
    void readRecords();
    void tellProblems();
    std::string seenOf(const lib::PackInfo& p) const;
    void putUserTags();                           // all of them
    void putUserTags(const std::set<std::string>& keys);
    void putUserTags(int64_t first, int64_t past);   // on new items
    void tagItems(int64_t first, int64_t past);
    bool freshState();
    const lib::PackInfo* packOf(const std::string& slug) const;
    const lib::PackInfo& packAt(const lib::Place& at, std::string& inPack) const;
    lib::fs::path absolute(int source, const std::string& path) const;
    std::string inSource(const lib::PackInfo& p, const std::string& path) const;
    std::vector<lib::Found> find(const std::string& key);
    lib::Found findOne(const std::string& key);   // not-found, ambiguous
    using ItemIds = std::map<std::string, std::unordered_map<std::string, int64_t>>;   // of packs' patches, by their paths
    lib::Found findItem(const Value& item, ItemIds* read = nullptr);   // { pack, path }; of many, each pack is read once
    std::vector<std::pair<int, std::string>> keysAt(const std::string& slug, const std::string& path);
    bool keyListed(const std::string& key);
    const Adapter* adapterForFile(const std::string& name, const std::vector<uint8_t>& bytes, Adapter::Sniffed* sniffed) const;
    const Adapter* adapterForSynth(const std::string& synth) const;
    // What loads an entry of these bytes, as the adapter of the synth or else of the file gives it; else the bytes.
    std::vector<uint8_t> loadOf(const std::string& name, const std::string& synth, const std::vector<uint8_t>& bytes, int entry) const;

    // ---- analysers (library_analyse.cpp)
    std::thread analysing;                        // calling them for one request
    std::deque<Job> analyses;                     // the requests after it
    std::deque<int64_t> waiting;                  // the items without an answer that waitingQuery finds, until something changes
    std::string waitingQuery;
    void analyse(Job job);
    void putAnswers(int64_t from, int64_t to);    // those kept, as tags of the items with these ids; their words are the caller's

    // ---- the state and the journal (library_writes.cpp)
    State state;
    std::string stateStamp;
    bool otherState = false;                      // another process wrote it, not told yet
    bool stateDamaged = false;                    // it is no state file: the next write puts it aside
    // Whether it was read: always, waiting for a program that holds it, or else when its stamp is another.
    bool readState(bool always);
    void writeState();
    std::vector<Value> journal;
    std::string journalText, journalStamp;        // its file, each entry a line, and that file's stamp
    void readJournal(bool always);
    void addToJournal(const Value& entry);
    int64_t nextJournalId() const;
    bool undone(int64_t id) const;                // an undo that is not undone itself undid it
    std::string summaryOf(const Value& entry) const;

    // ---- time and uids
    size_t randomAt = 0;
    int64_t nowMs() const;
    std::string today() const;
    std::string nowIso() const;
    // Now as a zip dates an entry (format.md 3.2): this machine's clock; UTC's under config.test, so the vectors' bytes
    // are the same on every machine.
    std::string zipNow() const;
    std::string newUid();

    // ---- requests (library_reads.cpp, library_writes.cpp)
    Value reads(const std::string& op, const Value& r, bool& handled);
    Value writes(const std::string& op, const Value& r, bool& handled);
    Value rowValue(const CatalogRow& row);
    Value tagsOf(const CatalogRow& row);                     // but the user's, and those the user hid
    void stateQuery(const Value* query, CatalogQuery& q);   // null or absent: no conditions but junk left out
    int markOf(const std::string& key) const;                // the user's colour mark, 0 for none
    bool junkOf(const std::string& key) const;
    // A file of a pack: on disk, in a pack file, or through the source's read; an exploded patch zipped, stored.
    bool fileBytes(const lib::PackInfo& p, const std::string& path, std::vector<uint8_t>& out, bool& folder);
    // The pack's cover (format.md 7.1), its file's name and bytes; false when it has none.
    bool coverOf(const lib::PackInfo& p, std::string& file, std::vector<uint8_t>& bytes);
    std::string fileOnDisk(const lib::PackInfo& p, const std::string& path) const;
    std::string dirOf(const lib::PackInfo& p) const;
    std::vector<int> historyOf(int source, const std::string& uid) const;   // the versions held, in order

    struct Tx;
    // not-found, read-only. A pack file a write goes inside is put in its work folder first (8.5), unless inside is false.
    const lib::PackInfo& writablePack(const std::string& slug, bool inside = true);
    Tx* writing = nullptr;                          // the write being made
    void rewalk(lib::PackInfo& p);                  // a folder pack's manifest, items.json, sections and files, read again
    // A .synpack (format.md 7.2): entries put under <id>/, with an index.json of the rows of shape's files, or of
    // indexed's rows when it is an index's pack, and pack.json from manifest (export, 8.5).
    std::vector<uint8_t> synpackBytes(lib::PackInfo shape, const lib::PackInfo* indexed, const Value& manifest, const std::string& id,
                                      std::vector<zip::Entry> entries);
    int sourceIndex(const std::string& id) const;
    lib::Numbering numberingOf(const lib::PackInfo& p) const;
    std::string uniqueIn(int source, const std::string& folder, const std::string& name) const;
    std::vector<lib::Found> targets(const Value& r);              // keys or items, whole files
    lib::Found target(const Value& r);                            // key or item, a whole file
    std::vector<uint8_t> ownUid(const std::vector<uint8_t>& bytes, const std::string& slug, const std::string& path);
    Value doSave(const Value& r, Tx& tx);
    std::string editOne(const lib::Found& f, const Value* set, const std::vector<std::string>& remove,
                        const std::vector<std::string>& addTags, const std::vector<std::string>& removeTags,
                        const std::string& ifContent, Tx& tx);
    Value doWrite(const std::string& op, const Value& r, Tx& tx);
    Value undoRedo(bool redo, Tx& tx);
    Value manage(const std::string& op, const Value& r, Tx& tx);   // library_manage.cpp; null when op is none of its
};

} // namespace synp
