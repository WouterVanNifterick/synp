// SPDX-License-Identifier: MIT
// library_same - a catalog kept current is the catalog made afresh (spec/library.md, section 5). Writes of every kind
// and changes of another program's, often with writes before the library looks at them, go at random to one library;
// after each, its catalog must hold row for row, tag for tag and word for word what a new library finds in the same
// files. Only the ids may differ, not their order.
//
//   synp_library_same <work folder> [<runs> [<steps> [<first run>]]]
#include "synp/catalog.h"
#include "synp/json.h"
#include "synp/library.h"
#include "synp/synp.h"
#include <sqlite3.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using synp::json::Value;

namespace {

Value str(const std::string& s) { return Value::string(s); }

Value object(std::vector<std::pair<std::string, Value>> members) {
    Value v = Value::object();
    for (auto& m : members) v.set(m.first, m.second);
    return v;
}

// Messages F0 7D <kind> <n> F7: one is a voice, several are a bank of them.
class Messages : public synp::Adapter {
public:
    std::string id() const override { return "messages"; }
    std::string version() const override { return "1"; }
    std::vector<std::string> synths() const override { return {"Made Up"}; }
    bool sniff(const std::string&, const std::vector<uint8_t>& bytes, Sniffed& out) const override {
        if (bytes.size() < 5 || bytes[0] != 0xF0 || bytes[1] != 0x7D) return false;
        out = {bytes.size() > 5 ? "bank" : "voice", "Made Up"};
        return true;
    }
    bool contents(const std::vector<uint8_t>& bytes, std::vector<Item>& out) const override {
        for (size_t at = 0; at + 5 <= bytes.size(); at += 5) {
            Item it;
            it.name = "Voice " + std::to_string(bytes[at + 3]);
            it.kind = bytes[at + 2] ? "effect" : "voice";
            it.synth = "Made Up";
            it.generated = {"feature:n" + std::to_string(bytes[at + 3] % 3)};
            it.bytes.assign(bytes.begin() + (std::ptrdiff_t)at, bytes.begin() + (std::ptrdiff_t)at + 5);
            out.push_back(std::move(it));
        }
        return !out.empty();
    }
};

// The rows of every table of a catalog as text, each pack's together under its slug, ids as places in the pack.
std::vector<std::string> rowsOf(const fs::path& file) {
    std::vector<std::string> out;
    sqlite3* db = nullptr;
    sqlite3_open_v2(file.u8string().c_str(), &db, SQLITE_OPEN_READONLY, nullptr);
    auto rows = [&](const std::string& sql) {
        sqlite3_stmt* s = nullptr;
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &s, nullptr) != SQLITE_OK) out.push_back(std::string("WRONG ") + sqlite3_errmsg(db));
        else
            while (sqlite3_step(s) == SQLITE_ROW) {
                std::string line;
                for (int k = 0; k < sqlite3_column_count(s); ++k) {
                    const unsigned char* t = sqlite3_column_text(s, k);
                    line += (k ? "|" : "") + (t ? std::string((const char*)t) : "-");
                }
                out.push_back(line);
            }
        sqlite3_finalize(s);
    };
    const std::string at = "CREATE TEMP TABLE ";
    sqlite3_exec(db, (at + "f AS SELECT f.id AS id, p.slug || ' file ' || row_number() OVER (PARTITION BY pack ORDER BY f.id) AS at FROM files f JOIN packs p ON p.id = f.pack;" +
                      at + "i AS SELECT i.id AS id, p.slug || ' item ' || row_number() OVER (PARTITION BY pack ORDER BY i.id) AS at FROM items i JOIN packs p ON p.id = i.pack;" +
                      "CREATE INDEX temp.fi ON f (id); CREATE INDEX temp.ii ON i (id);" +
                      "CREATE VIRTUAL TABLE temp.w USING fts5vocab('main', 'items_fts', 'instance');" +
                      "CREATE VIRTUAL TABLE temp.g USING fts5vocab('main', 'items_grams', 'instance');").c_str(), nullptr, nullptr, nullptr);
    rows("SELECT slug, uid, root, path, title, vendor, owner, status, category, image, flags, items, writable, stamp, json FROM packs ORDER BY slug");
    rows("SELECT n.at, path, section, format, size, hash, content, f.id / 16777216 = pack FROM files f JOIN temp.f n ON n.id = f.id ORDER BY n.at");
    rows("SELECT n.at, i.key, (SELECT at FROM temp.f x WHERE x.id = i.file), entry, (SELECT at FROM temp.i x WHERE x.id = i.parent), "
         "(SELECT at FROM temp.i x WHERE x.id = i.head), variants, name, kind, synth, category, category_native, creators, grp, variant, "
         "is_primary, program, flags, preview, part, content, payload, i.id / 16777216 = i.pack FROM items i JOIN temp.i n ON n.id = i.id ORDER BY n.at");
    rows("SELECT coalesce(n.at, 'none'), source, key, value FROM tags t LEFT JOIN temp.i n ON n.id = t.item ORDER BY n.at, source, t.rowid");
    rows("SELECT DISTINCT coalesce(n.at, 'none') AS at, term FROM temp.w LEFT JOIN temp.i n ON n.id = doc ORDER BY at, term");
    rows("SELECT coalesce(n.at, 'none') AS at, offset, term FROM temp.g LEFT JOIN temp.i n ON n.id = doc ORDER BY at, offset, term");
    rows("SELECT key, value FROM meta WHERE key LIKE 'library:%' ORDER BY key");
    sqlite3_close(db);
    return out;
}

