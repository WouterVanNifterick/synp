// SPDX-License-Identifier: MIT
// library_catalog.cpp - the catalog's file (spec/library.md, 2.2): opened whatever another process does with it, made
// again when it is damaged, kept in memory when it is out of reach; and the start of a transaction that changes it.
#include "library_core.h"
#include <sqlite3.h>
#include <algorithm>
#include <chrono>

namespace synp {

using namespace lib;

namespace {

constexpr int kOpenWaitMs = 1000;    // for another connection, when a file is opened
constexpr int kReadWaitMs = 10000;   // and by a statement after that
constexpr int kBeginWaitMs = 10000;

bool isDamage(int code) { return (code & 0xFF) == SQLITE_CORRUPT || (code & 0xFF) == SQLITE_NOTADB; }
bool isBusy(int code) { return (code & 0xFF) == SQLITE_BUSY || (code & 0xFF) == SQLITE_LOCKED; }

// A damaged database made an empty one where it is: another process may have it open, so its file is never replaced.
void emptied(const std::string& file) {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(file.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK) {
        sqlite3_busy_timeout(db, kOpenWaitMs);
        execSql(db, "SELECT 1 FROM sqlite_master");   // as SQLite asks before a reset, whatever it answers
        sqlite3_db_config(db, SQLITE_DBCONFIG_RESET_DATABASE, 1, nullptr);
        execSql(db, "VACUUM");
        sqlite3_db_config(db, SQLITE_DBCONFIG_RESET_DATABASE, 0, nullptr);
    }
    sqlite3_close(db);
}

// What is wrong inside a database, as SQLite finds it: nothing when it was stopped.
bool isBroken(sqlite3* db, const char* check) {
    sqlite3_stmt* s = nullptr;
    int code = sqlite3_prepare_v2(db, check, -1, &s, nullptr);
    bool broken = false;
    if (code == SQLITE_OK && (code = sqlite3_step(s)) == SQLITE_ROW) broken = std::string((const char*)sqlite3_column_text(s, 0)) != "ok";
    sqlite3_finalize(s);
    return broken || isDamage(code);
}

} // namespace

// SQLite's code when it does not open.
int Library::Core::openCatalogAt(const std::string& file, std::string& err) {
    if (db) sqlite3_close(db);
    db = nullptr;
    const auto failed = [&] {
        err = db ? sqlite3_errmsg(db) : "cannot open " + file;
        return db ? sqlite3_errcode(db) : SQLITE_CANTOPEN;
    };
    if (sqlite3_open_v2(file.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) return failed();
    sqlite3_busy_timeout(db, kOpenWaitMs);
    // With synchronous NORMAL a power cut may take the last changes back out of a catalog in WAL mode, never damage it;
    // the next look puts them in again. Writes that come one after another change the same pages, which a log of up to
    // 16 MB gathers before they go in the file.
    if (!execSql(db, "PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL; PRAGMA wal_autocheckpoint = 4000; PRAGMA foreign_keys = ON;")) return failed();
    const auto made = [&] { return Stmt(db, "SELECT 1 FROM meta WHERE key = 'schema'").row(); };
    if (!execSql(db, "SELECT 1 FROM sqlite_master")) return failed();
    if (!made()) {
        if (isDamage(sqlite3_errcode(db))) return failed();   // no answer, which says nothing of the table
        if (!execSql(db, "BEGIN IMMEDIATE")) return failed();
        if (!made() && !catalogTables(db, config.builder, err)) {   // not by another process meanwhile
            const int code = sqlite3_errcode(db);
            execSql(db, "ROLLBACK");
            return code ? code : SQLITE_ERROR;
        }
        if (!execSql(db, "COMMIT")) return failed();
    }
    // Who made it last is no reason to wait for who writes in it now.
    if (Stmt builder(db, "SELECT 1 FROM meta WHERE key = 'builder' AND value = ?"); !builder.text(config.builder).row()) {
        sqlite3_busy_timeout(db, 0);
        Stmt(db, "INSERT OR REPLACE INTO meta (key, value) VALUES ('builder', ?)").text(config.builder).run();
    }
    sqlite3_busy_timeout(db, kReadWaitMs);
    return SQLITE_OK;
}

bool Library::Core::openCatalog(std::string& err) {
    const std::string file = (u8(config.userData) / u8("catalog-" + std::to_string(kCatalogSchema) + ".sqlite")).u8string();
    int code = openCatalogAt(file, err);
    if (isDamage(code)) {
        sqlite3_close(db);
        db = nullptr;
        emptied(file);
        code = openCatalogAt(file, err);
    }
    // All it holds is in the sources: one that cannot be had is done without, until the next open.
    if (isDamage(code) || isBusy(code)) code = openCatalogAt(":memory:", err);
    return code == SQLITE_OK && openAnalysis(err);
}

// The answers of the analysers, which are kept when the catalog is made again.
bool Library::Core::openAnalysis(std::string& err) {
    if (config.analysers.empty()) return true;
    const std::string file = (u8(config.userData) / "analysis.sqlite").u8string();
    sqlite3_busy_timeout(db, kOpenWaitMs);
    int code = SQLITE_OK;
    const auto attached = [&](const std::string& at) {
        if (Stmt(db, "ATTACH DATABASE ? AS analysis").text(at).run() &&
            execSql(db, "PRAGMA analysis.journal_mode = WAL;"
                        "CREATE TABLE IF NOT EXISTS analysis.answers (holds TEXT NOT NULL, key TEXT NOT NULL, version TEXT NOT NULL,"
                        " value TEXT NOT NULL, PRIMARY KEY (holds, key, value)) WITHOUT ROWID;"))   // value '' for none
            return true;
        code = sqlite3_errcode(db);
        err = "cannot open " + file + ": " + sqlite3_errmsg(db);
        execSql(db, "DETACH DATABASE analysis");
        return false;
    };
    bool there = attached(file);
    if (!there && isDamage(code)) {
        emptied(file);
        there = attached(file);
    }
    if (!there && (isDamage(code) || isBusy(code))) there = attached(":memory:");
    sqlite3_busy_timeout(db, kReadWaitMs);
    return there;
}

// A catalog damaged inside opens, and then fails at what it is asked.
void Library::Core::checkCatalog() {
    const auto fileOf = [this](const char* name) {
        const char* file = sqlite3_db_filename(db, name);
        return std::string(file ? file : "");   // "" for one in memory
    };
    checking = std::thread([this, main = fileOf("main"), analysis = fileOf("analysis")] {
        const auto broken = [this](const std::string& file) {
            sqlite3* own = nullptr;
            bool is = false;
            if (!file.empty() && sqlite3_open_v2(file.c_str(), &own, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK) {
                sqlite3_busy_timeout(own, kOpenWaitMs);
                sqlite3_progress_handler(own, 4000, [](void* q) { return static_cast<std::atomic<bool>*>(q)->load() ? 1 : 0; }, &quit);
                is = isBroken(own, "PRAGMA quick_check(1)");
            }
            sqlite3_close(own);
            return is;
        };
        brokenCatalog = broken(main);
        brokenAnalysis = broken(analysis);
        if (brokenCatalog || brokenAnalysis) post({Value(), nullptr, [this] { mendCatalog(); }});
    });
}

void Library::Core::mendCatalog() {
    if (!checking.joinable()) return;
    checking.join();
    if (quit || (!brokenCatalog && !brokenAnalysis)) return;
    const std::string file = brokenCatalog ? sqlite3_db_filename(db, "main") : "";
    const std::string analysis = brokenAnalysis ? sqlite3_db_filename(db, "analysis") : "";
    sqlite3_close(db);
    db = nullptr;
    if (brokenCatalog) emptied(file);
    if (brokenAnalysis) emptied(analysis);
    std::string err;
    if (!openCatalog(err)) openCatalogAt(":memory:", err);
    catalogVersion = -1;
    lastPut = {};
    lookAround();
}

// The start of a transaction that changes the catalog. Another connection that writes in it is waited for, while the
// reads that come are answered when it is for the library's own look; one that does not let go is waited for once a look.
bool Library::Core::begin(std::string* err) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(catalogHeld ? 0 : kBeginWaitMs);
    sqlite3_busy_timeout(db, 0);
    bool begun = false;
    for (int wait = 2;; wait = std::min(wait * 2, 50)) {
        begun = execSql(db, "BEGIN IMMEDIATE", err);
        if (begun || !isBusy(sqlite3_errcode(db)) || quit) break;
        if (std::chrono::steady_clock::now() >= until) {
            catalogHeld = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(wait));
        if (ownLook) {
            sqlite3_busy_timeout(db, kReadWaitMs);
            serveReads();
            sqlite3_busy_timeout(db, 0);
        }
    }
    sqlite3_busy_timeout(db, kReadWaitMs);
    return begun;
}

} // namespace synp
