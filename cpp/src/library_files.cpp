// SPDX-License-Identifier: MIT
// library_files.cpp - names, paths and files as the library handles them (spec/library.md, 3.1 and 8.1): a listing's
// order, a patch's name made a file's, whole writes, renames that wait out another process, the lock between processes.
#include "library_core.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <process.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace synp::lib {

void fail(const std::string& code, const std::string& message, Value extra) {
    throw Failure{code, message, std::move(extra)};
}

std::string lowerAscii(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

std::string extOf(const std::string& name) {
    const std::string base = baseOf(name);
    const size_t dot = base.rfind('.');
    return dot == std::string::npos || dot == 0 ? std::string() : lowerAscii(base.substr(dot + 1));
}

std::string stemOf(const std::string& name) {
    const std::string base = baseOf(name);
    const size_t dot = base.rfind('.');
    return dot == std::string::npos || dot == 0 ? base : base.substr(0, dot);
}

std::string baseOf(const std::string& path) {
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string parentOf(const std::string& path) {
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

std::string joinPath(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    return a + "/" + b;
}

// The UTF-8 bytes of the first n code points of s.
static std::string firstCodePoints(const std::string& s, size_t n) {
    size_t at = 0, count = 0;
    while (at < s.size() && count < n) {
        const unsigned char c = (unsigned char)s[at];
        at += c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        ++count;
    }
    return s.substr(0, std::min(at, s.size()));
}

std::string safeName(const std::string& name) {
    std::string s;
    for (char c : name) s += std::strchr("<>:\"/\\|?*", c) || (unsigned char)c < 32 ? '_' : c;
    s = firstCodePoints(s, 100);
    while (!s.empty() && (s.back() == ' ' || s.back() == '.')) s.pop_back();
    if (s.empty()) return "Untitled";
    // A device name Windows keeps, with any extension.
    const std::string stem = lowerAscii(s.substr(0, s.find('.')));
    static const char* const devices[] = {"con", "prn", "aux", "nul"};
    bool device = false;
    for (const char* d : devices) device |= stem == d;
    if (stem.size() == 4 && (stem.rfind("com", 0) == 0 || stem.rfind("lpt", 0) == 0) && stem[3] >= '1' && stem[3] <= '9') device = true;
    if (device) {
        const size_t dot = s.find('.');
        s = dot == std::string::npos ? s + "_" : s.substr(0, dot) + "_" + s.substr(dot);
    }
    return s;
}

fs::path u8(const std::string& s) { return fs::u8path(s); }

std::string u8s(const fs::path& p) { return p.generic_u8string(); }

bool readBytes(const fs::path& p, std::vector<uint8_t>& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const std::streamoff n = f.tellg();
    if (n < 0) return false;
    f.seekg(0);
    out.resize((size_t)n);
    if (n && !f.read((char*)out.data(), n)) return false;
    return true;
}

bool canRead(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::vector<char> block(1 << 16);
    f.seekg(0, std::ios::end);
    std::streamoff left = f.tellg();
    f.seekg(0);
    while (left > 0 && f.read(block.data(), std::min(left, (std::streamoff)block.size()))) left -= f.gcount();
    return f && !left;
}

static std::atomic<unsigned> temps{0};

static int processId() {
#ifdef _WIN32
    return _getpid();
#else
    return (int)getpid();
#endif
}

static fs::path tempBeside(const fs::path& p) {
    return p.parent_path() / u8("." + p.filename().u8string() + ".tmp-" + std::to_string(processId()) + "-" + std::to_string(temps++));
}

// A rename, tried again for up to 2 s while it fails, as when another process has the file open.
static bool renameRetry(const fs::path& from, const fs::path& to, std::error_code& ec) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    for (int wait = 5;; wait = std::min(wait * 2, 200)) {
        ec.clear();
        fs::rename(from, to, ec);
        if (!ec || ec == std::errc::cross_device_link || std::chrono::steady_clock::now() >= until) return !ec;
        std::this_thread::sleep_for(std::chrono::milliseconds(wait));
    }
}

void writeWhole(const fs::path& p, const std::vector<uint8_t>& bytes) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    const fs::path temp = tempBeside(p);
    {
        std::ofstream f(temp, std::ios::binary | std::ios::trunc);
        if (!f || (!bytes.empty() && !f.write((const char*)bytes.data(), (std::streamsize)bytes.size())) || !f.flush())
            fail("io", "cannot write " + u8s(temp));
    }
    if (!renameRetry(temp, p, ec)) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        fail("io", "cannot write " + u8s(p) + ": " + ec.message());
    }
}