struct Run {
    fs::path work;
    std::mt19937 random;
    synp::LibraryConfig config;
    std::shared_ptr<synp::Library> lib;
    int made = 0, refused = 0;

    int below(int n) { return (int)(random() % (unsigned)n); }
    bool chance(int percent) { return below(100) < percent; }
    template <class T> const T& one(const std::vector<T>& of) { return of[(size_t)below((int)of.size())]; }

    Value ask(const Value& r) { return lib->callNow(r); }

    std::vector<uint8_t> message(int kind, int n) { return {0xF0, 0x7D, (uint8_t)kind, (uint8_t)n, 0xF7}; }

    std::string name() {
        static const std::vector<std::string> names = {"Pad", "Bass", "Lead 2", "lead 10", "Zither", "\xC3\x89toile", "a", "001 First", "Keys"};
        return one(names);
    }
    std::string section() { return one(std::vector<std::string>{"", "", "", "Basses", "Pads/Warm", "zz"}); }

    Value meta() {
        Value m = object({{"name", str(name())}, {"kind", str(one(std::vector<std::string>{"voice", "voice", "effect"}))}});
        if (chance(40)) m.set("group", str(one(std::vector<std::string>{"g1", "g2"})));
        if (chance(20)) m.set("primary", Value::boolean(true));
        if (chance(50)) m.set("tags", Value::array({str("dark"), str("mood:" + name())}));
        if (chance(30)) m.set("creators", Value::array({str("Somebody " + name())}));
        if (chance(30)) m.set("synth", str("Made Up"));
        if (chance(15)) m.set("contents", Value::array({object({{"name", str("Part")}, {"part", Value::number(1)}}), object({{"name", str("Other")}})}));
        return m;
    }

    // Every item as { pack, path, key }, whole files only.
    std::vector<Value> items() {
        std::vector<Value> out;
        const Value a = ask(object({{"op", str("search")}, {"query", Value::object()}, {"fold", Value::boolean(false)}, {"limit", Value::number(10000)}}));
        if (const Value* ok = a.get("ok"))
            for (auto& r : ok->get("rows")->items)
                if (!r.get("entry") || r.get("entry")->type == Value::Null) out.push_back(r);
        return out;
    }
    std::vector<std::string> packs() {
        std::vector<std::string> out;
        const Value a = ask(object({{"op", str("packs")}}));
        for (auto& p : a.get("ok")->get("packs")->items) out.push_back(p.get("slug")->str());
        return out;
    }
    Value where(const Value& row) { return object({{"pack", *row.get("pack")}, {"path", *row.get("file")}}); }

