// SPDX-License-Identifier: MIT
// library_conformance - runs synp's conformance/library/cases.json (spec/library.md, section 14) on the C++ library:
// in the program, through two opens of one library, and through `synp serve`.
//
//   synp_library_conformance <synp root> <work folder> [--serve <synp executable>] [--only <text in a case's name>]
#include "synp/json.h"
#include "synp/library.h"
#include "synp/zip.h"
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using synp::json::Value;

namespace {

bool readFile(const fs::path& p, std::vector<uint8_t>& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

bool writeFile(const fs::path& p, const std::vector<uint8_t>& bytes) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    return f && f.write((const char*)bytes.data(), (std::streamsize)bytes.size());
}

std::vector<uint8_t> bytesOf(const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); }

bool hexBytes(const std::string& hex, std::vector<uint8_t>& out) {
    out.clear();
    if (hex.size() % 2) return false;
    for (size_t k = 0; k < hex.size(); k += 2) out.push_back((uint8_t)std::stoi(hex.substr(k, 2), nullptr, 16));
    return true;
}

// Whether an answer holds what expect gives (section 14): members recursively, arrays element by element, an error's
// message not compared.
bool matches(const Value& got, const Value& want, const std::string& at, std::string& why, bool inError = false) {
    // { "endsWith": text }: a string that ends with it, a '\\' read as '/' (an absolute path's end).
    if (const Value* end = want.type == Value::Object && want.members.size() == 1 ? want.get("endsWith") : nullptr;
        end && end->type == Value::String) {
        std::string s = got.type == Value::String ? got.str() : "";
        std::replace(s.begin(), s.end(), '\\', '/');
        if (got.type != Value::String || s.size() < end->str().size() || s.compare(s.size() - end->str().size(), end->str().size(), end->str()) != 0) {
            why = at + " is " + synp::json::stringify(got, 0) + ", which does not end with " + end->str();
            return false;
        }
        return true;
    }
    if (want.type == Value::Object) {
        if (got.type != Value::Object) {
            why = at + " is not an object: " + synp::json::stringify(got, 0);
            return false;
        }
        for (auto& m : want.members) {
            if (inError && m.first == "message") continue;
            const Value* g = got.get(m.first);
            if (!g) {
                why = at + "." + m.first + " is missing in " + synp::json::stringify(got, 0);
                return false;
            }
            if (!matches(*g, m.second, at + "." + m.first, why, m.first == "error")) return false;
        }
        return true;
    }
    if (want.type == Value::Array) {
        if (got.type != Value::Array || got.items.size() != want.items.size()) {
            why = at + " should have " + std::to_string(want.items.size()) + " elements: " + synp::json::stringify(got, 0);
            return false;
        }
        for (size_t k = 0; k < want.items.size(); ++k)
            if (!matches(got.items[k], want.items[k], at + "[" + std::to_string(k) + "]", why)) return false;
        return true;
    }
    if (synp::json::stringify(got, 0) != synp::json::stringify(want, 0)) {
        why = at + " is " + synp::json::stringify(got, 0) + ", not " + synp::json::stringify(want, 0);
        return false;
    }
    return true;
}

// The sources' files, those under a source's .synp-trash/ aside, by their paths from the case's folder.
std::map<std::string, std::vector<uint8_t>> treeOf(const fs::path& folder, const std::vector<std::string>& sources) {
    std::map<std::string, std::vector<uint8_t>> out;
    for (auto& s : sources) {
        std::error_code ec;
        const fs::path root = folder / fs::u8path(s);
        for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            const fs::path rel = it->path().lexically_relative(root);
            if (rel.begin() != rel.end() && rel.begin()->u8string() == ".synp-trash") {
                it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(ec)) continue;
            std::vector<uint8_t> bytes;
            readFile(it->path(), bytes);
            out[s + "/" + rel.generic_u8string()] = std::move(bytes);
        }
    }
    return out;
}

// What a tree entry of a case holds; json entries are compared as answers are.
bool entryBytes(const Value& spec, const fs::path& vectors, std::vector<uint8_t>& out, std::string& why) {
    if (const Value* j = spec.get("json")) {
        out = bytesOf(synp::json::stringify(*j, 2) + "\n");
        return true;
    }
    if (const Value* t = spec.get("text")) {
        out = bytesOf(t->str());
        return true;
    }
    if (const Value* h = spec.get("hex")) return hexBytes(h->str(), out) || (why = "bad hex", false);
    if (const Value* f = spec.get("from")) {
        const fs::path p = vectors / fs::u8path(f->str());
        if (readFile(p, out)) return true;
        why = "cannot read " + p.u8string();
        return false;
    }
    why = "a tree entry needs json, text, hex or from";
    return false;
}

