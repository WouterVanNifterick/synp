// SPDX-License-Identifier: MIT
// library_stuck - a library that something stands in the way of (spec/library.md, 2.2 and 5): a lock that is not let
// go, a catalog another connection holds or that is damaged, a write that fails half way, requests that never stop.
//
//   synp_library_stuck <work folder> [one of its tests]
#include "synp/catalog.h"
#include "synp/json.h"
#include "synp/library.h"
#include <sqlite3.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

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

void write(const fs::path& file, const std::string& bytes) { std::ofstream(file, std::ios::binary) << bytes; }

std::string read(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

Value request(const std::string& json) {
    Value v;
    synp::json::parse(json, v);
    return v;
}

std::string codeOf(const Value& answer) {
    const Value* e = answer.get("error");
    return e ? e->get("code")->str() : "";
}

bool waitFor(const std::function<bool()>& done, int ms = 5000) {
    for (const auto from = Clock::now(); msSince(from) < ms; std::this_thread::sleep_for(std::chrono::milliseconds(20)))
        if (done()) return true;
    return false;
}

// library.lock, held as another process does.
class TheLock {
public:
    explicit TheLock(const fs::path& file) {
#ifdef _WIN32
        handle_ = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, 0, nullptr);
        OVERLAPPED at{};
        LockFileEx(handle_, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &at);
#else
        fd_ = ::open(file.c_str(), O_RDWR | O_CREAT, 0644);
        flock(fd_, LOCK_EX);
#endif
    }
    ~TheLock() {
#ifdef _WIN32
        CloseHandle(handle_);
#else
        ::close(fd_);
#endif
    }

private:
#ifdef _WIN32
    HANDLE handle_;
#else
    int fd_;
#endif
};

struct Bench {
    fs::path work, pack, data, catalog;
    synp::LibraryConfig config;
    std::shared_ptr<synp::Library> lib;

    explicit Bench(const fs::path& folder) : work(folder), pack(folder / "user" / "pads"), data(folder / "data") {
        std::error_code ec;
        fs::remove_all(work, ec);
        fs::create_directories(pack);
        for (const char* name : {"a", "b", "c"}) write(pack / (std::string(name) + ".syx"), std::string("\xF0\x7D") + name + "\xF7");
        catalog = data / ("catalog-" + std::to_string(synp::kCatalogSchema) + ".sqlite");
        config.userData = data.u8string();
        config.watch = 0;
        synp::LibrarySource source;
        source.id = "user";
        source.path = (work / "user").u8string();
        source.writable = true;
        config.sources = {source};
    }
    // How long it took, -1 when it did not open.
    int open() {
        std::string err;
        const auto from = Clock::now();
        lib = synp::Library::open(config, err);
        if (!lib) std::printf("does not open: %s\n", err.c_str());
        return lib ? msSince(from) : -1;
    }
    Value ask(const std::string& json) { return lib->callNow(request(json)); }
    size_t found(const std::string& query) {
        const Value a = ask("{\"op\":\"search\",\"query\":" + query + "}");
        return a.get("ok") ? a.get("ok")->get("rows")->items.size() : 999;
    }
    std::string key(size_t n) { return ask("{\"op\":\"search\",\"query\":{}}").get("ok")->get("rows")->items.at(n).get("key")->str(); }
};

void sql(sqlite3* db, const char* text) {
    char* err = nullptr;
    if (sqlite3_exec(db, text, nullptr, nullptr, &err) != SQLITE_OK) std::printf("WRONG %s: %s\n", text, err ? err : "");
    sqlite3_free(err);
}

