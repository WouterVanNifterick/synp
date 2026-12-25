// SPDX-License-Identifier: MIT
// library_close - closing a library while it looks through its sources (spec/library.md, section 13): the look stops at
// the next file, what it put in the catalog stays, and the next open goes on from there.
//
//   synp_library_close <work folder>
//
// Two libraries, each in a folder of its own under the work folder:
//
//   files  The source's files are read through a function that takes 20 ms a file and counts what it is asked for: 3
//          files in the pack "a", 200 in "b", so a look of everything takes 4 seconds and one that stops is told from
//          it by the clock.
//   large  One pack of 100,000 items that an index describes, so no file is read: what takes time is taking its rows
//          out of the catalog and putting them in again when the index changed, some 2 seconds. That is measured
//          first, and a look stopped a quarter of the way must close in a third of it. It leaves the pack as the
//          catalog had it, which the test reads in the catalog itself (spec/catalog.md).
#include "synp/json.h"
#include "synp/library.h"
#include <sqlite3.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using synp::json::Value;
using Clock = std::chrono::steady_clock;

namespace {

int wrong = 0, checks = 0;

void check(bool ok, const std::string& what) {
    ++checks;
    if (ok) return;
    ++wrong;
    std::printf("WRONG %s\n", what.c_str());
}

int msSince(Clock::time_point t) { return (int)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count(); }

constexpr int kSmall = 3, kLarge = 200, kReadMs = 20;
constexpr int kStopsWithinMs = 1500;   // a look that went on would take the rest of 4,000
constexpr int kMany = 100000;

struct Reads {
    std::mutex lock;
    std::map<std::string, int> byName;
    std::atomic<int> all{0};
    int of(const std::string& name) {
        std::lock_guard<std::mutex> held(lock);
        const auto it = byName.find(name);
        return it == byName.end() ? 0 : it->second;
    }
};

std::string nameOf(const char* pack, int n) {
    char text[32];
    std::snprintf(text, sizeof text, "%s/%03d.syx", pack, n);
    return text;
}

synp::LibraryConfig configOf(const fs::path& work, const std::shared_ptr<Reads>& reads) {
    synp::LibraryConfig config;
    config.userData = (work / "files").u8string();
    config.watch = 0;
    synp::LibrarySource source;
    source.id = "lib";
    source.root = "library";
    for (int n = 0; n < kSmall; ++n) source.files.push_back(nameOf("a", n));
    for (int n = 0; n < kLarge; ++n) source.files.push_back(nameOf("b", n));
    source.read = [reads](const std::string& name, std::vector<uint8_t>& out) {
        if (name.find(".json") != std::string::npos) return false;   // the packs' own details, which these have none of
        std::this_thread::sleep_for(std::chrono::milliseconds(kReadMs));
        {
            std::lock_guard<std::mutex> held(reads->lock);
            ++reads->byName[name];
        }
        ++reads->all;
        // Made-up SysEx, each file's its own.
        out = {0xF0, 0x7D, (uint8_t)name[0], (uint8_t)(name[2] & 0x7F), (uint8_t)(name[3] & 0x7F), (uint8_t)(name[4] & 0x7F), 0xF7};
        return true;
    };
    config.sources.push_back(std::move(source));
    return config;
}

// The library of one pack, "big", of kMany files with an item each, named "<word> 00000" on: made-up, no file read.
synp::LibraryConfig largeConfig(const fs::path& work, const char* stamp, const char* word) {
    std::string text = std::string("{\"format\":\"synpack-index\",\"version\":1,\"stamp\":\"") + stamp +
                       "\",\"pack\":{\"schema\":2,\"id\":\"big\",\"title\":\"Big\",\"owner\":\"third-party\",\"items\":" +
                       std::to_string(kMany) + "},\"files\":[";
    char row[240];
    for (int k = 0; k < kMany; ++k) {
        std::snprintf(row, sizeof row, "%s[\"%05d.syx\",\"syx\",5,\"%064x\",null]", k ? "," : "", k, k + 1);
        text += row;
    }
    text += "],\"columns\":[\"key\",\"file\",\"entry\",\"parent\",\"section\",\"name\",\"kind\",\"synth\",\"category\","
            "\"categoryNative\",\"creators\",\"tags\",\"group\",\"variant\",\"primary\",\"program\",\"flags\",\"preview\","
            "\"generated\"],\"items\":[";
    for (int k = 0; k < kMany; ++k) {
        std::snprintf(row, sizeof row, "%s[\"h:%016x\",%d,null,null,\"\",\"%s %05d\",\"voice\",\"made-up\",[\"Brass\"],null,[],[],null,null,0,null,1,0,[]]",
                      k ? "," : "", k + 1, k, word, k);
        text += row;
    }
    text += "]}";
    synp::LibraryConfig config;
    config.userData = (work / "large").u8string();
    config.watch = 0;
    synp::LibrarySource source;
    source.id = "lib";
    source.root = "library";
    source.index.push_back(std::vector<uint8_t>(text.begin(), text.end()));
    config.sources.push_back(std::move(source));
    return config;
}

// What the catalog in a library's folder holds of the pack "big": its stamp, and how many items are named "<word> …".
struct InCatalog {
    std::string stamp;
    int named = -1, all = -1;
};

InCatalog readCatalog(const fs::path& userData, const char* word) {
    InCatalog out;
    std::error_code ec;
    for (auto& entry : fs::directory_iterator(userData, ec)) {
        const std::string name = entry.path().filename().u8string();
        if (name.rfind("catalog-", 0) != 0 || entry.path().extension() != ".sqlite") continue;
        sqlite3* db = nullptr;
        if (sqlite3_open_v2(entry.path().u8string().c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK) {
            auto one = [&](const std::string& sql, std::string* text) {
                sqlite3_stmt* s = nullptr;
                int n = -1;
                if (sqlite3_prepare_v2(db, sql.c_str(), -1, &s, nullptr) == SQLITE_OK && sqlite3_step(s) == SQLITE_ROW) {
                    if (text) *text = (const char*)sqlite3_column_text(s, 0);
                    else n = sqlite3_column_int(s, 0);
                }
                sqlite3_finalize(s);
                return n;
            };
            one("SELECT stamp FROM packs WHERE slug = 'lib/big'", &out.stamp);
            out.named = one(std::string("SELECT count(*) FROM items WHERE name LIKE '") + word + " %'", nullptr);
            out.all = one("SELECT count(*) FROM items", nullptr);
        }
        sqlite3_close(db);
    }
    return out;
}

bool waitFor(const std::function<bool()>& there, int ms) {
    const auto from = Clock::now();
    while (!there()) {
        if (msSince(from) > ms) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

Value request(const char* op, int id) {
    Value r = Value::object();
    r.set("id", Value::number(id));
    r.set("op", Value::string(op));
    return r;
}

// The search of everything, asked until it says the first look has ended. A read is answered between two packs of
// a look, so each answer comes when the pack being read is in.
Value searchWhenReady(synp::Library& lib, int ms) {
    const auto from = Clock::now();
    for (;;) {
        Value found = lib.callNow(request("search", 9));
        const Value* ok = found.get("ok");
        const Value* ready = ok ? ok->get("ready") : nullptr;
        if ((ready && ready->b) || msSince(from) > ms) return found;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

int totalOf(const Value& found) {
    const Value* ok = found.get("ok");
    const Value* ready = ok ? ok->get("ready") : nullptr;
    const Value* total = ok ? ok->get("total") : nullptr;
    return ready && ready->b && total ? (int)total->n : -1;
}

std::string codeOf(const Value& answer) {
    const Value* error = answer.get("error");
    const Value* code = error ? error->get("code") : nullptr;
    return code ? code->str() : "";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: synp_library_close <work folder>\n");
        return 2;
    }
    const fs::path work = fs::u8path(argv[1]);
    std::error_code ec;
    fs::remove_all(work, ec);
    fs::create_directories(work, ec);
    const auto reads = std::make_shared<Reads>();
    const synp::LibraryConfig config = configOf(work, reads);
    std::string err;

    // Closed while the first look reads the large pack.
    {
        auto lib = synp::Library::open(config, err);
        check(lib != nullptr, "the library opens: " + err);
        if (!lib) return 1;
        check(waitFor([&] { return reads->all >= kSmall + 5; }, 5000), "the first look reads the files");
        auto waited = std::make_shared<std::promise<Value>>();
        auto answered = waited->get_future();
        lib->call(request("refresh", 1), [waited](Value a) { waited->set_value(std::move(a)); });
        const auto from = Clock::now();
        lib.reset();
        const int took = msSince(from);
        const int atClose = reads->all;
        check(took < kStopsWithinMs, "closing stops the first look: it took " + std::to_string(took) + " ms");
        check(atClose < kSmall + kLarge, "the look did not read every file first: " + std::to_string(atClose));
        check(answered.wait_for(std::chrono::seconds(0)) == std::future_status::ready && codeOf(answered.get()) == "closed",
              "a request that waited is answered closed");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        check(reads->all == atClose, "nothing is read after the close");
    }

    // The next open goes on: the pack that was put in is not read again, the other is read from its start.
    {
        const int before = reads->all;
        auto lib = synp::Library::open(config, err);
        check(lib != nullptr, "the library opens again: " + err);
        if (!lib) return 1;
        const Value found = searchWhenReady(*lib, 60000);
        check(reads->all - before == kLarge, "the second look reads the large pack and no more: " + std::to_string(reads->all - before));
        bool once = true;
        for (int n = 0; n < kSmall; ++n) once = once && reads->of(nameOf("a", n)) == 1;
        check(once, "the small pack's files were read once, by the first look");
        check(totalOf(found) == kSmall + kLarge, "the second open's look ends with every file listed: " + synp::json::stringify(found, 0).substr(0, 200));

        // A tag of the user's on a file of the small pack, which the refresh below puts in again before it is stopped.
        Value inSmall = request("search", 5);
        Value query = Value::object();
        query.set("pack", Value::string("lib/a"));
        inSmall.set("query", query);
        const Value small = lib->callNow(inSmall);
        const Value* rows = small.get("ok") ? small.get("ok")->get("rows") : nullptr;
        const std::string key = rows && !rows->items.empty() && rows->items[0].get("key") ? rows->items[0].get("key")->str() : "";
        check(!key.empty(), "the small pack's files are found by their pack: " + synp::json::stringify(small, 0).substr(0, 200));
        Value tag = request("tag", 6);
        tag.set("keys", Value::strings({key}));
        tag.set("add", Value::strings({"gig"}));
        check(lib->callNow(tag).get("ok") != nullptr, "a file takes a tag");

        // Closed while a refresh the app asked for reads everything again.
        const int atRefresh = reads->all;
        auto waited = std::make_shared<std::promise<Value>>();
        auto answered = waited->get_future();
        Value refresh = request("refresh", 3);
        refresh.set("force", Value::boolean(true));
        lib->call(refresh, [waited](Value a) { waited->set_value(std::move(a)); });
        check(waitFor([&] { return reads->all >= atRefresh + kSmall + 5; }, 5000), "the refresh reads the small pack again and goes on");
        const auto from = Clock::now();
        lib.reset();
        const int took = msSince(from);
        check(took < kStopsWithinMs, "closing stops a refresh: it took " + std::to_string(took) + " ms");
        check(answered.wait_for(std::chrono::seconds(0)) == std::future_status::ready && codeOf(answered.get()) == "closed",
              "the refresh that was stopped is answered closed");
    }

    // What the stopped refresh left is a catalog the next open reads: every file listed, and the tag on its file still.
    {
        auto lib = synp::Library::open(config, err);
        check(lib != nullptr, "the library opens a third time: " + err);
        if (!lib) return 1;
        const Value found = searchWhenReady(*lib, 60000);
        check(totalOf(found) == kSmall + kLarge, "every file is listed after a stopped refresh: " + synp::json::stringify(found, 0).substr(0, 200));
        // By the catalog's own tag rows (a query's tags), which a pack put in again loses until the user's are put back.
        Value tagged = request("search", 7);
        Value query = Value::object();
        query.set("tags", Value::strings({"gig"}));
        tagged.set("query", query);
        const Value gig = lib->callNow(tagged);
        check(totalOf(gig) == 1, "the tag is on the file the stopped refresh put in again: " + synp::json::stringify(gig, 0).substr(0, 200));
    }

    // A large pack whose index changed: the look is stopped while it takes the pack's rows out and puts them in.
    {
        const fs::path userData = work / "large";
        // The library opened with the pack's index as stamp says, every item named by word, until its look ends:
        // how long that took, and what the catalog then holds.
        auto wholeLook = [&](const char* stamp, const char* word, int& took, InCatalog& holds) {
            const auto from = Clock::now();
            auto lib = synp::Library::open(largeConfig(work, stamp, word), err);
            check(lib != nullptr, std::string("the large library opens, ") + stamp + ": " + err);
            if (!lib) return false;
            const Value found = searchWhenReady(*lib, 300000);
            took = msSince(from);
            check(totalOf(found) == kMany, std::string("the large pack is listed, ") + stamp + ": " + synp::json::stringify(found, 0).substr(0, 200));
            lib.reset();
            holds = readCatalog(userData, word);
            check(!holds.stamp.empty() && holds.named == kMany && holds.all == kMany,
                  std::string("the catalog holds the pack by its index, ") + stamp + ": " + std::to_string(holds.named) + " of " + std::to_string(holds.all));
            return true;
        };
        int whole = 0;
        InCatalog first, second, third;
        if (!wholeLook("big-1", "Sound", whole, first)) return 1;
        if (!wholeLook("big-2", "Tone", whole, second)) return 1;
        check(second.stamp != first.stamp, "the pack's stamp follows its index");
        check(whole >= 600, "putting the large pack in again takes long enough to tell by the clock: " + std::to_string(whole) + " ms");
        int took = 0;
        {
            auto lib = synp::Library::open(largeConfig(work, "big-3", "Chime"), err);
            check(lib != nullptr, "the large library opens with its index changed: " + err);
            if (!lib) return 1;
            std::this_thread::sleep_for(std::chrono::milliseconds(whole / 4));
            const auto from = Clock::now();
            lib.reset();
            took = msSince(from);
            check(took < whole / 3, "closing stops a look that is putting a large pack in: it took " + std::to_string(took) + " ms of the " +
                                        std::to_string(whole) + " the look takes");
        }
        const InCatalog stopped = readCatalog(userData, "Tone");
        check(stopped.stamp == second.stamp && stopped.named == kMany && stopped.all == kMany,
              "the pack that was going in is as the catalog had it: " + std::to_string(stopped.named) + " of " + std::to_string(stopped.all));
        int again = 0;
        if (!wholeLook("big-3", "Chime", again, third)) return 1;
        check(third.stamp != second.stamp, "the next look puts the pack in by its new index");
        std::printf("the large pack: put in again in %d ms, closed in %d ms a quarter of the way\n", whole, took);
    }

    std::printf("library close: %d checks, %d wrong\n", checks, wrong);
    return wrong ? 1 : 0;
}
