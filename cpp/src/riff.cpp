// SPDX-License-Identifier: MIT
// synp/riff.cpp - a riff's MIDI file read as format.md 3.6 says.
#include "synp/riff.h"
#include <algorithm>
#include <cstring>

namespace synp {

namespace {

constexpr int64_t kMostN = int64_t(1) << 53;   // past this, N (format.md 3.6, step 3) is refused
constexpr uint32_t kTempo = 500000;            // µs a quarter note before the first tempo event

uint32_t be(const std::vector<uint8_t>& b, size_t at, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; ++i) v = (v << 8) | b[at + (size_t)i];
    return v;
}

struct Track {
    const std::vector<uint8_t>& b;
    size_t at, end;
    bool byte(uint8_t& v) {
        if (at >= end) return false;
        v = b[at++];
        return true;
    }
    bool number(uint32_t& v) {   // a variable-length quantity, at most four bytes
        v = 0;
        for (int i = 0; i < 4; ++i) {
            uint8_t c = 0;
            if (!byte(c)) return false;
            v = (v << 7) | (c & 0x7Fu);
            if (!(c & 0x80)) return true;
        }
        return false;
    }
    bool skip(uint32_t n) {
        if (end - at < n) return false;
        at += n;
        return true;
    }
};

struct Placed {
    int64_t tick;
    unsigned track;
    size_t place;
};

bool before(const Placed& a, const Placed& b) {
    if (a.tick != b.tick) return a.tick < b.tick;
    if (a.track != b.track) return a.track < b.track;
    return a.place < b.place;
}

struct Tempo : Placed {
    uint32_t us;
};

struct Message : Placed {
    uint8_t size;
    uint8_t bytes[3];
};

} // namespace