// The lock of another process that does not let go
void held(const fs::path& work) {
    Bench b(work);
    b.open();
    b.ask("{\"op\":\"refresh\"}");
    const std::string star = "{\"op\":\"star\",\"keys\":[\"" + b.key(0) + "\"],\"on\":true}";
    std::future<Value> answer;
    {
        TheLock other(b.data / "library.lock");
        auto done = std::make_shared<std::promise<Value>>();
        answer = done->get_future();
        b.lib->call(request(star), [done](Value a) { done->set_value(std::move(a)); });
        check(answer.wait_for(std::chrono::milliseconds(500)) == std::future_status::timeout, "a write waits for the lock");
        const auto from = Clock::now();
        b.lib.reset();
        check(msSince(from) < 1000, "closing does not wait for the lock: " + std::to_string(msSince(from)) + " ms");
        check(answer.wait_for(std::chrono::seconds(0)) == std::future_status::ready && codeOf(answer.get()) == "closed", "the write is answered closed");
        check(!fs::exists(b.data / "library-state.json"), "and changed nothing");

        b.open();
        const auto asked = Clock::now();
        const std::string code = codeOf(b.ask(star));
        check(code == "io" && msSince(asked) < 15000, "a write gives up in the end: " + code + " after " + std::to_string(msSince(asked)) + " ms");
        check(b.found("{}") == 3, "and the reads after it are answered");
    }
    check(codeOf(b.ask(star)).empty(), "it writes once the lock is let go");
}

// A catalog another connection writes in, or has for itself
void locked(const fs::path& work) {
    Bench b(work);
    b.open();
    b.ask("{\"op\":\"refresh\"}");
    b.ask("{\"op\":\"tag\",\"keys\":[\"" + b.key(0) + "\"],\"add\":[\"gig\"]}");
    b.lib.reset();
    sqlite3* db = nullptr;
    sqlite3_open(b.catalog.u8string().c_str(), &db);
    sql(db, "BEGIN IMMEDIATE");
    b.config.builder = "another app";
    int ms = b.open();
    check(ms >= 0 && ms < 500, "opens while another writes in the catalog: " + std::to_string(ms) + " ms");
    const auto from = Clock::now();
    check(b.found("{}") == 3 && b.found("{\"text\":\"gig\"}") == 1 && msSince(from) < 1000, "and reads from it: " + std::to_string(msSince(from)) + " ms");
    b.lib.reset();
    write(b.pack / "d.syx", "\xF0\x7D" "d\xF7");
    b.open();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));   // its first look waits to put the new file in
    const auto closing = Clock::now();
    b.lib.reset();
    check(msSince(closing) < 2000, "closing does not wait for the catalog: " + std::to_string(msSince(closing)) + " ms");
    sql(db, "ROLLBACK");
    sqlite3_close(db);

    sqlite3_open(b.catalog.u8string().c_str(), &db);
    sql(db, "PRAGMA locking_mode = EXCLUSIVE; BEGIN EXCLUSIVE; INSERT OR REPLACE INTO meta (key, value) VALUES ('test', '1'); COMMIT;");
    ms = b.open();
    check(ms >= 0 && ms < 3000, "opens when another has the catalog for itself: " + std::to_string(ms) + " ms");
    if (b.lib) {
        b.ask("{\"op\":\"refresh\"}");
        check(b.found("{}") == 4 && b.found("{\"text\":\"gig\"}") == 1, "with all there is");
        check(codeOf(b.ask("{\"op\":\"star\",\"keys\":[\"" + b.key(3) + "\"],\"on\":true}")).empty(), "and writes");
        b.lib.reset();
    }
    sqlite3_close(db);
    b.open();
    b.ask("{\"op\":\"refresh\"}");
    check(b.found("{}") == 4 && b.found("{\"starred\":true}") == 1, "the next open has it all in the catalog");
}

