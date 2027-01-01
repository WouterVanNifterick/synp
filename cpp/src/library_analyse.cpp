// SPDX-License-Identifier: MIT
// library_analyse.cpp - the tags analysers work out (spec/library.md, 11.2): the items without an answer found, the
// analysers called on a thread of their own, and their answers kept in analysis.sqlite and put in the catalog.
#include "library_tx.h"
#include <algorithm>
#include <cstdint>

namespace synp {

using namespace lib;

namespace {

// What an item's answers are kept by: i the item, q the patch or bank it is in.
const std::string kHolds = "coalesce(i.content, CASE WHEN i.key GLOB 'h:*' THEN i.key END, q.content || '#' || i.entry)";
const std::string kItems = " FROM items i LEFT JOIN items q ON q.id = i.parent ";

struct Work {
    int64_t id = 0;
    std::string holds;
    std::vector<size_t> by;                          // the analysers that have not answered
    AnalyserItem item;
    std::vector<std::vector<std::string>> answers;   // theirs, in the order of by
};

} // namespace

bool Library::Core::openAnalysis(std::string& err) {
    if (config.analysers.empty()) return true;
    const std::string file = u8s(u8(config.userData) / "analysis.sqlite");
    if (!Stmt(db, "ATTACH DATABASE ? AS analysis").text(file).run()) {
        err = "cannot open " + file;
        return false;
    }
    return execSql(db, "PRAGMA analysis.journal_mode = WAL;"
                       "CREATE TABLE IF NOT EXISTS analysis.answers (holds TEXT NOT NULL, key TEXT NOT NULL, version TEXT NOT NULL,"
                       " value TEXT NOT NULL, PRIMARY KEY (holds, key, value)) WITHOUT ROWID;", &err);   // value '' for none
}

void Library::Core::putAnswers(int64_t from, int64_t to) {
    const std::string answered = kItems + "CROSS JOIN analysis.answers a WHERE a.holds = " + kHolds +
                                 " AND a.key = ? AND a.version = ? AND a.value <> '' AND i.id >= ? AND i.id < ?";
    for (auto& a : config.analysers) {
        Stmt(db, ("DELETE FROM tags WHERE source = 'generated' AND key = ? AND item IN (SELECT i.id" + answered + ")").c_str())
            .text(a.key).text(a.key).text(a.version).number(from).number(to).run();
        Stmt(db, ("INSERT INTO tags (item, source, key, value) SELECT i.id, 'generated', a.key, a.value" + answered).c_str())
            .text(a.key).text(a.version).number(from).number(to).run();
    }
}

void Library::Core::analyse(Job job) {
    if (analysing.joinable()) return analyses.push_back(std::move(job));
    auto work = std::make_shared<std::vector<Work>>();
    const Value found = answered(job.request, [&] {
        if (config.analysers.empty()) {
            Value extra = Value::object();
            extra.set("service", Value::string("analyser"));
            fail("no-service", "no analyser is given", extra);
        }
        const size_t limit = (size_t)std::clamp<int64_t>(optNumber(job.request, "limit", 1), 1, 10000);
        // Items from..to that analyser k has not answered for: each one's id and what it holds.
        const auto unanswered = [&](int64_t from, int64_t to, const std::function<void(int64_t, std::string, size_t)>& each) {
            for (size_t k = 0; k < config.analysers.size(); ++k) {
                Stmt s(db, ("SELECT i.id, " + kHolds + " AS what" + kItems + "WHERE i.id BETWEEN ? AND ? AND i.kind NOT IN ('bank', 'file') AND what IS NOT NULL "
                            "AND NOT EXISTS (SELECT 1 FROM analysis.answers a WHERE a.holds = what AND a.key = ? AND a.version = ?)").c_str());
                s.number(from).number(to).text(config.analysers[k].key).text(config.analysers[k].version);
                while (s.row()) each(s.i64(0), s.str(1), k);
            }
        };
        Catalog cat(db);
        // Looked for once and gone through by the requests after it, as looking takes long in a large catalog.
        const Value* asked = job.request.get("query");
        const std::string text = asked ? json::stringify(*asked, 0) : "";
        if (waiting.empty() || waitingQuery != text) {
            CatalogQuery query;
            stateQuery(asked, query);
            const std::vector<int64_t> hits = cat.hitsOf(query, false);
            std::map<int64_t, std::string> found;
            unanswered(0, INT64_MAX, [&](int64_t id, std::string holds, size_t) {
                if (std::binary_search(hits.begin(), hits.end(), id)) found[id] = std::move(holds);
            });
            std::set<std::string> seen;   // items that hold the same are one
            waiting.clear();
            for (auto& [id, holds] : found)
                if (seen.insert(holds).second) waiting.push_back(id);
            waitingQuery = text;
        }
        while (!waiting.empty() && work->size() < limit) {
            Work w;
            w.id = waiting.front();
            waiting.pop_front();
            unanswered(w.id, w.id, [&](int64_t, std::string holds, size_t k) {
                w.holds = std::move(holds);
                w.by.push_back(k);
            });
            if (w.by.empty()) continue;
            const CatalogRow row = cat.rowsOf({w.id}).at(0);
            w.item.key = row.key;
            w.item.kind = row.kind;
            w.item.synth = row.synth;
            const PackInfo* p = packOf(row.pack);
            std::vector<uint8_t> bytes;
            bool folder = false;
            Patch patch;
            std::string err;
            if (!p || !fileBytes(*p, row.file, bytes, folder)) continue;   // the next time it is looked for
            const std::string ext = extOf(row.file);
            if (ext != "synp" && ext != "fsvr") {
                w.item.loads.push_back({ext, loadOf(baseOf(row.file), "", bytes, (int)row.entry)});
            } else if (synp::read(bytes, patch, err)) {
                if (row.entry >= 0) w.item.loads.push_back({"sysex", loadOf("patch.syx", row.synth, sysex(patch), (int)row.entry)});
                else
                    for (auto& load : loads(patch)) {
                        w.item.loads.push_back({load.type, {}});
                        for (auto& pay : load.files)
                            if (const zip::Entry* e = patch.entry(pay.file))
                                w.item.loads.back().bytes.insert(w.item.loads.back().bytes.end(), e->data.begin(), e->data.end());
                    }
            }
            if (!w.item.loads.empty()) work->push_back(std::move(w));
        }
        Value ok = Value::object();
        ok.set("done", Value::number(0));
        ok.set("left", Value::number((double)waiting.size()));
        return ok;
    });
    if (work->empty()) {
        if (job.answer) job.answer(found);
        return;
    }
    // Back on the library's thread, with what the analysers answered.
    auto then = [this, work, job = std::move(job)] {
        if (analysing.joinable()) analysing.join();
        const Value out = answered(job.request, [&] {
            size_t done = 0;
            std::set<std::string> slugs;
            Value keys = Value::array();
            std::string err;
            if (!execSql(db, "BEGIN IMMEDIATE", &err)) fail("io", err);
            Words words(db);
            for (auto& w : *work) {
                if (w.answers.size() < w.by.size()) break;   // the library closes
                ++done;
                keys.items.push_back(Value::string(w.item.key));
                for (size_t n = 0; n < w.by.size(); ++n) {
                    const Analyser& a = config.analysers[w.by[n]];
                    Stmt(db, "DELETE FROM analysis.answers WHERE holds = ? AND key = ?").text(w.holds).text(a.key).run();
                    if (w.answers[n].empty()) w.answers[n].push_back("");
                    for (auto& value : w.answers[n])
                        Stmt(db, "INSERT OR IGNORE INTO analysis.answers (holds, key, version, value) VALUES (?, ?, ?, ?)")
                            .text(w.holds).text(a.key).text(a.version).text(value).run();
                }
                // Every item that holds it, and the entries of a patch that does: putAnswers takes the ones it is for.
                std::vector<int64_t> ids;
                Stmt s(db, "SELECT i.id, p.slug FROM items i JOIN packs p ON p.id = i.pack "
                           "WHERE i.content = ? OR i.key = ? OR i.parent IN (SELECT id FROM items WHERE content = ?)");
                s.text(w.holds).text(w.holds).text(w.holds.substr(0, w.holds.find('#')));
                while (s.row()) ids.push_back(s.i64(0)), slugs.insert(s.str(1));
                for (int64_t id : ids) {
                    words.out(id);
                    putAnswers(id, id + 1);
                    words.in(id);
                }
            }
            if (!execSql(db, "COMMIT", &err)) {
                execSql(db, "ROLLBACK");
                fail("io", err);
            }
            Value ev = Value::object();
            ev.set("event", Value::string("changed"));
            ev.set("packs", Value::strings({slugs.begin(), slugs.end()}));
            ev.set("keys", keys);
            ev.set("why", Value::string("analyse"));
            if (done) send(ev);
            Value ok = Value::object();
            ok.set("done", Value::number((double)done));
            ok.set("left", Value::number((double)(waiting.size() + work->size() - done)));
            return ok;
        });
        if (job.answer) job.answer(out);
        while (!quit && !analysing.joinable() && !analyses.empty()) {
            Job next = std::move(analyses.front());
            analyses.pop_front();
            analyse(std::move(next));
        }
    };
    analysing = std::thread([this, work, then = std::move(then)] {
        for (auto& w : *work)
            for (size_t k : w.by) {
                if (quit) break;
                std::vector<std::string> values;
                try {
                    values = config.analysers[k].values(w.item);
                } catch (...) {
                }
                w.answers.push_back(std::move(values));
            }
        std::lock_guard<std::mutex> lk(m);
        jobs.push_back({Value(), nullptr, then});
        cv.notify_all();
    });
}

} // namespace synp
