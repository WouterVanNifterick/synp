// SPDX-License-Identifier: MIT
// synp - the library on the command line (spec/library.md, section 13):
//
//   synp --library config.json <op> [request JSON]   one request, its answer written as JSON
//   synp serve --library config.json                 a request a line from the input; each answer and event a line
//
// Bytes travel as base64 in members named bytes, both ways.
#include "synp/json.h"
#include "synp/library.h"
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <vector>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

using synp::json::Value;

namespace {

std::mutex outLock;

void writeLine(const Value& v) {
    const std::string line = synp::json::stringify(synp::json::textForm(v), 0) + "\n";
    std::lock_guard<std::mutex> lk(outLock);
    std::fwrite(line.data(), 1, line.size(), stdout);
    std::fflush(stdout);
}

int usage() {
    std::fprintf(stderr,
                 "usage: synp --library config.json <op> [request JSON]\n"
                 "       synp serve --library config.json\n");
    return 2;
}

bool readFile(const std::filesystem::path& p, std::vector<uint8_t>& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

} // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    std::string configPath, op, requestText;
    bool serve = false;
    for (int k = 1; k < argc; ++k) {
        const std::string a = argv[k];
        if (a == "--library" && k + 1 < argc) configPath = argv[++k];
        else if (a == "serve" && op.empty() && !serve) serve = true;
        else if (op.empty() && !serve) op = a;
        else if (requestText.empty() && !serve) requestText = a;
        else return usage();
    }
    if (configPath.empty() || (!serve && op.empty())) return usage();

    std::vector<uint8_t> configBytes;
    const std::filesystem::path cfg = std::filesystem::u8path(configPath);
    Value configJson;
    std::string err;
    if (!readFile(cfg, configBytes) || !synp::json::parse(configBytes, configJson, &err)) {
        std::fprintf(stderr, "synp: cannot read %s %s\n", configPath.c_str(), err.c_str());
        return 2;
    }
    synp::LibraryConfig config;
    if (!synp::LibraryConfig::fromJson(configJson, std::filesystem::absolute(cfg).parent_path().u8string(), config, err)) {
        std::fprintf(stderr, "synp: %s: %s\n", configPath.c_str(), err.c_str());
        return 2;
    }
    if (config.builder.empty()) config.builder = "synp";
    auto lib = synp::Library::open(config, err);
    if (!lib) {
        std::fprintf(stderr, "synp: cannot open the library: %s\n", err.c_str());
        return 1;
    }

    if (!serve) {
        Value request = Value::object();
        if (!requestText.empty()) {
            if (!synp::json::parse(requestText, request, &err) || request.type != Value::Object) {
                std::fprintf(stderr, "synp: the request is not a JSON object %s\n", err.c_str());
                return 2;
            }
        }
        request.set("op", Value::string(op));
        // A read waits for the first look, which a refresh does: one request on the command line answers it all.
        {
            Value refresh = Value::object();
            refresh.set("op", Value::string("refresh"));
            lib->callNow(refresh);
        }
        const Value answer = lib->callNow(synp::json::bytesForm(request));
        const std::string text = synp::json::stringify(synp::json::textForm(answer), 2) + "\n";
        std::fwrite(text.data(), 1, text.size(), stdout);
        return answer.get("ok") ? 0 : 1;
    }

    lib->onEvent([](const Value& event) { writeLine(event); });
    std::mutex waitLock;
    std::condition_variable waitDone;
    int pending = 0;
    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.find_first_not_of(" \t") == std::string::npos) continue;
        Value request;
        if (!synp::json::parse(line, request, &err) || request.type != Value::Object) {
            Value e = Value::object();
            e.set("code", Value::string("bad-request"));
            e.set("message", Value::string("not a JSON object: " + err));
            Value answer = Value::object();
            answer.set("error", e);
            writeLine(answer);
            continue;
        }
        {
            std::lock_guard<std::mutex> lk(waitLock);
            ++pending;
        }
        lib->call(synp::json::bytesForm(request), [&](Value answer) {
            writeLine(answer);
            std::lock_guard<std::mutex> lk(waitLock);
            --pending;
            waitDone.notify_all();
        });
    }
    std::unique_lock<std::mutex> lk(waitLock);
    waitDone.wait(lk, [&] { return pending == 0; });
    return 0;
}