// A catalog with one page of its table meta overwritten: the table's own, or its index's.
std::string withoutPage(const fs::path& catalog, const std::string& whole, const char* type) {
    sqlite3* db = nullptr;
    sqlite3_stmt* s = nullptr;
    sqlite3_open_v2(catalog.u8string().c_str(), &db, SQLITE_OPEN_READONLY, nullptr);
    sqlite3_prepare_v2(db, "SELECT rootpage, page_size FROM sqlite_master, pragma_page_size WHERE tbl_name = 'meta' AND type = ?", -1, &s, nullptr);
    sqlite3_bind_text(s, 1, type, -1, SQLITE_STATIC);
    std::string out = whole;
    const bool there = sqlite3_step(s) == SQLITE_ROW;
    check(there, std::string("meta has its ") + type);
    if (there) {
        const size_t size = (size_t)sqlite3_column_int(s, 1);
        out.replace(((size_t)sqlite3_column_int(s, 0) - 1) * size, size, std::string(size, '\x5A'));
    }
    sqlite3_finalize(s);
    sqlite3_close(db);
    return out;
}

// A catalog that is none, or is broken inside: it is made again
void damaged(const fs::path& work) {
    Bench b(work);
    // Enough to have pages in the middle
    for (int n = 0; n < 400; ++n) write(b.pack / ("sound " + std::to_string(n) + ".syx"), std::string("\xF0\x7D") + (char)(n & 127) + (char)(n >> 7) + "\xF7");
    b.open();
    b.ask("{\"op\":\"refresh\"}");
    const std::string tagged = b.key(0);
    b.ask("{\"op\":\"tag\",\"keys\":[\"" + tagged + "\"],\"add\":[\"gig\"]}");
    b.lib.reset();
    const std::string whole = read(b.catalog);
    std::string scratched = whole;
    for (size_t at = 8192; at + 4096 < whole.size(); at += 12288) scratched.replace(at, 200, std::string(200, '\x5A'));
    std::string late = whole;   // what opening does not read
    for (size_t at = whole.size() / 2 / 4096 * 4096; at + 4096 <= whole.size(); at += 8192) late.replace(at, 200, std::string(200, '\x5A'));
    const std::pair<const char*, std::string> cases[] = {{"text", "this is no catalog, but it is there, in more than a hundred bytes, as a file that another program wrote over ours"},
                                                         {"half", whole.substr(0, whole.size() / 2)},
                                                         {"a few bytes", whole.substr(0, 40)},
                                                         {"nothing", ""},
                                                         {"scratched pages", scratched},
                                                         {"a broken table meta", withoutPage(b.catalog, whole, "table")},
                                                         {"a broken index of meta", withoutPage(b.catalog, whole, "index")},
                                                         {"a scratched second half", late}};
    for (auto& [name, bytes] : cases) {
        write(b.catalog, bytes);
        const int ms = b.open();
        check(ms >= 0 && ms < 2000, std::string("opens over ") + name + ": " + std::to_string(ms) + " ms");
        if (!b.lib) continue;
        b.ask("{\"op\":\"refresh\"}");
        check(b.ask("{\"op\":\"search\",\"query\":{}}").get("ok")->get("total")->n == 403 && b.found("{\"text\":\"sound 399\"}") == 1 && b.found("{\"text\":\"gig\"}") == 1,
              std::string("and lists everything after ") + name);
        check(codeOf(b.ask("{\"op\":\"star\",\"keys\":[\"" + tagged + "\"],\"on\":true}")).empty(), std::string("and writes after ") + name);
        b.lib.reset();
        check(read(b.catalog).rfind("SQLite format 3", 0) == 0, std::string("the catalog is one again after ") + name);
    }
    // With nobody asking for a look: found beside the reads, and told
    write(b.catalog, late);
    std::string err;
    std::atomic<bool> told{false};
    b.lib = synp::Library::open(b.config, err);
    b.lib->onEvent([&](const Value& e) { told = told || (e.get("why") && e.get("why")->str() == "refresh" && !e.get("packs")->items.empty()); });
    check(waitFor([&] { return b.found("{\"limit\":1000}") > 0 && b.found("{\"text\":\"gig\"}") == 1 && b.found("{\"text\":\"sound 399\"}") == 1; }), "a damaged catalog is made again without a look asked for");
    check(waitFor([&] { return told.load(); }), "and the packs in it are told as changed");
    b.lib.reset();
    // A write right after opening
    write(b.catalog, late);
    b.open();
    const Value saved = b.ask("{\"op\":\"save\",\"pack\":\"user/pads\",\"meta\":{\"name\":\"New one\",\"kind\":\"voice\"},\"payloads\":[]}");
    check(codeOf(saved).empty() && b.found("{\"text\":\"new one\"}") == 1 && b.found("{\"text\":\"sound 399\"}") == 1, "a write waits until the catalog is whole");
}