void moveRetry(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    if (fs::exists(fs::symlink_status(to, ec))) fail("io", "cannot move " + u8s(from) + ": " + u8s(to) + " is there");
    if (renameRetry(from, to, ec)) return;
    if (ec == std::errc::cross_device_link) {
        // Across volumes: a copy, then the original removed once the copy is whole.
        std::error_code copied;
        fs::copy(from, to, fs::copy_options::recursive, copied);
        if (!copied) {
            fs::remove_all(from, copied);
            if (!copied) return;
        }
        fail("io", "cannot move " + u8s(from) + " to " + u8s(to) + ": " + copied.message());
    }
    fail("io", "cannot move " + u8s(from) + " to " + u8s(to) + ": " + ec.message());
}

bool isLink(const fs::directory_entry& e) {
    std::error_code ec;
    const fs::file_status s = e.symlink_status(ec);
    return ec || (s.type() != fs::file_type::regular && s.type() != fs::file_type::directory);
}

bool folderEntries(const fs::path& dir, std::vector<zip::Entry>& out) {
    std::error_code ec;
    size_t bytes = 0;
    std::vector<fs::path> files;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename().u8string()[0] == '.') {
            if (it->is_directory(ec)) it.disable_recursion_pending();
            continue;
        }
        if (isLink(*it)) {
            it.disable_recursion_pending();
            continue;
        }
        if (it->is_regular_file(ec)) files.push_back(it->path());
    }
    if (ec) return false;
    for (auto& f : files) {
        zip::Entry e;
        e.name = f.lexically_relative(dir).generic_u8string();
        if (!readBytes(f, e.data)) return false;
        if (out.size() >= kMostFiles || (bytes += e.data.size()) > kMostBytes) return false;
        out.push_back(std::move(e));
    }
    return true;
}

static std::string stampLine(const fs::path& p, uintmax_t size, fs::file_time_type time) {
    return p.generic_u8string() + "|" + std::to_string(size) + "|" + std::to_string((long long)time.time_since_epoch().count()) + "\n";
}

std::string stampLine(const fs::directory_entry& e) {
    std::error_code ec;
    const uintmax_t size = e.file_size(ec);
    return stampLine(e.path(), size, e.last_write_time(ec));
}

std::string treeStamp(const fs::path& p) {
    std::error_code ec;
    std::vector<std::string> lines;
    auto line = [&](const fs::path& f) {
        const uintmax_t size = fs::file_size(f, ec);
        lines.push_back(stampLine(f, size, fs::last_write_time(f, ec)));
    };
    if (fs::is_directory(p, ec)) {
        for (fs::recursive_directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec)) {
            if (isLink(*it)) {
                it.disable_recursion_pending();
                continue;
            }
            if (it->is_regular_file(ec)) line(it->path());
        }
    } else if (fs::is_regular_file(p, ec)) {
        line(p);
    }
    std::sort(lines.begin(), lines.end());
    std::string s;
    for (auto& l : lines) s += l;
    return s;
}

std::string sha256Hex(const std::vector<uint8_t>& bytes) { return sha256(bytes.data(), bytes.size()); }

FileLock::FileLock(const fs::path& file, const std::function<void()>& waiting) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    // A while at a time, so that waiting is called and can end it.
    const auto lockedBy = [&](const std::function<bool()>& wait) {
        while (!wait()) {
            waiting();
            if (std::chrono::steady_clock::now() >= until) fail("io", "another program is writing in the library: cannot lock " + u8s(file));
        }
    };
