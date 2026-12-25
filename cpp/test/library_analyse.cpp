// SPDX-License-Identifier: MIT
// library_analyse - analysers in a program (spec/library.md, 11.2): what one is given, answers kept past a change of the
// analyser's version and past the catalog, other requests answered beside it, a library closed under it, and what
// character.h makes of sounds.
//
//   synp_library_analyse <work folder>
#include "synp/character.h"
#include "synp/json.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <thread>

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

Value request(const std::string& text) {
    Value v;
    synp::json::parse(text, v);
    return v;
}

// A made-up synth's files: a bank is voices of 4 bytes (F0 7D <n> F7), then 00 and performances (F0 7C <voice> F7),
// each playing one of the voices by its place.
class Made final : public synp::Adapter {
public:
    std::string id() const override { return "made"; }
    std::string version() const override { return "1"; }
    bool sniff(const std::string&, const std::vector<uint8_t>& bytes, Sniffed& out) const override {
        out = {bytes.size() == 4 ? "voice" : "bank", "made"};
        return true;
    }
    bool contents(const std::vector<uint8_t>& bytes, std::vector<Item>& out) const override {
        for (size_t at = 0; at + 4 <= bytes.size(); at += 4) {
            Item it;
            it.bytes.assign(bytes.begin() + (long)at, bytes.begin() + (long)at + 4);
            it.kind = it.bytes[1] == 0x7C ? "performance" : "voice";
            it.synth = "made";
            it.name = it.kind + std::to_string(it.bytes[2]);
            it.generated = {"character:Digital"};
            if (it.kind == "performance") {
                it.loads = it.bytes;
                it.loads.insert(it.loads.end(), bytes.begin() + 4 * it.bytes[2], bytes.begin() + 4 * it.bytes[2] + 4);
            }
            out.push_back(std::move(it));
        }
        return !out.empty();
    }
};

struct Asked {
    std::mutex m;
    std::map<std::string, synp::AnalyserItem> items;   // by key
    std::atomic<int> calls{0};
};

synp::LibraryConfig configOf(const fs::path& work, std::vector<synp::Analyser> analysers) {
    synp::LibraryConfig c;
    c.userData = (work / "userData").u8string();
    c.watch = 0;
    c.adapters = {std::make_shared<Made>()};
    c.analysers = std::move(analysers);
    synp::LibrarySource s;
    s.id = "user";
    s.path = (work / "user").u8string();
    c.sources = {s};
    return c;
}

std::vector<std::string> found(synp::Library& lib, const std::string& text) {
    const Value a = lib.callNow(request("{\"op\":\"search\",\"query\":{\"text\":\"" + text + "\",\"entries\":true}}"));
    std::vector<std::string> out;
    for (auto& r : a.get("ok")->get("rows")->items) out.push_back(r.get("name")->str());
    return out;
}

double number(const Value& answer, const char* member) {
    const Value* ok = answer.get("ok");
    return ok && ok->get(member) ? ok->get(member)->n : -1;
}

const char* const kOne = "{\"op\":\"analyse\",\"query\":{\"entries\":true}}";
const char* const kAll = "{\"op\":\"analyse\",\"query\":{\"entries\":true},\"limit\":100}";

