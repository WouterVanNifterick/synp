// SPDX-License-Identifier: MIT
// library_shared - a library beside other programs (spec/library.md, 2.2 and 5): one that holds a file open loses the
// user nothing, and what another process writes is told.
//
//   synp_library_shared <work folder> <the synp program> <a pack file>
#include "synp/json.h"
#include "synp/library.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

namespace fs = std::filesystem;
using synp::json::Value;

namespace {

int wrong = 0, checks = 0;

void check(bool ok, const std::string& what) {
    ++checks;
    if (ok) return;
    ++wrong;
    std::printf("WRONG %s\n", what.c_str());
}

// A file another program has open and shares with nobody, or, on Windows, only with those that read it.
class Held {
public:
    explicit Held(const fs::path& file, bool toRead = false) : file_(file) {
#ifdef _WIN32
        handle_ = CreateFileW(file.c_str(), GENERIC_READ, toRead ? FILE_SHARE_READ : 0, nullptr, OPEN_EXISTING, 0, nullptr);
#else
        (void)toRead;
        fs::permissions(file_, fs::perms::none);
#endif
    }
    ~Held() {
#ifdef _WIN32
        CloseHandle(handle_);
#else
        fs::permissions(file_, fs::perms::owner_read | fs::perms::owner_write);
#endif
    }

private:
    fs::path file_;
#ifdef _WIN32
    HANDLE handle_;
#endif
};

#ifdef _WIN32
// A file another program shares and has locked: it opens, and its bytes do not come.
class Locked {
public:
    explicit Locked(const fs::path& file)
        : handle_(CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, 0, nullptr)) {
        OVERLAPPED at{};
        LockFileEx(handle_, LOCKFILE_EXCLUSIVE_LOCK, 0, MAXDWORD, 0, &at);
    }
    ~Locked() { CloseHandle(handle_); }

private:
    HANDLE handle_;
};
#endif

void write(const fs::path& file, const std::string& text) { std::ofstream(file, std::ios::binary) << text; }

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

bool waitFor(const std::function<bool()>& done) {
    for (int k = 0; k < 100; ++k) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const fs::path work = fs::absolute(argv[1]);
    std::error_code ec;
    fs::remove_all(work, ec);
    const fs::path pack = work / "user" / "pads", state = work / "data" / "library-state.json";
    fs::create_directories(pack);
    for (const char* name : {"a", "b", "c"}) write(pack / (std::string(name) + ".syx"), std::string("\xF0\x7D") + name + "\xF7");

    synp::LibraryConfig config;
    config.userData = (work / "data").u8string();
    config.watch = 100;
    synp::LibrarySource source;
    source.id = "user";
    source.path = (work / "user").u8string();
    source.writable = true;
    config.sources = {source};
    std::string err;
    auto lib = synp::Library::open(config, err);
    check(lib != nullptr, "opens: " + err);
    if (!lib) return 1;
    std::mutex lock;
    std::vector<Value> events;
    lib->onEvent([&](const Value& e) {
        std::lock_guard<std::mutex> held(lock);
        events.push_back(e);
    });
    const auto told = [&](const std::string& why, const std::string& slug) {
        std::lock_guard<std::mutex> held(lock);
        for (auto& e : events) {
            if (!e.get("why") || e.get("why")->str() != why) continue;
            if (slug.empty()) return true;
            for (auto& p : e.get("packs")->items)
                if (p.str() == slug) return true;
        }
        return false;
    };
    const auto clear = [&] {
        std::lock_guard<std::mutex> held(lock);
        events.clear();
    };
    const auto rows = [&](const std::string& query) { return lib->callNow(request("{\"op\":\"search\",\"query\":" + query + "}")).get("ok")->get("rows")->items; };
    const auto star = [&](size_t n) {
        return lib->callNow(request("{\"op\":\"star\",\"keys\":[\"" + rows("{}")[n].get("key")->str() + "\"],\"on\":true}"));
    };
    lib->callNow(request("{\"op\":\"refresh\"}"));
    check(rows("{}").size() == 3, "three files listed");

    // A write reads the files it changes and no other of their pack
    {
        Held held(pack / "b.syx");
        const Value put = lib->callNow(request("{\"op\":\"put\",\"pack\":\"user/pads\",\"files\":[{\"path\":\"aa.syx\",\"bytes\":\"8H1h9w==\"}]}"));
        check(codeOf(put).empty() && rows("{}").size() == 4, "a file is put in beside one nobody can read");
        check(codeOf(lib->callNow(request("{\"op\":\"remove\",\"items\":[{\"pack\":\"user/pads\",\"path\":\"aa.syx\"}]}"))).empty() && rows("{}").size() == 3,
              "and taken out");
        check(lib->callNow(request("{\"op\":\"packs\"}")).get("ok")->get("problems")->items.empty(), "and the other was not read");
    }

    // The state held for a while, and for longer than a write waits
    check(codeOf(star(0)).empty(), "a star");
    {
        auto held = std::make_unique<Held>(state);
        std::thread letsGo([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(700));
            held.reset();
        });
        check(codeOf(star(1)).empty(), "a star waits for the state");
        letsGo.join();
        check(rows("{\"starred\":true}").size() == 2, "both stars are kept");
    }
    const std::string before = read(state);
    {
        Held held(state);
        check(codeOf(star(2)) == "io", "a star is refused when the state stays out of reach");
    }
    check(read(state) == before && rows("{\"starred\":true}").size() == 2, "and the stars before it are kept");

    // Half a state file, as a program that stopped leaves
    write(state, before.substr(0, before.size() / 2));