bool readRiff(const std::vector<uint8_t>& smf, Riff& out, std::string& err) {
    out = Riff();
    auto refuse = [&](const std::string& why) {
        err = why;
        out = Riff();
        return false;
    };
    if (smf.size() < 14 || std::memcmp(smf.data(), "MThd", 4) != 0) return refuse("not a MIDI file: it does not start with MThd");
    const uint32_t headerLength = be(smf, 4, 4);
    if (headerLength < 6 || headerLength > smf.size() - 8) return refuse("not a MIDI file: its header is cut off");
    const uint32_t format = be(smf, 8, 2), tracks = be(smf, 10, 2), ppq = be(smf, 12, 2);
    if (format > 1) return refuse("a MIDI file of format " + std::to_string(format) + " is no riff");
    if (ppq & 0x8000) return refuse("a division in SMPTE frames is no riff's");
    if (ppq == 0) return refuse("not a MIDI file: a division of 0 ticks");

    std::vector<Tempo> tempi;
    std::vector<Message> messages;
    int64_t endTick = 0;
    size_t at = 8 + headerLength;
    for (unsigned t = 0; t < tracks;) {
        const std::string which = "track " + std::to_string(t + 1);
        if (smf.size() - at < 8) return refuse("the file ends before " + which);
        const uint32_t length = be(smf, at + 4, 4);
        const bool isTrack = std::memcmp(&smf[at], "MTrk", 4) == 0;
        if (smf.size() - at - 8 < length) return refuse(isTrack ? which + " is cut off" : "a chunk before " + which + " is cut off");
        if (!isTrack) {
            at += 8 + (size_t)length;
            continue;
        }
        Track r{smf, at + 8, at + 8 + (size_t)length};
        const std::string cut = which + " is cut off";
        int64_t tick = 0;
        uint8_t running = 0;
        size_t place = 0;
        while (r.at < r.end) {
            uint32_t delta = 0;
            uint8_t status = 0;
            if (!r.number(delta) || !r.byte(status)) return refuse(cut);
            tick += delta;
            if (status == 0xFF) {   // a meta event
                uint8_t type = 0;
                uint32_t n = 0;
                if (!r.byte(type) || !r.number(n) || r.end - r.at < n) return refuse(cut);
                if (type == 0x51 && n == 3) {
                    if (be(smf, r.at, 3) == 0) return refuse("not a MIDI file: a tempo of 0 in " + which);
                    tempi.push_back({{tick, t, place++}, be(smf, r.at, 3)});
                }
                r.at += n;
                running = 0;
                if (type == 0x2F) break;   // End of Track
                continue;
            }
            if (status == 0xF0 || status == 0xF7) {   // SysEx
                uint32_t n = 0;
                if (!r.number(n) || !r.skip(n)) return refuse(cut);
                running = 0;
                continue;
            }
            if (status >= 0xF0) return refuse("not a MIDI file: status byte " + std::to_string(status) + " in " + which);
            Message m{{tick, t, 0}, 0, {}};
            uint8_t first = 0;
            if (status < 0x80) {   // running status: this byte is the first data byte
                if (!running) return refuse("not a MIDI file: a data byte with no status in " + which);
                first = status;
                status = running;
            } else {
                running = status;
                if (!r.byte(first)) return refuse(cut);
            }
            const uint8_t kind = status & 0xF0;
            m.size = kind == 0xC0 || kind == 0xD0 ? 2 : 3;
            m.bytes[0] = status;
            m.bytes[1] = first;
            if (m.size == 3 && !r.byte(m.bytes[2])) return refuse(cut);
            if (m.bytes[1] >= 0x80 || (m.size == 3 && m.bytes[2] >= 0x80)) return refuse("not a MIDI file: a data byte of 80 or above in " + which);
            m.place = place++;
            // Nothing that changes the patch: a program change, a bank select (controllers 0 and 32).
            if (kind == 0xC0 || (kind == 0xB0 && (m.bytes[1] == 0 || m.bytes[1] == 32))) continue;
            messages.push_back(m);
        }
        endTick = std::max(endTick, tick);
        at += 8 + (size_t)length;
        ++t;
    }

    // The tempo map: from each tempo event's tick, N so far and the tempo that holds.
    std::stable_sort(tempi.begin(), tempi.end(), [](const Tempo& a, const Tempo& b) { return before(a, b); });
    struct Stretch {
        int64_t tick, n;
        uint32_t us;
    };
    std::vector<Stretch> map{{0, 0, kTempo}};
    for (const Tempo& e : tempi) {
        const Stretch& last = map.back();
        const int64_t ticks = e.tick - last.tick;
        if (ticks > (kMostN - last.n) / last.us) return refuse("too long a riff");
        map.push_back({e.tick, last.n + ticks * last.us, e.us});
    }
    bool tooLong = false;
    auto timeOf = [&](int64_t tick) {
        const Stretch& s = *std::prev(std::upper_bound(map.begin(), map.end(), tick, [](int64_t t, const Stretch& x) { return t < x.tick; }));
        const int64_t ticks = tick - s.tick;
        if (ticks > (kMostN - s.n) / s.us) {
            tooLong = true;
            return int64_t(0);
        }
        return (s.n + ticks * s.us) / (int64_t)ppq;
    };

    std::stable_sort(messages.begin(), messages.end(), [](const Message& a, const Message& b) { return before(a, b); });
    out.events.reserve(messages.size());
    for (const Message& m : messages) {
        RiffEvent e;
        e.us = timeOf(m.tick);
        e.size = m.size;
        std::memcpy(e.bytes, m.bytes, sizeof e.bytes);
        out.events.push_back(e);
    }
    out.length = timeOf(endTick);
    if (tooLong) return refuse("too long a riff");
    err.clear();
    return true;
}

json::Value riffAnswers(const Patch& patch) {
    using json::Value;
    Value list = Value::array();
    const Value* riffs = patch.meta.get("riffs");
    if (!riffs || riffs->type != Value::Array) return list;
    for (auto& given : riffs->items) {
        const Value* file = given.get("file");
        if (given.type != Value::Object || !file || file->type != Value::String) continue;
        Value one = Value::object();
        if (const Value* name = given.get("name")) one.set("name", *name);
        one.set("file", *file);
        if (const Value* from = given.get("from")) one.set("from", *from);
        Riff riff;
        std::string err;
        const zip::Entry* entry = patch.entry(file->s);
        if (!entry) err = "the patch holds no " + file->s;
        else if (readRiff(entry->data, riff, err)) {
            one.set("length", Value::number((double)riff.length));
            Value events = Value::array();
            for (const RiffEvent& e : riff.events) {
                Value ev = Value::array();
                ev.items.push_back(Value::number((double)e.us));
                for (int i = 0; i < e.size; ++i) ev.items.push_back(Value::number(e.bytes[i]));
                events.items.push_back(std::move(ev));
            }
            one.set("events", std::move(events));
        }
        if (!err.empty() && !one.get("events")) {
            Value e = Value::object();
            e.set("code", Value::string("bad-riff"));
            e.set("message", Value::string(err));
            one.set("error", std::move(e));
        }
        list.items.push_back(std::move(one));
    }
    return list;
}

} // namespace synp