    Value write(bool inBatch = false) {
        const std::vector<Value> all = items();
        const std::vector<std::string> in = packs();
        const std::string pack = in.empty() ? "user" : one(in);
        const int what = all.empty() ? 0 : below(inBatch ? 72 : 100);
        if (what < 22) {
            Value r = object({{"op", str("save")}, {"pack", str(pack)}, {"section", str(section())}, {"meta", meta()},
                              {"payloads", Value::array({object({{"file", str(synp::kSysex)}, {"type", str("sysex")}, {"bytes", Value::binary(message(0, below(128)))}})})}});
            if (!all.empty() && chance(40)) {
                r.erase("pack");
                r.erase("section");
                r.set("item", where(one(all)));
                if (chance(20)) r.set("path", str("moved " + std::to_string(++made) + ".synp"));
            }
            return r;
        }
        const Value& row = one(all);
        const Value item = where(row), list = Value::array({item});
        const Value to = object({{"pack", str(pack)}, {"section", str(section())}});
        if (what < 32) return object({{"op", str("editPatch")}, {"item", item}, {"set", meta()}});
        if (what < 35) return object({{"op", str("editPatch")}, {"item", item}, {"set", Value::object()}, {"remove", Value::strings({"group", "tags"})}});
        if (what < 42) return object({{"op", str("remove")}, {"items", list}});
        if (what < 48) return object({{"op", str("move")}, {"items", list}, {"to", to}});
        if (what < 53) return object({{"op", str("copy")}, {"items", list}, {"to", to}});
        if (what < 56) return object({{"op", str("duplicate")}, {"items", list}});
        if (what < 62) {
            std::vector<uint8_t> bytes;
            for (int k = below(3) * 2 + 1; k > 0; --k)
                for (uint8_t b : message(below(2), below(6))) bytes.push_back(b);
            return object({{"op", str("put")}, {"pack", str(pack)}, {"section", str(section())},
                           {"files", Value::array({object({{"path", str(name() + ".syx")}, {"bytes", Value::binary(bytes)}})})}});
        }
        if (what < 65) return object({{"op", str("describe")}, {"pack", item.get("pack") ? *item.get("pack") : Value()}, {"path", *item.get("path")},
                                      {"item", object({{"name", str("Said " + name())}})}});
        const Value keys = Value::array({*row.get("key")});
        if (what < 68) return object({{"op", str("star")}, {"keys", keys}, {"on", Value::boolean(chance(70))}});
        if (what < 72) return object({{"op", str("tag")}, {"keys", keys}, {"add", Value::array({str("mine:" + name())})}});
        if (what < 75) return object({{"op", str("tag")}, {"keys", keys}, {"remove", Value::array({str("mine:Pad"), str("mine:a")})}});
        if (what < 83) return object({{"op", str("undo")}});
        if (what < 86) return object({{"op", str("redo")}});
        if (what < 88) return object({{"op", str("createSection")}, {"pack", str(pack)}, {"path", str("New " + name())}});
        if (what < 90) return object({{"op", str("renameSection")}, {"pack", str(pack)}, {"path", str("Basses")}, {"to", str("Low " + name())}});
        if (what < 91) return object({{"op", str("removeSection")}, {"pack", str(pack)}, {"path", str("Basses")}});
        if (what < 92) return object({{"op", str("createPack")}, {"source", str("user")}, {"id", str("made-" + std::to_string(++made))}});
        if (what < 93) return object({{"op", str("renamePack")}, {"pack", str(pack)}, {"id", str("named-" + std::to_string(++made))}});
        if (what < 94) return object({{"op", str("copyPack")}, {"pack", str(pack)}, {"source", str("user")}, {"id", str("copy-" + std::to_string(++made))}});
        Value several = Value::array();
        for (int k = 2 + below(3); k > 0; --k) several.items.push_back(write(true));
        return object({{"op", str("batch")}, {"requests", several}});
    }

    // The user's tags as another program writes them, which has a catalog of its own.
    std::string tagOutside() {
        const fs::path file = work / "data" / "library-state.json";
        std::ifstream in(file, std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(in), {}};
        in.close();
        const std::vector<Value> all = items();
        Value state;
        if (all.empty() || !synp::json::parse(text, state)) return "";
        const std::string key = one(all).get("key")->str();
        Value tagged = *state.get("items"), item = tagged.get(key) ? *tagged.get(key) : Value::object();
        item.set("tags", Value::array({str("theirs:" + name())}));
        tagged.set(key, item);
        state.set("items", tagged);
        std::ofstream(file, std::ios::binary) << synp::json::stringify(state, 2);
        return "tagged " + key + "; ";
    }