// A star whose journal entry cannot be written
void halfDone(const fs::path& work) {
    Bench b(work);
    b.open();
    b.ask("{\"op\":\"refresh\"}");
    const std::string key = b.key(0), other = b.key(1);
    b.ask("{\"op\":\"star\",\"keys\":[\"" + other + "\"],\"on\":true}");
    const fs::path state = b.data / "library-state.json", journal = b.data / "library-journal.jsonl";
    const std::string before = read(state), entries = read(journal);
    // Folders with the names the journal's next files have before they are renamed: none of them can be written.
#ifdef _WIN32
    const std::string process = std::to_string(GetCurrentProcessId());
#else
    const std::string process = std::to_string(getpid());
#endif
    std::vector<fs::path> taken;
    for (int n = 0; n < 2000; ++n) taken.push_back(b.data / (".library-journal.jsonl.tmp-" + process + "-" + std::to_string(n)));
    for (auto& folder : taken) fs::create_directory(folder);
    for (const char* write : {"{\"op\":\"star\",\"keys\":[\"%\"],\"on\":true}", "{\"op\":\"tag\",\"keys\":[\"%\"],\"add\":[\"gig\"]}"}) {
        std::string r = write;
        r.replace(r.find('%'), 1, key);
        const std::string code = codeOf(b.ask(r));
        check(code == "io", "a write whose journal entry cannot be written is refused: " + code);
        check(read(state) == before, "and is not in the state file");
        check(read(journal) == entries, "nor in the journal");
        check(b.found("{\"starred\":true}") == 1 && b.found("{\"text\":\"gig\"}") == 0, "nor in an answer");
    }
    for (auto& folder : taken) fs::remove(folder);
    b.lib.reset();
    b.open();
    b.ask("{\"op\":\"refresh\"}");
    check(b.found("{\"starred\":true}") == 1 && b.found("{\"text\":\"gig\"}") == 0, "nor after the next open");
    check(codeOf(b.ask("{\"op\":\"star\",\"keys\":[\"" + key + "\"],\"on\":true}")).empty() && b.found("{\"starred\":true}") == 2, "asked again it is done");
}

// Requests without an end between them
void busy(const fs::path& work) {
    Bench b(work);
    b.config.watch = 100;
    b.open();
    b.ask("{\"op\":\"refresh\"}");
    std::atomic<bool> stop{false};
    std::vector<std::thread> asking;
    for (int k = 0; k < 3; ++k)
        asking.emplace_back([&] {
            while (!stop) b.found("{\"text\":\"a\"}");
        });
    std::atomic<bool> told{false};
    b.lib->onEvent([&](const Value& e) { told = told || (e.get("why") && e.get("why")->str() == "refresh"); });
    write(b.pack / "d.syx", "\xF0\x7D" "d\xF7");
    const bool seen = waitFor([&] { return told.load(); }, 3000);
    stop = true;
    for (auto& t : asking) t.join();
    check(seen, "a file that came is told while requests keep coming");
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const fs::path work = fs::absolute(argv[1]);
    const std::pair<const char*, void (*)(const fs::path&)> tests[] = {{"held", held}, {"locked", locked}, {"damaged", damaged}, {"halfDone", halfDone}, {"busy", busy}};
    for (auto& [name, test] : tests)
        if (argc < 3 || name == std::string(argv[2])) test(work / name);
    std::printf("%d of %d checks right\n", checks - wrong, checks);
    return wrong != 0;
}
