// SPDX-License-Identifier: MIT
// library.cpp - the library as an app holds it (spec/library.md, sections 2, 6 and 13): one per userData in a process,
// counted; its own thread, which looks at the sources first and then answers requests in the order they came, reads
// even while the first look runs; the answer's shape; events; the clock and the uids, fixed for conformance.
#include "library_core.h"
#include <sqlite3.h>
#include <algorithm>
#include <chrono>
#include <ctime>
#include <future>

namespace synp {

using namespace lib;

namespace {

std::mutex registryLock;
std::map<std::string, std::weak_ptr<Library::Core>> registry;

const char* const kReads[] = {"search", "facets", "tags", "step",    "similar", "packs", "pack",
                              "group",  "entries", "copies", "get", "history", "diff", "journal"};
const char* const kLater[] = {"normalize", "feed", "install", "update", "uninstall"};

bool isRead(const Value& request) {
    const Value* op = request.get("op");
    if (!op || op->type != Value::String) return false;
    for (const char* r : kReads)
        if (op->s == r) return true;
    return false;
}

Value errorAnswer(const Value& request, const std::string& code, const std::string& message, const Value* extra = nullptr) {
    Value out = Value::object();
    if (const Value* id = request.get("id")) out.set("id", *id);
    Value e = Value::object();
    e.set("code", Value::string(code));
    e.set("message", Value::string(message));
    if (extra)
        for (auto& m : extra->members)
            if (m.first != "code" && m.first != "message") e.set(m.first, m.second);
    out.set("error", e);
    return out;
}

// Days since 1970-01-01 as a civil date (Howard Hinnant's days_from_civil, inverted).
void civil(int64_t days, int& y, unsigned& m, unsigned& d) {
    days += 719468;
    const int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    const unsigned doe = (unsigned)(days - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y = (int)(yoe + era * 400 + (m <= 2));
}

std::string two(unsigned n) { return (n < 10 ? "0" : "") + std::to_string(n); }

} // namespace

// ---- the core -------------------------------------------------------------------------------------------------------

Library::Core::Core(LibraryConfig c) : config(std::move(c)) {
    rawExts.clear();
    for (auto& e : config.raw) rawExts.push_back(lowerAscii(e));
    for (auto& a : config.adapters)
        for (auto& e : a->extensions())
            if (std::find(rawExts.begin(), rawExts.end(), lowerAscii(e)) == rawExts.end()) rawExts.push_back(lowerAscii(e));
    for (auto& s : config.sources) {
        std::vector<Value> docs;
        for (auto& bytes : s.index) {
            Value doc;
            if (json::parse(bytes, doc) && doc.type == Value::Object) docs.push_back(std::move(doc));
        }
        indexDocs.push_back(std::move(docs));
    }
}

Library::Core::~Core() {
    if (thread.joinable()) thread.detach();
    if (db) sqlite3_close(db);
}

int64_t Library::Core::nowMs() const {
    if (config.test) return config.testNow;
    return (int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string Library::Core::today() const {
    int y;
    unsigned m, d;
    civil(nowMs() / 86400000 - (nowMs() < 0 && nowMs() % 86400000 ? 1 : 0), y, m, d);
    return std::to_string(y) + "-" + two(m) + "-" + two(d);
}

std::string Library::Core::zipNow() const { return zip::timeOf(nowMs(), !config.test); }

std::string Library::Core::nowIso() const {
    const int64_t ms = nowMs();
    const int64_t days = ms / 86400000;
    const int64_t rest = ms % 86400000;
    int y;
    unsigned m, d;
    civil(days, y, m, d);
    const unsigned h = (unsigned)(rest / 3600000), mi = (unsigned)(rest / 60000 % 60), s = (unsigned)(rest / 1000 % 60), milli = (unsigned)(rest % 1000);
    return std::to_string(y) + "-" + two(m) + "-" + two(d) + "T" + two(h) + ":" + two(mi) + ":" + two(s) + "." +
           (milli < 100 ? "0" : "") + two(milli) + "Z";
}

std::string Library::Core::newUid() {
    if (!config.test) return synp::newUid();
    uint8_t random[10];
    for (auto& b : random) {
        b = config.testRandom.empty() ? 0 : config.testRandom[randomAt % config.testRandom.size()];
        ++randomAt;
    }
    return synp::newUid((uint64_t)nowMs(), random);
}

void Library::Core::send(const Value& event) {
    if (const Value* why = event.get("why"); why && why->str() != "analyse") waiting.clear();
    std::vector<std::function<void(const Value&)>> to;
    {
        std::lock_guard<std::mutex> lk(listenersLock);
        for (auto& l : listeners) to.push_back(l.second);
    }
    for (auto& f : to) f(event);
}

void Library::Core::post(Job job) {
    {
        std::lock_guard<std::mutex> lk(m);
        if (!quit) {
            jobs.push_back(std::move(job));
            cv.notify_all();
            return;
        }
    }
    if (job.answer) job.answer(errorAnswer(job.request, "closed", "the library is closed"));
}

// Reads that came while the library looks, answered from the catalog as it stands: those that wait now, and then none
// for as long as they took, so that reads that keep coming do not stop the look.
void Library::Core::serveReads() {
    using Clock = std::chrono::steady_clock;
    const auto from = Clock::now();
    if (std::this_thread::get_id() != threadId || from < readsAgain) return;
    size_t most;
    {
        std::lock_guard<std::mutex> lk(m);
        most = jobs.size();
    }
    for (; most > 0; --most) {
        Job job;
        {
            std::lock_guard<std::mutex> lk(m);
            if (jobs.empty() || quit || !isRead(jobs.front().request)) break;
            job = std::move(jobs.front());
            jobs.pop_front();
        }
        Value a = answer(job.request);
        if (job.answer) job.answer(std::move(a));
    }
    const auto now = Clock::now();
    readsAgain = now + (now - from);
}

void Library::Core::giveWay() {
    stopIfClosing();
    if (ownLook && ready) serveReads();
}

// What the first look finds is told with ready.
void Library::Core::lookAround() {
    ownLook = true;
    try {
        const Value out = look(false, {}, true);
        const Value* changed = out.get("changed");
        if (ready && changed && !changed->items.empty()) {
            Value c = Value::object();
            c.set("event", Value::string("changed"));
            c.set("packs", *changed);
            c.set("keys", Value::array());
            c.set("why", Value::string("refresh"));
            send(c);
        }
    } catch (...) {
    }
    ownLook = false;
}

void Library::Core::run() {
    threadId = std::this_thread::get_id();
    checkCatalog();
    lookAround();
    // A look the close stopped is not done: nobody is told ready.
    if (!quit) {
        ready = true;
        Value ev = Value::object();
        ev.set("event", Value::string("ready"));
        send(ev);
    }
    std::unique_lock<std::mutex> lk(m);
    using Clock = std::chrono::steady_clock;
    const auto watch = std::chrono::milliseconds(config.watch);
    auto next = Clock::now() + watch;   // the library's own look, which requests that keep coming do not put off
    for (;;) {
        if (quit) break;
        if (config.watch > 0 && Clock::now() >= next) {
            lk.unlock();
            const auto from = Clock::now();
            lookAround();
            lk.lock();
            const auto now = Clock::now();
            next = now + std::max<Clock::duration>(watch, now - from);   // half the time is for the requests
            continue;
        }
        if (jobs.empty()) {
            const auto due = [&] { return quit || !jobs.empty(); };
            if (config.watch > 0) cv.wait_until(lk, next, due);
            else cv.wait(lk, due);
            continue;
        }
        Job job = std::move(jobs.front());
        jobs.pop_front();
        lk.unlock();
        const Value* op = job.request.get("op");
        if (!job.then && !isRead(job.request)) mendCatalog();
        if (job.then) {
            job.then();
        } else if (op && op->str() == "analyse") {
            analyse(std::move(job));
        } else {
            Value a = answer(job.request);
            if (job.answer) job.answer(std::move(a));
        }
        lk.lock();
    }
    lk.unlock();
    if (checking.joinable()) checking.join();
    if (analysing.joinable()) analysing.join();   // it ends after the item it works on, and its answers are kept
    lk.lock();
    std::deque<Job> rest;
    rest.swap(jobs);
    lk.unlock();
    for (auto& j : rest)
        if (j.then) j.then();
    for (auto* waiting : {&rest, &analyses})
        for (auto& j : *waiting)
            if (j.answer) j.answer(errorAnswer(j.request, "closed", "the library was closed"));
}

Value Library::Core::answer(const Value& request) {
    return answered(request, [&] {
        if (request.type != Value::Object) fail("bad-request", "a request is an object");
        const Value* opv = request.get("op");
        if (!opv || opv->type != Value::String || opv->s.empty()) fail("bad-request", "needs op, a string");
        const std::string op = opv->s;
        for (const char* later : kLater)
            if (op == later) fail("unsupported", op + " is for a later version");
        bool handled = false;
        Value ok = reads(op, request, handled);
        if (!handled) ok = writes(op, request, handled);
        if (!handled) fail("unknown-op", "no op " + op);
        return ok;
    });
}

Value lib::answered(const Value& request, const std::function<Value()>& ok) {
    try {
        Value out = Value::object(), got = ok();
        if (const Value* id = request.get("id")) out.set("id", *id);
        out.set("ok", got.type == Value::Object ? got : Value::object());
        return out;
    } catch (Failure& f) {
        return errorAnswer(request, f.code, f.message, &f.extra);
    } catch (Library::Core::Closing&) {
        return errorAnswer(request, "closed", "the library was closed");
    } catch (std::exception& e) {
        return errorAnswer(request, "io", e.what());
    }
}

// ---- the config's JSON ----------------------------------------------------------------------------------------------

bool LibraryConfig::fromJson(const json::Value& v, const std::string& base, LibraryConfig& out, std::string& err) {
    if (v.type != Value::Object) {
        err = "a config is an object";
        return false;
    }
    auto pathOf = [&](const std::string& p) {
        const fs::path given = u8(p);
        return given.is_absolute() || base.empty() ? u8s(given) : u8s(u8(base) / given);
    };
    out = LibraryConfig();
    const Value* userData = v.get("userData");
    if (!userData || userData->type != Value::String || userData->s.empty()) {
        err = "needs userData";
        return false;
    }
    out.userData = pathOf(userData->s);
    if (const Value* b = v.get("builder")) out.builder = b->str();
    if (const Value* h = v.get("history"); h && h->type == Value::Number) out.history = (int)h->n;
    if (const Value* j = v.get("journal"); j && j->type == Value::Number) out.journal = (int)j->n;
    if (const Value* w = v.get("watch"); w && w->type == Value::Number) out.watch = (int)w->n;
    if (const Value* raw = v.get("raw"); raw && raw->type == Value::Array) out.raw = raw->stringList();
    if (const Value* sources = v.get("sources"); sources && sources->type == Value::Array)
        for (auto& s : sources->items) {
            LibrarySource src;
            src.id = s.get("id") ? s.get("id")->str() : "";
            if (src.id.empty()) {
                err = "a source needs id";
                return false;
            }
            src.label = s.get("label") ? s.get("label")->str() : "";
            if (const Value* p = s.get("path"); p && !p->str().empty()) src.path = pathOf(p->str());
            if (const Value* r = s.get("root")) src.root = r->str("user");
            if (const Value* w = s.get("writable"); w && w->type == Value::Bool) src.writable = w->b;
            if (const Value* l = s.get("layout")) src.layout = l->str("packs");
            if (const Value* r = s.get("reserved")) src.reserved = r->stringList();
            if (const Value* i = s.get("ignore")) src.ignore = i->stringList();
            if (const Value* p = s.get("prefix"); p && p->type == Value::String) {
                src.hasPrefix = true;
                src.prefix = p->s;
            }
            if (const Value* files = s.get("files")) src.files = files->stringList();
            if (const Value* r = s.get("read"); r && r->type != Value::Null) {
                // A folder the source's files are read from by their names; a name that would leave it is not read.
                if (r->type != Value::String || r->s.empty()) {
                    err = "a source's read must be a folder";
                    return false;
                }
                std::error_code ec;
                const fs::path folder = fs::absolute(u8(pathOf(r->s)), ec).lexically_normal();
                src.read = [folder](const std::string& name, std::vector<uint8_t>& bytes) {
                    const fs::path rel = u8(name);
                    if (name.empty() || rel.has_root_name() || rel.has_root_directory()) return false;
                    for (const fs::path& part : rel)
                        if (part == "..") return false;
                    return readBytes(folder / rel, bytes);
                };
            }
            if (const Value* index = s.get("index"))
                for (auto& file : index->stringList()) {
                    std::vector<uint8_t> bytes;
                    if (!readBytes(u8(pathOf(file)), bytes)) {
                        err = "cannot read " + file;
                        return false;
                    }
                    src.index.push_back(std::move(bytes));
                }
            out.sources.push_back(std::move(src));
        }
    if (const Value* analysers = v.get("analysers"); analysers && analysers->type == Value::Array)   // tables, by the item's key
        for (auto& a : analysers->items) {
            const Value *key = a.get("key"), *version = a.get("version"), *values = a.get("values");
            if (!key || key->str().empty()) {
                err = "an analyser needs key";
                return false;
            }
            out.analysers.push_back({key->str(), version ? version->str() : "", [table = values ? *values : Value()](const AnalyserItem& item) {
                                         const Value* own = table.get(item.key);
                                         return own ? own->stringList() : std::vector<std::string>();
                                     }});
        }
    if (const Value* test = v.get("test"); test && test->type == Value::Object) {
        out.test = true;
        if (const Value* now = test->get("now"); now && now->type == Value::Number) out.testNow = (int64_t)now->n;
        const std::string hex = test->get("random") ? test->get("random")->str() : "";
        for (size_t k = 0; k + 1 < hex.size(); k += 2) out.testRandom.push_back((uint8_t)std::stoi(hex.substr(k, 2), nullptr, 16));
    }
    return true;
}

// ---- the handle -----------------------------------------------------------------------------------------------------

std::shared_ptr<Library> Library::open(const LibraryConfig& given, std::string& err) {
    if (given.userData.empty()) {
        err = "needs userData";
        return nullptr;
    }
    std::error_code ec;
    // Every path absolute from here, from the working directory as it is now: the host may change it while the
    // library runs, and a path's answers (file, dir) are absolute (section 6.1).
    LibraryConfig config = given;
    auto whole = [&](std::string& p) {
        if (p.empty() || u8(p).is_absolute()) return;
        const fs::path a = fs::absolute(u8(p), ec);
        if (!ec) p = u8s(a.lexically_normal());
    };
    whole(config.userData);
    for (auto& s : config.sources) whole(s.path);
    fs::create_directories(u8(config.userData), ec);
    if (!fs::is_directory(u8(config.userData), ec)) {
        err = "cannot make " + config.userData;
        return nullptr;
    }
    const std::string key = lowerAscii(u8s(fs::weakly_canonical(u8(config.userData), ec)));
    std::lock_guard<std::mutex> lk(registryLock);
    if (auto core = registry[key].lock(); core && core->opens > 0) {
        ++core->opens;
        return std::shared_ptr<Library>(new Library(core));
    }
    auto core = std::make_shared<Core>(config);
    core->registryKey = key;
    if (!core->openCatalog(err)) return nullptr;
    // One that another program holds is read by the first look or write that can.
    try {
        core->readState(false);
    } catch (Failure&) {
    }
    core->opens = 1;
    core->thread = std::thread([self = core] { self->run(); });
    registry[key] = core;
    return std::shared_ptr<Library>(new Library(core));
}

Library::Library(std::shared_ptr<Core> core) : core_(std::move(core)) {}

Library::~Library() {
    {
        std::lock_guard<std::mutex> lk(core_->listenersLock);
        if (listener_ >= 0) core_->listeners.erase(listener_);
    }
    bool last = false;
    {
        std::lock_guard<std::mutex> lk(registryLock);
        last = --core_->opens == 0;
        if (last) registry.erase(core_->registryKey);
    }
    if (!last) return;
    {
        std::lock_guard<std::mutex> lk(core_->m);
        core_->quit = true;
        core_->cv.notify_all();
    }
    if (std::this_thread::get_id() == core_->threadId) core_->thread.detach();
    else if (core_->thread.joinable()) core_->thread.join();
}

void Library::call(json::Value request, std::function<void(json::Value)> answer) { core_->post({std::move(request), std::move(answer)}); }

json::Value Library::callNow(json::Value request) {
    if (std::this_thread::get_id() == core_->threadId)
        return errorAnswer(request, "bad-request", "callNow on the library's own thread would wait for itself");
    auto done = std::make_shared<std::promise<Value>>();
    auto got = done->get_future();
    core_->post({std::move(request), [done](Value a) { done->set_value(std::move(a)); }});
    return got.get();
}

void Library::onEvent(std::function<void(const json::Value&)> listener) {
    std::lock_guard<std::mutex> lk(core_->listenersLock);
    if (listener_ >= 0) core_->listeners.erase(listener_);
    listener_ = -1;
    if (!listener) return;
    listener_ = core_->nextListener++;
    core_->listeners[listener_] = std::move(listener);
}

} // namespace synp