    // What another program does to the files.
    std::string meddle() {
        std::vector<fs::path> files;
        std::vector<fs::path> dirs = {work / "user"};
        for (auto it = fs::recursive_directory_iterator(work / "user"); it != fs::recursive_directory_iterator(); ++it) {
            if (it->path().filename().u8string()[0] == '.') {
                it.disable_recursion_pending();
                continue;
            }
            if (it->is_directory()) dirs.push_back(it->path());
            else files.push_back(it->path());
        }
        std::error_code ec;
        std::string did;
        if (chance(15)) did += tagOutside();
        for (int k = 1 + below(3); k > 0; --k) {
            if (chance(25)) {
                // What no folder's listing shows: an exploded patch, and what a pack says of itself and its files.
                const fs::path pack = work / "user" / one(std::vector<std::string>{"one", "two"});
                fs::create_directories(pack);
                fs::path file;
                if (const int what = below(3); what == 0) {
                    const fs::path patch = one(std::vector<fs::path>{work / "user", pack}) / fs::u8path(name() + " e.synp");
                    fs::create_directories(patch);
                    std::ofstream(file = patch / "meta.json", std::ios::binary)
                        << "{\"format\":\"synp\",\"version\":1,\"name\":\"" << name() << " " << below(999) << "\"}";
                } else if (what == 1) {
                    std::ofstream(file = pack / "items.json", std::ios::binary)
                        << "{\"" << (files.empty() ? "a.syx" : one(files).filename().u8string()) << "\":{\"name\":\"Said " << below(999) << "\"}}";
                } else {
                    std::ofstream(file = pack / "pack.json", std::ios::binary)
                        << "{\"schema\":2,\"id\":\"" << pack.filename().u8string() << "\",\"title\":\"" << name() << "\",\"vendor\":\"Vendor " << below(999)
                        << "\",\"flags\":[" << (chance(50) ? "\"demo\"" : "") << "]}";
                }
                did += "wrote " + file.u8string() + "; ";
                continue;
            }
            const fs::path into = one(dirs) / fs::u8path(name() + (chance(70) ? " x" : "") + (chance(60) ? ".synp" : ".syx"));
            const int what = files.empty() ? 1 : below(4);
            const fs::path from = files.empty() ? fs::path() : one(files);
            if (what == 0) {
                fs::remove(from, ec);
                did += "deleted " + from.u8string() + "; ";
            } else if (what == 1) {
                std::ofstream(into, std::ios::binary) << "\xF0\x7D" << '\0' << (char)below(6) << "\xF7";
                did += "wrote " + into.u8string() + "; ";
            } else {
                const fs::path copy = into.parent_path() / fs::u8path(into.stem().u8string() + from.extension().u8string());
                if (what == 2) fs::copy_file(from, copy, fs::copy_options::overwrite_existing, ec);
                else if (from.filename() != "pack.json" && from.filename() != "items.json") fs::rename(from, copy, ec);
                did += (what == 2 ? "copied " : "moved ") + from.u8string() + " to " + copy.u8string() + "; ";
            }
        }
        return did;
    }
};

} // namespace