void library(const fs::path& work) {
    std::error_code ec;
    fs::remove_all(work, ec);
    fs::create_directories(work / "user", ec);
    const std::vector<uint8_t> bank = {0xF0, 0x7D, 5, 0xF7, 0xF0, 0x7D, 6, 0xF7, 0xF0, 0x7C, 1, 0xF7}, copy = {0xF0, 0x7D, 6, 0xF7};
    std::ofstream(work / "user" / "Bank.syx", std::ios::binary).write((const char*)bank.data(), (long)bank.size());
    std::ofstream(work / "user" / "Copy.syx", std::ios::binary).write((const char*)copy.data(), (long)copy.size());

    auto asked = std::make_shared<Asked>();
    auto analyser = [&](const std::string& version) {
        return synp::Analyser{"character", version, [asked, version](const synp::AnalyserItem& it) {
                                  std::lock_guard<std::mutex> g(asked->m);
                                  asked->items[it.key] = it;
                                  ++asked->calls;
                                  if (it.kind == "performance") throw 1;   // has nothing to say
                                  return std::vector<std::string>{it.loads.at(0).bytes.at(2) == 5 ? "Bright" : "Dark", "V" + version};
                              }};
    };
    std::string err;
    {
        auto lib = synp::Library::open(configOf(work, {analyser("1")}), err);
        check((bool)lib, "open: " + err);
        std::atomic<int> told{0};
        lib->onEvent([&](const Value& e) { told += e.get("why") && e.get("why")->str() == "analyse"; });
        check(found(*lib, "character:Digital").size() == 4, "the adapter's tags are not there");
        Value a = lib->callNow(request(kOne));
        check(number(a, "done") == 1 && number(a, "left") == 2, "one of three sounds: " + synp::json::stringify(a, 0));
        a = lib->callNow(request("{\"op\":\"analyse\",\"query\":{\"entries\":true,\"text\":\"voice5\"}}"));
        check(number(a, "done") + number(a, "left") <= 1, "another query: " + synp::json::stringify(a, 0));
        std::ofstream(work / "user" / "New.syx", std::ios::binary).write("\xF0\x7D\x07\xF7", 4);
        lib->callNow(request("{\"op\":\"refresh\"}"));
        a = lib->callNow(request(kAll));
        check(number(a, "left") == 0 && asked->calls == 4, "the others, a new file's too: " + synp::json::stringify(a, 0));
        a = lib->callNow(request(kAll));
        check(number(a, "done") == 0 && number(a, "left") == 0 && asked->calls == 4 && told == 2, "asked again with all done");
        check(found(*lib, "character:Dark").size() == 3 && found(*lib, "voice6 character:Dark").size() == 2, "a copy has not the tags of what it is a copy of");
        check(found(*lib, "character:Digital") == std::vector<std::string>({"performance1"}), "the adapter's tags stay where the analyser has nothing to say, and there alone");
        for (auto& [key, it] : asked->items)
            if (it.kind == "performance")
                check(it.synth == "made" && it.loads.size() == 1 && it.loads[0].bytes == std::vector<uint8_t>({0xF0, 0x7C, 1, 0xF7, 0xF0, 0x7D, 6, 0xF7}),
                      "a performance came without its voice");
    }
    for (auto& f : fs::directory_iterator(work / "userData"))
        if (f.path().filename().u8string().rfind("catalog-", 0) == 0) fs::remove(f.path(), ec);
    {
        auto lib = synp::Library::open(configOf(work, {analyser("1")}), err);
        check(found(*lib, "character:Bright").size() == 1 && asked->calls == 4, "the answers went with the catalog");
    }
    {
        auto lib = synp::Library::open(configOf(work, {analyser("2")}), err);
        check(found(*lib, "character:V1").empty() && found(*lib, "character:Digital").size() == 5, "another version still lists the old one's");
        check(number(lib->callNow(request(kAll)), "done") == 4 && found(*lib, "character:V2").size() == 4, "another version was not asked");
    }

    // An analyser that takes its time: a search is answered beside it, a second request after it, and closing waits for
    // the item it is at only.
    std::promise<void> at, go;
    std::shared_future<void> may = go.get_future().share();
    std::atomic<int> slow{0};
    auto lib = synp::Library::open(configOf(work, {{"slow", "1", [&](const synp::AnalyserItem&) {
                                                        if (!slow++) at.set_value(), may.wait();
                                                        std::this_thread::sleep_for(std::chrono::milliseconds(20));
                                                        return std::vector<std::string>{"yes"};
                                                    }}}), err);
    std::promise<Value> first, second;
    lib->call(request(kOne), [&](Value v) { first.set_value(std::move(v)); });
    lib->call(request(kAll), [&](Value v) { second.set_value(std::move(v)); });
    at.get_future().wait();
    check(found(*lib, "voice6").size() == 2, "no search beside an analyser");
    auto one = first.get_future(), two = second.get_future();
    check(one.wait_for(std::chrono::seconds(0)) != std::future_status::ready, "answered before the analyser did");
    go.set_value();
    check(number(one.get(), "left") == 3 && number(two.get(), "done") == 3, "two requests at once");
    lib.reset();

    std::promise<void> started;
    std::atomic<int> calls{0};
    lib = synp::Library::open(configOf(work, {{"slow", "2", [&](const synp::AnalyserItem&) {
                                                   if (!calls++) started.set_value();
                                                   std::this_thread::sleep_for(std::chrono::milliseconds(200));
                                                   return std::vector<std::string>{"yes"};
                                               }}}), err);
    std::promise<Value> ended, refused;
    lib->call(request(kAll), [&](Value v) { ended.set_value(std::move(v)); });
    lib->call(request(kAll), [&](Value v) { refused.set_value(std::move(v)); });
    started.get_future().wait();
    lib.reset();
    check(calls == 1, "closing went on to the next item");
    const Value a = ended.get_future().get(), b = refused.get_future().get();
    check(number(a, "done") == 1 && number(a, "left") == 3, "what was worked out before closing: " + synp::json::stringify(a, 0));
    check(b.get("error") && b.get("error")->get("code")->str() == "closed", "a request that waited: " + synp::json::stringify(b, 0));
    lib = synp::Library::open(configOf(work, {{"slow", "2", [](const synp::AnalyserItem&) { return std::vector<std::string>(); }}}), err);
    check(number(lib->callNow(request(kOne)), "left") == 2, "the answer before closing was not kept");
}

// A sine of hz that rises over attack ms.
synp::Sound sine(double hz, double attack, int rate) {
    synp::Sound s;
    s.rate = rate;
    for (int n = 0; n < 2 * rate; ++n)
        s.left.push_back((float)(std::sin(2 * 3.14159265358979 * hz * n / rate) * std::min(1.0, n * 1000.0 / rate / std::max(attack, 0.001))));
    return s;
}

void character() {
    using Words = std::vector<std::string>;
    for (int rate : {44100, 48000, 96000}) {
        const std::string at = " at " + std::to_string(rate);
        check(synp::characterOf(sine(2000, 0, rate)) == Words({"Bright", "Fast"}), "2 kHz at once" + at);
        check(synp::characterOf(sine(200, 300, rate)) == Words({"Dark", "Slow"}), "200 Hz over 300 ms" + at);
        check(synp::characterOf(sine(800, 20, rate)).empty(), "800 Hz over 20 ms" + at);
    }
    synp::Sound silent;
    silent.rate = 48000;
    silent.left.resize(96000);
    check(synp::characterOf(silent).empty() && synp::characterOf({}).empty(), "silence");
    const synp::Analyser a = synp::characterAnalyser(
        [](const synp::AnalyserItem&, int key, int velocity, double seconds, synp::Sound& out) {
            out = sine(2000, 0, 48000);
            return key == 60 && velocity == 100 && seconds == 2;
        }, "x");
    check(a.key == "character" && a.values({}) == Words({"Bright", "Fast"}), "characterAnalyser");
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    character();
    library(fs::u8path(argv[1]));
    std::printf("library analyse: %d of %d checks\n", checks - wrong, checks);
    return wrong ? 1 : 0;
}