#ifdef _WIN32
    {
        Held held(state, true);
        check(codeOf(star(2)) == "io", "a star is refused when a damaged state cannot be replaced");
        check(fs::exists(state) && !fs::exists(work / "data" / "library-state.damaged-1.json"), "which stays where it is");
        check(rows("{\"starred\":true}").size() == 2, "and the stars before it are known");
    }
#endif
    check(codeOf(star(2)).empty(), "a star over a damaged state");
    check(read(work / "data" / "library-state.damaged-1.json") == before.substr(0, before.size() / 2), "the damaged file is kept beside it");
    check(rows("{\"starred\":true}").size() == 3, "and the stars the library knew");

    // A file that cannot be read during a look comes when it can, without a change to it
    write(pack / ".d.syx", "\xF0\x7D" "d\xF7");
    {
        fs::rename(pack / ".d.syx", pack / "d.syx");
        Held held(pack / "d.syx");
        const Value out = lib->callNow(request("{\"op\":\"refresh\",\"force\":true}"));
        check(rows("{}").size() == 3 && out.get("ok")->get("problems")->items.size() == 1, "a file nobody can read is a problem");
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        clear();
    }
    check(waitFor([&] { return told("refresh", "user/pads"); }) && rows("{}").size() == 4, "it is listed once it is let go");
#ifdef _WIN32
    {
        Locked locked(pack / "d.syx");
        lib->callNow(request("{\"op\":\"refresh\",\"force\":true}"));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        clear();
        std::this_thread::sleep_for(std::chrono::milliseconds(700));
        check(!told("refresh", "") && rows("{}").size() == 3, "a file that opens and cannot be read is told once");
    }
    check(waitFor([&] { return told("refresh", "user/pads"); }) && rows("{}").size() == 4, "and is listed once it can be read");