// A patch saved between two that were saved one after the other goes in alone: the others keep their ids. When there is
// no room the whole pack goes in again, which takes seconds in a large one.
bool goesBetween(const fs::path& work) {
    std::error_code ec;
    fs::remove_all(work, ec);
    fs::create_directories(work / "user" / "one");
    synp::LibraryConfig config;
    config.userData = (work / "data").u8string();
    config.watch = 0;
    synp::LibrarySource source;
    source.id = "user";
    source.path = (work / "user").u8string();
    source.writable = true;
    config.sources = {source};
    std::string err;
    const auto lib = synp::Library::open(config, err);
    if (!lib) return false;
    const auto save = [&](const std::string& name) {
        lib->callNow(object({{"op", str("save")}, {"pack", str("user/one")}, {"path", str(name + ".synp")}, {"meta", object({{"name", str(name)}, {"kind", str("voice")}})}}));
    };
    const auto ids = [&] {
        std::map<std::string, double> out;
        const Value a = lib->callNow(object({{"op", str("search")}, {"query", Value::object()}}));
        if (const Value* ok = a.get("ok"))
            for (auto& r : ok->get("rows")->items) out[r.get("name")->str()] = r.get("id")->n;
        return out;
    };
    lib->callNow(object({{"op", str("refresh")}}));
    for (const char* name : {"a", "m1", "m2", "m3", "z"}) save(name);
    const auto before = ids();
    save("m1b");
    auto after = ids();
    const bool in = after.erase("m1b") == 1;
    return in && before.size() == 5 && before == after;
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const int runs = argc > 2 ? std::atoi(argv[2]) : 4, steps = argc > 3 ? std::atoi(argv[3]) : 60, from = argc > 4 ? std::atoi(argv[4]) : 1;
    if (!goesBetween(fs::absolute(argv[1]) / "between")) {
        std::printf("FAIL a patch between two others: the whole pack went in again\n");
        return 1;
    }
    const std::string catalog = "catalog-" + std::to_string(synp::kCatalogSchema) + ".sqlite";
    for (int n = from; n < from + runs; ++n) {
        Run run;
        run.work = fs::absolute(argv[1]) / std::to_string(n);
        run.random.seed((unsigned)n);
        std::error_code ec;
        fs::remove_all(run.work, ec);
        fs::create_directories(run.work / "user" / "one" / "Basses");
        fs::create_directories(run.work / "user" / "two");
        run.config.userData = (run.work / "data").u8string();
        run.config.watch = 0;
        run.config.adapters = {std::make_shared<Messages>()};
        run.config.analysers = {{"length", "1", [](const synp::AnalyserItem& i) { return std::vector<std::string>{std::to_string(i.loads.size())}; }}};
        synp::LibrarySource source;
        source.id = "user";
        source.path = (run.work / "user").u8string();
        source.writable = true;
        run.config.sources = {source};
        std::string err;
        run.lib = synp::Library::open(run.config, err);
        if (!run.lib) return 1;
        run.ask(object({{"op", str("refresh")}}));
        for (int step = 0; step < steps; ++step) {
            std::string did;
            if (run.chance(25)) {
                did = run.meddle();
                for (int k = run.below(3); k > 0; --k) {   // the library's own writes before its next look
                    const Value r = run.write();
                    run.ask(r);
                    did += synp::json::stringify(synp::json::textForm(r), 0) + "; ";
                }
                run.ask(object({{"op", str("refresh")}}));
            } else {
                const Value r = run.write();
                const Value a = run.ask(r);
                did = synp::json::stringify(synp::json::textForm(r), 0);
                if (const Value* e = a.get("error")) {
                    ++run.refused;
                    did += " " + e->get("code")->str() + " " + e->get("message")->str();
                }
            }
            if (run.chance(10)) run.ask(object({{"op", str("analyse")}, {"limit", Value::number(3)}}));
            // The same files, state and answers under a library of its own.
            synp::LibraryConfig fresh = run.config;
            fresh.userData = (run.work / "fresh").u8string();
            fs::remove_all(run.work / "fresh", ec);
            fs::create_directories(run.work / "fresh");
            fs::copy_file(run.work / "data" / "library-state.json", run.work / "fresh" / "library-state.json", ec);
            fs::copy_file(run.work / "data" / "analysis.sqlite", run.work / "fresh" / "analysis.sqlite", ec);
            fs::copy_file(run.work / "data" / "analysis.sqlite-wal", run.work / "fresh" / "analysis.sqlite-wal", ec);
            auto other = synp::Library::open(fresh, err);
            if (!other) return 1;
            other->callNow(object({{"op", str("refresh")}}));
            auto problems = [](synp::Library& l) {
                const Value a = l.callNow(object({{"op", str("packs")}}));
                return synp::json::stringify(*a.get("ok")->get("problems"), 0);
            };
            std::vector<std::string> is = rowsOf(run.work / "data" / catalog), must = rowsOf(run.work / "fresh" / catalog);
            is.push_back(problems(*run.lib));
            must.push_back(problems(*other));
            if (is != must) {
                std::printf("WRONG run %d step %d: %s\n", n, step, did.c_str());
                int shown = 0;
                for (size_t k = 0; k < std::max(is.size(), must.size()) && shown < 12; ++k) {
                    const std::string a = k < is.size() ? is[k] : "nothing", b = k < must.size() ? must[k] : "nothing";
                    if (a != b && ++shown) std::printf("  is   %s\n  must %s\n", a.c_str(), b.c_str());
                }
                return 1;
            }
        }
        std::printf("run %d: %d steps, %d refused\n", n, steps, run.refused);
        run.lib.reset();
        fs::remove_all(run.work, ec);
    }
    return 0;
}