// `synp serve` as a child process, a line at a time each way.
class Child {
public:
    bool start(const std::string& exe, const std::string& config) {
#ifdef _WIN32
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
        HANDLE inRead, inWrite, outRead, outWrite;
        if (!CreatePipe(&inRead, &inWrite, &sa, 0) || !CreatePipe(&outRead, &outWrite, &sa, 0)) return false;
        SetHandleInformation(inWrite, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW si{};
        si.cb = sizeof si;
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = inRead;
        si.hStdOutput = outWrite;
        si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        std::wstring line = L"\"" + fs::u8path(exe).wstring() + L"\" serve --library \"" + fs::u8path(config).wstring() + L"\"";
        PROCESS_INFORMATION pi{};
        const BOOL ok = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi);
        CloseHandle(inRead);
        CloseHandle(outWrite);
        if (!ok) {
            CloseHandle(inWrite);
            CloseHandle(outRead);
            return false;
        }
        CloseHandle(pi.hThread);
        proc_ = pi.hProcess;
        in_ = inWrite;
        out_ = outRead;
        return true;
#else
        int toChild[2], fromChild[2];
        if (pipe(toChild) || pipe(fromChild)) return false;
        pid_ = fork();
        if (pid_ < 0) return false;
        if (pid_ == 0) {
            dup2(toChild[0], 0);
            dup2(fromChild[1], 1);
            close(toChild[1]);
            close(fromChild[0]);
            execl(exe.c_str(), exe.c_str(), "serve", "--library", config.c_str(), (char*)nullptr);
            _exit(127);
        }
        close(toChild[0]);
        close(fromChild[1]);
        in_ = toChild[1];
        out_ = fromChild[0];
        signal(SIGPIPE, SIG_IGN);
        return true;
#endif
    }
    bool writeLine(const std::string& text) {
        const std::string line = text + "\n";
#ifdef _WIN32
        DWORD n = 0;
        return WriteFile(in_, line.data(), (DWORD)line.size(), &n, nullptr) && n == line.size();
#else
        return write(in_, line.data(), line.size()) == (ssize_t)line.size();
#endif
    }
    bool readLine(std::string& line) {
        for (;;) {
            const size_t nl = buffer_.find('\n');
            if (nl != std::string::npos) {
                line = buffer_.substr(0, nl);
                buffer_.erase(0, nl + 1);
                return true;
            }
            char chunk[4096];
#ifdef _WIN32
            DWORD n = 0;
            if (!ReadFile(out_, chunk, sizeof chunk, &n, nullptr) || n == 0) return false;
#else
            const ssize_t n = read(out_, chunk, sizeof chunk);
            if (n <= 0) return false;
#endif
            buffer_.append(chunk, (size_t)n);
        }
    }
    int finish() {
#ifdef _WIN32
        if (!proc_) return -1;
        CloseHandle(in_);
        std::string rest;
        while (readLine(rest)) {
        }
        WaitForSingleObject(proc_, 30000);
        DWORD code = 1;
        GetExitCodeProcess(proc_, &code);
        CloseHandle(out_);
        CloseHandle(proc_);
        proc_ = nullptr;
        return (int)code;
#else
        if (pid_ <= 0) return -1;
        close(in_);
        std::string rest;
        while (readLine(rest)) {
        }
        int status = 0;
        waitpid(pid_, &status, 0);
        close(out_);
        pid_ = -1;
        return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
#endif
    }
    ~Child() { finish(); }

private:
#ifdef _WIN32
    HANDLE proc_ = nullptr, in_ = nullptr, out_ = nullptr;
#else
    pid_t pid_ = -1;
    int in_ = -1, out_ = -1;
#endif
    std::string buffer_;
};

struct Run {
    int passed = 0, failed = 0;
};

