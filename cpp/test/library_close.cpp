// SPDX-License-Identifier: MIT
// library_close - closing a library while it looks through its sources (spec/library.md, section 13): the look stops at
// the next file, what it put in the catalog stays, and the next open goes on from there.
//
//   synp_library_close <work folder>
//
// The source's files are read through a function that takes 20 ms a file and counts what it is asked for: 3 files in
// the pack "a", 200 in "b", so a look of everything takes 4 seconds and one that stops is told from it by the clock.
#include "synp/json.h"
#include "synp/library.h"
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
    config.userData = (work / "library").u8string();
    config.watch = 0;
    synp::LibrarySource source;
    source.id = "lib";
    source.root = "library";
    for (int n = 0; n < kSmall; ++n) source.files.push_back(nameOf("a", n));
    for (int n = 0; n < kLarge; ++n) source.files.push_back(nameOf("b", n));
    source.read = [reads](const std::string& name, std::vector<uint8_t>& out) {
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

    std::printf("library close: %d checks, %d wrong\n", checks, wrong);
    return wrong ? 1 : 0;
}