#ifdef _WIN32
    // Asked for once, so that those who wait get it in turn.
    HANDLE h = CreateFileW(file.wstring().c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) fail("io", "cannot open " + u8s(file));
    OVERLAPPED o{};
    o.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const bool ours = LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &o) != 0;
    try {
        if (!ours && GetLastError() != ERROR_IO_PENDING) fail("io", "cannot lock " + u8s(file));
        if (!ours) lockedBy([&] { return WaitForSingleObject(o.hEvent, 20) == WAIT_OBJECT_0; });
        DWORD none = 0;
        if (!ours && !GetOverlappedResult(h, &o, &none, FALSE)) fail("io", "cannot lock " + u8s(file));
    } catch (...) {
        DWORD none = 0;
        if (CancelIo(h)) GetOverlappedResult(h, &o, &none, TRUE);   // until then it writes in o
        CloseHandle(h);
        CloseHandle(o.hEvent);
        throw;
    }
    CloseHandle(o.hEvent);
    handle_ = h;
#else
    fd_ = ::open(file.c_str(), O_RDWR | O_CREAT, 0644);
    if (fd_ < 0) fail("io", "cannot open " + u8s(file));
    try {
        lockedBy([&] {
            if (flock(fd_, LOCK_EX | LOCK_NB) == 0) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            return false;
        });
    } catch (...) {
        ::close(fd_);
        throw;
    }
#endif
}

FileLock::~FileLock() {
#ifdef _WIN32
    OVERLAPPED o{};
    UnlockFileEx((HANDLE)handle_, 0, 1, 0, &o);
    CloseHandle((HANDLE)handle_);
#else
    flock(fd_, LOCK_UN);
    ::close(fd_);
#endif
}

// ---- a pack file's files a write has not put in its work folder (8.5) -------------------------------------------

thread_local Pending* pending = nullptr;

bool Pending::has(const fs::path& p) const {
    const std::string k = keyOf(p);
    if (files.count(k)) return true;
    const auto it = files.lower_bound(k + "/");
    return it != files.end() && it->first.rfind(k + "/", 0) == 0;
}

void Pending::materialize(const fs::path& p) {
    const std::string k = keyOf(p);
    for (auto it = files.lower_bound(k); it != files.end();) {
        if (it->first != k && it->first.rfind(k + "/", 0) != 0) {
            if (it->first.compare(0, k.size(), k) != 0) break;   // past every key that starts with k
            ++it;
            continue;
        }
        std::error_code ec;
        fs::create_directories(it->second.at.parent_path(), ec);
        std::ofstream f(it->second.at, std::ios::binary | std::ios::trunc);
        const auto& b = it->second.bytes;
        if (!f || (!b.empty() && !f.write((const char*)b.data(), (std::streamsize)b.size())) || !f.flush())
            fail("io", "cannot write " + u8s(it->second.at));
        it = files.erase(it);
    }
}

void Pending::names(const fs::path& dir, std::set<std::string>& out) const {
    const std::string prefix = keyOf(dir) + "/";
    for (auto it = files.lower_bound(prefix); it != files.end() && it->first.rfind(prefix, 0) == 0; ++it) {
        const std::string rest = it->first.substr(prefix.size());
        out.insert(rest.substr(0, rest.find('/')));
    }
}

std::vector<Pending::File> Pending::under(const fs::path& dir) const {
    std::vector<File> out;
    const std::string prefix = keyOf(dir) + "/";
    for (auto it = files.lower_bound(prefix); it != files.end() && it->first.rfind(prefix, 0) == 0; ++it) out.push_back(it->second);
    return out;
}

std::vector<fs::path> Pending::pathsUnder(const fs::path& dir) const {
    std::vector<fs::path> out;
    const std::string prefix = keyOf(dir) + "/";
    for (auto it = files.lower_bound(prefix); it != files.end() && it->first.rfind(prefix, 0) == 0; ++it) out.push_back(it->second.at);
    return out;
}

void Pending::drop(const fs::path& dir) {
    const std::string prefix = keyOf(dir) + "/";
    for (auto it = files.lower_bound(prefix); it != files.end() && it->first.rfind(prefix, 0) == 0;) it = files.erase(it);
}

} // namespace synp::lib