// One case, in the program or through serve. Answers why it failed, "" when it passed.
std::string runCase(const Value& kase, const fs::path& root, const fs::path& folder, const std::string& serveExe) {
    const fs::path vectors = root / "conformance" / "library";
    std::error_code ec;
    fs::remove_all(folder, ec);
    fs::create_directories(folder, ec);
    std::vector<std::string> sourceIds;
    Value config = Value::object();
    config.set("format", Value::string("synp-library"));
    config.set("version", Value::number(1));
    config.set("userData", Value::string((folder / "userData").generic_u8string()));
    config.set("builder", Value::string("synp conformance"));
    config.set("watch", Value::number(0));
    Value test = Value::object();
    test.set("now", Value::number(1765400000000.0));
    test.set("random", Value::string("0123456789abcdef"));
    config.set("test", kase.get("test") ? *kase.get("test") : test);
    Value sources = Value::array();
    if (const Value* list = kase.get("sources"))
        for (auto& s : list->items) {
            Value src = s;
            const std::string id = s.get("id") ? s.get("id")->str() : "";
            sourceIds.push_back(id);
            if (!s.get("path") || s.get("path")->type != Value::Null) src.set("path", Value::string((folder / fs::u8path(id)).generic_u8string()));
            fs::create_directories(folder / fs::u8path(id), ec);
            if (const Value* index = s.get("index")) {
                Value paths = Value::array();
                for (auto& i : index->stringList()) paths.items.push_back(Value::string((vectors / fs::u8path(i)).generic_u8string()));
                src.set("index", paths);
            }
            sources.items.push_back(src);
        }
    config.set("sources", sources);
    // A case's own members of the config (history, journal ...), over these.
    if (const Value* own = kase.get("config"); own && own->type == Value::Object)
        for (auto& m : own->members) config.set(m.first, m.second);
    const auto put = [&](const Value* files) -> std::string {
        if (files)
            for (auto& m : files->members) {
                std::vector<uint8_t> bytes;
                std::string why;
                if (!entryBytes(m.second, vectors, bytes, why)) return "tree " + m.first + ": " + why;
                if (!writeFile(folder / fs::u8path(m.first), bytes)) return "cannot write " + m.first;
            }
        return "";
    };
    if (const std::string bad = put(kase.get("tree")); !bad.empty()) return bad;
    const auto start = treeOf(folder, sourceIds);
    const std::string configPath = (folder / "config.json").generic_u8string();
    writeFile(fs::u8path(configPath), bytesOf(synp::json::stringify(config, 2) + "\n"));

    std::shared_ptr<synp::Library> lib, second;
    std::unique_ptr<Child> child;
    if (serveExe.empty()) {
        synp::LibraryConfig cfg;
        std::string err;
        if (!synp::LibraryConfig::fromJson(config, folder.generic_u8string(), cfg, err)) return "config: " + err;
        lib = synp::Library::open(cfg, err);
        if (!lib) return "open: " + err;
        second = synp::Library::open(cfg, err);   // the same library, counted
        if (!second) return "second open: " + err;
    } else {
        child = std::make_unique<Child>();
        if (!child->start(serveExe, configPath)) return "cannot start " + serveExe;
    }

    const Value* steps = kase.get("steps");
    size_t n = 0;
    for (auto& step : steps ? steps->items : std::vector<Value>{}) {
        const std::string at = "step " + std::to_string(n) + " (" + (step.get("request") && step.get("request")->get("op") ? step.get("request")->get("op")->str() : "") + ")";
        if (const std::string bad = put(step.get("outside")); !bad.empty()) return at + ": " + bad;
        const Value request = step.get("request") ? *step.get("request") : Value::object();
        Value answer;
        if (child) {
            if (!child->writeLine(synp::json::stringify(request, 0))) return at + ": serve took no request";
            for (;;) {
                std::string line;
                if (!child->readLine(line)) return at + ": serve gave no answer";
                Value v;
                if (!synp::json::parse(line, v)) return at + ": serve wrote " + line;
                if (v.get("event")) continue;
                answer = v;
                break;
            }
        } else {
            synp::Library& to = n % 2 ? *second : *lib;
            answer = synp::json::textForm(to.callNow(synp::json::bytesForm(request)));
        }
        std::string why;
        if (const Value* expect = step.get("expect"); expect && !matches(answer, *expect, "answer", why)) return at + ": " + why;
        if (const Value* tree = step.get("tree"))
            for (auto& m : tree->members) {
                std::vector<uint8_t> got;
                if (!readFile(folder / fs::u8path(m.first), got)) return at + ": " + m.first + " is not there";
                // One file's bytes against what the case says of them: json, or the bytes of text, hex or from.
                auto check = [&](const std::string& name, const std::vector<uint8_t>& bytes, const Value& spec) -> std::string {
                    if (const Value* j = spec.get("json")) {
                        Value v;
                        if (!synp::json::parse(bytes, v)) return name + " is not JSON";
                        return matches(v, *j, name, why) ? std::string() : why;
                    }
                    std::vector<uint8_t> want;
                    if (!entryBytes(spec, vectors, want, why)) return why;
                    return bytes == want ? std::string() : name + " holds other bytes";
                };
                if (const Value* z = m.second.get("zip")) {
                    // A zip's entries by their names, each checked as a file is; { "absent": true } one it must not hold.
                    std::vector<synp::zip::Entry> entries;
                    if (!synp::zip::read(got, entries)) return at + ": " + m.first + " is not a zip";
                    for (auto& e : z->members) {
                        const std::string name = m.first + ":" + e.first;
                        const auto it = std::find_if(entries.begin(), entries.end(), [&](const synp::zip::Entry& x) { return x.name == e.first; });
                        const Value* absent = e.second.get("absent");
                        if (absent && absent->b) {
                            if (it != entries.end()) return at + ": " + name + " should not be there";
                            continue;
                        }
                        if (it == entries.end()) return at + ": " + name + " is not there";
                        if (const Value* when = e.second.get("modified"); when && when->str() != it->modified)
                            return at + ": " + name + " is dated " + it->modified + ", not " + when->str();
                        if (!e.second.get("json") && !e.second.get("hex") && !e.second.get("text") && !e.second.get("from")) continue;
                        if (const std::string bad = check(name, it->data, e.second); !bad.empty()) return at + ": " + bad;
                    }
                    continue;
                }
                if (const std::string bad = check(m.first, got, m.second); !bad.empty()) return at + ": " + bad;
            }
        if (const Value* absent = step.get("absent"))
            for (auto& p : absent->stringList())
                if (fs::exists(folder / fs::u8path(p), ec)) return at + ": " + p + " should not be there";
        if (const Value* h = step.get("treeHash"); h && h->str() == "start") {
            const auto now = treeOf(folder, sourceIds);
            if (now != start) {
                std::string diff;
                for (auto& f : start)
                    if (!now.count(f.first)) diff += " missing " + f.first + ";";
                    else if (now.at(f.first) != f.second) diff += " changed " + f.first + ";";
                for (auto& f : now)
                    if (!start.count(f.first)) diff += " new " + f.first + ";";
                return at + ": the tree is not as it was:" + diff;
            }
        }
        ++n;
    }
    if (child && child->finish() != 0) return "serve did not end well";
    return "";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: synp_library_conformance <synp root> <work folder> [--serve <synp executable>] [--only <text>]\n");
        return 2;
    }
    const fs::path root = fs::u8path(argv[1]);
    // Absolute, as the paths the configs give are read from each config's own folder (spec/library.md, section 2).
    const fs::path work = fs::absolute(fs::u8path(argv[2])).lexically_normal();
    std::string serveExe, only;
    for (int k = 3; k + 1 < argc; k += 2) {
        const std::string a = argv[k];
        if (a == "--serve") serveExe = argv[k + 1];
        else if (a == "--only") only = argv[k + 1];
    }
    std::vector<uint8_t> bytes;
    Value cases;
    if (!readFile(root / "conformance" / "library" / "cases.json", bytes) || !synp::json::parse(bytes, cases)) {
        std::fprintf(stderr, "cannot read conformance/library/cases.json\n");
        return 2;
    }
    Run run;
    size_t k = 0;
    const Value* list = cases.get("cases");
    for (auto& kase : list ? list->items : std::vector<Value>{}) {
        const std::string name = kase.get("name") ? kase.get("name")->str() : "";
        ++k;
        if (!only.empty() && name.find(only) == std::string::npos) continue;
        const std::string why = runCase(kase, root, work / std::to_string(k), serveExe);
        if (why.empty()) {
            ++run.passed;
        } else {
            ++run.failed;
            std::printf("FAIL %s: %s\n", name.c_str(), why.c_str());
        }
    }
    std::printf("library%s: %d of %d cases\n", serveExe.empty() ? "" : " (serve)", run.passed, run.passed + run.failed);
    return run.failed ? 1 : 0;
}
