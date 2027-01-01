// SPDX-License-Identifier: MIT
// library_speed - what the library's writes cost in packs of several sizes (spec/library.md, section 8). It prints
// milliseconds and checks nothing, so it is no test of the suite.
//
//   synp_library_speed <work folder> [<sounds in the pack> ...]
#include "synp/catalog.h"
#include "synp/json.h"
#include "synp/library.h"
#include "synp/synp.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using synp::json::Value;

namespace {

// Made-up SysEx as long as a 4-operator voice.
std::vector<uint8_t> sound(int n) {
    std::vector<uint8_t> out = {0xF0, 0x7D};
    for (int k = 0; k < 130; ++k) out.push_back((uint8_t)((n >> (k % 3 * 7)) + k & 0x7F));
    out.push_back(0xF7);
    return out;
}

void write(const fs::path& file, const std::vector<uint8_t>& bytes) {
    std::ofstream(file, std::ios::binary).write((const char*)bytes.data(), (std::streamsize)bytes.size());
}

void makePack(const fs::path& dir, int sounds) {
    fs::create_directories(dir);
    for (int n = 0; n < sounds; ++n) {
        synp::Patch p;
        char uid[27], name[32];
        std::snprintf(uid, sizeof uid, "01JF6Y8Q4ZKQ7M0F3V%08d", n);
        std::snprintf(name, sizeof name, "Sound %05d", n);
        Value list = Value::array(), one = Value::object();
        one.set("file", Value::string(synp::kSysex));
        one.set("type", Value::string("sysex"));
        list.items.push_back(one);
        p.meta = Value::object();
        p.meta.set("format", Value::string(synp::kFormat));
        p.meta.set("version", Value::number(synp::kVersion));
        p.meta.set("uid", Value::string(uid));
        p.meta.set("name", Value::string(name));
        p.meta.set("kind", Value::string("voice"));
        p.meta.set("category", Value::array({Value::string("bass/synth")}));
        p.meta.set("tags", Value::array({Value::string("dark"), Value::string("mood:calm")}));
        p.meta.set("payload", list);
        p.put(synp::kSysex, sound(n));
        write(dir / (std::string(name) + ".synp"), synp::write(p, "2027-01-01T00:00:00"));
    }
}

Value save(const std::string& name, int n) {
    Value r = Value::object(), meta = Value::object(), pay = Value::object();
    meta.set("name", Value::string(name));
    meta.set("kind", Value::string("voice"));
    pay.set("file", Value::string(synp::kSysex));
    pay.set("type", Value::string("sysex"));
    pay.set("bytes", Value::binary(sound(1000000 + n)));
    r.set("op", Value::string("save"));
    r.set("pack", Value::string("user/big"));
    r.set("meta", meta);
    r.set("payloads", Value::array({pay}));
    return r;
}

double ms(const std::function<void()>& what) {
    const auto from = std::chrono::steady_clock::now();
    what();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::vector<int> sizes;
    for (int k = 2; k < argc; ++k) sizes.push_back(std::atoi(argv[k]));
    if (sizes.empty()) sizes = {100, 1000, 10000};
    std::printf("%8s %8s %8s %8s %8s %8s %8s %8s %8s %8s %8s %8s %8s\n", "sounds", "open", "look", "save", "over", "edit", "star", "remove", "32 saves", "batch 32", "tag", "tag all", "MB");
    for (const int size : sizes) {
        const fs::path work = fs::absolute(argv[1]) / std::to_string(size);
        std::error_code ec;
        fs::remove_all(work, ec);
        makePack(work / "user" / "big", size);
        synp::LibraryConfig config;
        config.userData = (work / "data").u8string();
        config.watch = 0;
        synp::LibrarySource source;
        source.id = "user";
        source.path = (work / "user").u8string();
        source.writable = true;
        config.sources = {source};
        std::string err;
        std::shared_ptr<synp::Library> lib;
        int n = 0;
        auto ask = [&](const Value& r) {
            Value a = lib->callNow(r);
            if (a.get("ok")) return *a.get("ok");
            std::printf("WRONG %s\n", synp::json::stringify(a, 0).c_str());
            std::exit(1);
        };
        auto json = [](const std::string& text) {
            Value v;
            synp::json::parse(text, v);
            return v;
        };
        // The middle one of several.
        auto middle = [&](int times, const std::function<void()>& what) {
            std::vector<double> all;
            for (int k = 0; k < times; ++k) all.push_back(ms(what));
            std::sort(all.begin(), all.end());
            return all[all.size() / 2];
        };
        const Value refresh = json("{\"op\":\"refresh\"}");
        const double open = ms([&] {
            lib = synp::Library::open(config, err);
            if (!lib) std::exit(1);
            ask(refresh);
        });
        const double look = middle(5, [&] { ask(refresh); });
        std::string key;
        const double saved = middle(5, [&] { key = ask(save("New " + std::to_string(++n), n)).get("key")->str(); });
        const double over = middle(5, [&] {
            Value r = save("New", ++n);
            r.set("replace", Value::string(key));
            ask(r);
        });
        const double edit = middle(5, [&] { ask(json("{\"op\":\"editPatch\",\"key\":\"" + key + "\",\"set\":{\"comment\":\"" + std::to_string(++n) + "\"}}")); });
        bool on = false;
        const double star = middle(6, [&] { ask(json("{\"op\":\"star\",\"keys\":[\"" + key + "\"],\"on\":" + ((on = !on) ? "true" : "false") + "}")); });
        const double removed = ms([&] { ask(json("{\"op\":\"remove\",\"keys\":[\"" + key + "\"]}")); });
        const double many = ms([&] {
            for (int k = 0; k < 32; ++k) ask(save("Bank " + std::to_string(++n), n));
        });
        const double batch = ms([&] {
            Value r = json("{\"op\":\"batch\",\"requests\":[]}"), list = Value::array();
            for (int k = 0; k < 32; ++k) list.items.push_back(save("Batch " + std::to_string(++n), n));
            r.set("requests", list);
            ask(r);
        });
        Value keys = Value::array();
        const Value found = ask(json("{\"op\":\"search\",\"query\":{},\"limit\":10000}"));
        for (auto& r : found.get("rows")->items) keys.items.push_back(*r.get("key"));
        const double tag = middle(5, [&] {
            Value r = json("{\"op\":\"tag\",\"add\":[\"gig " + std::to_string(++n) + "\"]}");
            r.set("keys", Value::array({keys.items[keys.items.size() / 2]}));
            ask(r);
        });
        const double tagAll = ms([&] {
            Value r = json("{\"op\":\"tag\",\"add\":[\"mine\"]}");
            r.set("keys", keys);
            ask(r);
        });
        lib.reset();   // the log goes into the catalog
        const double mb = (double)fs::file_size(work / "data" / ("catalog-" + std::to_string(synp::kCatalogSchema) + ".sqlite"), ec) / 1e6;
        std::printf("%8d %8.0f %8.1f %8.1f %8.1f %8.1f %8.1f %8.1f %8.0f %8.0f %8.1f %8.0f %8.1f\n", size, open, look, saved, over, edit, star, removed,
                    many, batch, tag, tagAll, mb);
        fs::remove_all(work, ec);
    }
    return 0;
}
