// SPDX-License-Identifier: MIT
// synp/library.h - the library an app opens and talks to (spec/library.md): it finds the packs in the folders an app
// gives it, keeps the catalog current, keeps the user's state, and makes every change to the files, through requests
// and answers that are json::Values. Bytes in them are Bytes values as they are; the JSON text form, with base64, is
// for the command line and for bridges (json::textForm and json::bytesForm turn one into the other).
//
// The library has its own thread, on which it answers, reads the sources, calls the adapters and a source's read, and
// sends events. One userData is one library in a process: a second open gives the one already open, counted.
#pragma once
#include "synp/json.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace synp {

// A payload of a patch with its bytes (format.md, 3.1): what save takes and an adapter works on.
struct PayloadBytes {
    std::string file, type;
    std::vector<std::string> holds;
    std::vector<uint8_t> bytes;
};

// What an app knows about one synth's data (spec/library.md, 11.1). Every call is optional: one an adapter does not
// give answers false. An adapter is the app's code, under the app's licence; synp holds only this interface.
class Adapter {
public:
    virtual ~Adapter() = default;
    virtual std::string id() const = 0;
    virtual std::string version() const = 0;        // changes when what it reads changes
    virtual std::vector<std::string> synths() const { return {}; }       // the synths whose patches it knows
    virtual std::vector<std::string> extensions() const { return {}; }   // the raw extensions it reads, lower case

    struct Sniffed {
        std::string kind, synth;
    };
    // Whether it reads a file, by its name and bytes, and what the file is.
    virtual bool sniff(const std::string& name, const std::vector<uint8_t>& bytes, Sniffed& out) const {
        (void)name, (void)bytes, (void)out;
        return false;
    }
    struct Item {
        std::string name, kind, synth;
        std::vector<std::string> category;
        std::string categoryNative;
        int program = -1;
        std::vector<std::string> generated;   // generated tags read from its data (format.md, section 5): feature:fseq
        std::vector<uint8_t> bytes;   // what its h: key hashes
        std::vector<uint8_t> loads;   // what loads it, where that is more: a performance with its dump's voices
    };
    // The items of a raw file, or of a patch's SysEx.
    virtual bool contents(const std::vector<uint8_t>& bytes, std::vector<Item>& out) const {
        (void)bytes, (void)out;
        return false;
    }
    // A patch's SysEx split into the files of format.md 3.1, each with what it holds.
    virtual bool split(const std::vector<uint8_t>& sysex, std::vector<PayloadBytes>& out) const {
        (void)sysex, (void)out;
        return false;
    }
    // The name and category written into the payloads; name and category then say what was written.
    virtual bool apply(std::vector<PayloadBytes>& payloads, std::string& name, std::vector<std::string>& category) const {
        (void)payloads, (void)name, (void)category;
        return false;
    }
    struct Param {
        std::string path, label;
        double value = 0;
        std::string display;
    };
    virtual bool params(const PayloadBytes& payload, std::vector<Param>& out) const {
        (void)payload, (void)out;
        return false;
    }
    virtual bool toBank(const std::vector<PayloadBytes>& payloads, std::vector<uint8_t>& out) const {
        (void)payloads, (void)out;
        return false;
    }
};

// An item as an analyser gets it.
struct AnalyserItem {
    struct Load {
        std::string type;             // a payload's type (format.md, 3.1), or a raw file's extension
        std::vector<uint8_t> bytes;
    };
    std::string key, kind, synth;
    std::vector<Load> loads;
};

// What works out one tag key's values for an item, by playing it or in any other way (spec/library.md, 11.2). values is
// called on a thread of the library's own.
struct Analyser {
    std::string key;       // "character"
    std::string version;   // another when it would answer otherwise
    std::function<std::vector<std::string>(const AnalyserItem&)> values;
};

// A folder of packs, or packs an app describes (spec/library.md, section 2).
struct LibrarySource {
    std::string id, label;
    std::string path;                       // its folder; "" for a source described by index and files alone
    std::string root = "user";              // packs, added, library or user
    bool writable = false;
    std::string layout = "packs";           // packs: each folder and pack file a pack; pack: the folder one pack
    std::vector<std::string> reserved;      // folders listed read-only, never written, no new pack's name
    std::vector<std::string> ignore;        // names at its top not listed
    bool hasPrefix = false;                 // else the prefix is "<id>/"
    std::string prefix;
    std::vector<std::vector<uint8_t>> index;   // index.json documents describing its packs
    std::vector<std::string> files;         // with no path: its files' names, read through read
    // A file of it that is not on disk: one files names, by that name; one of an index's pack, by the index's path.
    std::function<bool(const std::string& name, std::vector<uint8_t>& out)> read;
};

struct LibraryConfig {
    std::string userData;                   // the library's own folder, on a local disk
    std::string builder;                    // the catalog's builder
    int history = 20;                       // earlier versions kept of a patch
    int journal = 500;                      // journal entries kept
    int watch = 1000;                       // ms between looks at the sources; 0 never
    std::vector<std::string> raw = {"syx"};
    std::vector<LibrarySource> sources;
    std::vector<std::shared_ptr<const Adapter>> adapters;
    std::vector<Analyser> analysers;
    // For conformance only: the clock stays at testNow, and uids' random parts take testRandom's bytes in turn.
    bool test = false;
    int64_t testNow = 0;
    std::vector<uint8_t> testRandom;

    // The command line's JSON config. Its relative paths (userData, a source's path, index and read folder) are read
    // from base, the config file's folder. A source's read is a folder there, its files read by their names in it.
    static bool fromJson(const json::Value& v, const std::string& base, LibraryConfig& out, std::string& err);
};

class Library {
public:
    // The library for config.userData: the one this process has open already, or a new one, which looks through its
    // sources on its own thread. Relative paths in config are taken from the working directory as it is now. Null,
    // with err saying why, when userData is missing or cannot be made.
    static std::shared_ptr<Library> open(const LibraryConfig& config, std::string& err);
    // Lets go of this open; the last one closes the library, answering what still waits "closed". It waits for the
    // request being answered and for the file a look is reading, not for the rest of the look: a look ends there, a
    // pack whose rows were going into the catalog left as it was.
    ~Library();
    Library(const Library&) = delete;
    Library& operator=(const Library&) = delete;

    // A request answered on the library's thread, in the order requests came.
    void call(json::Value request, std::function<void(json::Value)> answer);
    // A request answered, waiting for it. Never on the library's own thread (from an answer or an event): that
    // answers an error at once rather than wait for itself.
    json::Value callNow(json::Value request);
    // Where this open's events go, on the library's thread; replaces the one before.
    void onEvent(std::function<void(const json::Value&)> listener);

    struct Core;

private:
    explicit Library(std::shared_ptr<Core> core);
    std::shared_ptr<Core> core_;
    int listener_ = -1;
};

} // namespace synp