#endif
    {
        const fs::path file = work / "user" / "whole.synpack";
        fs::copy_file(argv[3], work / "user" / ".whole", ec);
        fs::rename(work / "user" / ".whole", file);
        {
            Held held(file);
            lib->callNow(request("{\"op\":\"refresh\",\"force\":true}"));
            check(rows("{}").size() == 4, "a pack file nobody can read has no rows");
            clear();
        }
        check(waitFor([&] { return told("refresh", ""); }) && rows("{}").size() > 4, "they come once it is let go");
        fs::remove(file);
        lib->callNow(request("{\"op\":\"refresh\"}"));
    }

    // Another process's writes
    clear();
    Value doc = Value::object(), one = Value::object();
    doc.set("userData", Value::string(config.userData));
    one.set("id", Value::string("user"));
    one.set("path", Value::string(source.path));
    one.set("writable", Value::boolean(true));
    doc.set("sources", Value::array({one}));
    write(work / "config.json", synp::json::stringify(doc));
    const auto other = [&](const std::string& line) {
        write(work / "in.txt", line + "\n");
        const std::string command = "\"" + std::string(argv[2]) + "\" serve --library \"" + (work / "config.json").string() + "\" < \"" +
                                    (work / "in.txt").string() + "\" > \"" + (work / "out.txt").string() + "\"";
#ifdef _WIN32
        return std::system(("\"" + command + "\"").c_str());
#else
        return std::system(command.c_str());
#endif
    };
    other("{\"op\":\"put\",\"pack\":\"user/pads\",\"files\":[{\"path\":\"e.syx\",\"bytes\":\"8H1l9w==\"}]}");
    check(read(work / "out.txt").find("\"ok\"") != std::string::npos, "another process puts a file: " + read(work / "out.txt"));
    check(waitFor([&] { return told("refresh", "user/pads"); }), "its pack is told as changed");
    check(rows("{}").size() == 5, "and its file is listed");
    clear();
    other("{\"op\":\"star\",\"keys\":[\"" + rows("{}")[4].get("key")->str() + "\"],\"on\":true}");
    check(waitFor([&] { return told("state", ""); }), "its star is told: " + read(work / "out.txt"));
    check(rows("{\"starred\":true}").size() == 4, "and found");
    clear();
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    check(!told("refresh", "") && !told("state", ""), "and told once");

    // Another's tags are words here too, also when a write of its own reads the state first
    const auto words = [&](const std::string& text) { return rows("{\"text\":\"" + text + "\"}").size(); };
    const std::string tagged = rows("{}")[4].get("key")->str();
    other("{\"op\":\"tag\",\"keys\":[\"" + tagged + "\"],\"add\":[\"sunday\"]}");
    check(waitFor([&] { return words("sunday") == 1; }), "another's tag is found by its word");
    other("{\"op\":\"tag\",\"keys\":[\"" + tagged + "\"],\"add\":[\"monday\"],\"remove\":[\"sunday\"]}");
    star(0);
    check(waitFor([&] { return words("monday") == 1 && words("sunday") == 0; }), "and after a write of its own");

    // A write of its own reads another's star before the library's next look does: that is told still
    clear();
    for (int k = 0; k < 3; ++k) {
        other("{\"op\":\"star\",\"keys\":[\"" + rows("{}")[4].get("key")->str() + "\"],\"on\":" + (k % 2 ? "true" : "false") + "}");
        star(0);
    }
    check(waitFor([&] {
        std::lock_guard<std::mutex> held(lock);
        for (auto& e : events)
            if (e.get("why") && e.get("why")->str() == "state" && e.get("keys")->items.empty()) return true;
        return false;
    }), "a star of another's is told beside its own");

    // Its own write is told as a write, and not again by the look after it
    lib->callNow(request("{\"op\":\"createSection\",\"pack\":\"user/pads\",\"path\":\"Warm\"}"));
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    check(told("write", "") && !told("refresh", ""), "a write of its own is told once");

    // A file neither could read, which the other listed once it was let go
    lib.reset();
    config.watch = 0;
    lib = synp::Library::open(config, err);
    const std::string refresh = "{\"op\":\"refresh\"}", all = "{\"op\":\"refresh\",\"force\":true}";
    const auto changed = [](const Value& answer) { return answer.get("ok")->get("changed")->items.size(); };
    lib->callNow(request(refresh));
    {
        Held held(pack / "e.syx");
        lib->callNow(request(all));
    }
    other(refresh);
    check(changed(lib->callNow(request(refresh))) == 1, "a file another process could read first is told");
    check(changed(lib->callNow(request(refresh))) == 0, "once");

    lib.reset();
    std::printf("%d of %d checks right\n", checks - wrong, checks);
    return wrong != 0;
}
