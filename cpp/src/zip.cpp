// SPDX-License-Identifier: MIT
// synp/zip.cpp - zip archives read and written, their entries stored or deflated.
#include "synp/zip.h"
#include "synp/json.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <queue>

namespace synp::zip {

namespace {

constexpr uint32_t kLocal   = 0x04034b50;   // a file's own header, before its bytes
constexpr uint32_t kCentral = 0x02014b50;   // its entry in the directory at the end
constexpr uint32_t kEnd     = 0x06054b50;   // the end record, which says where the directory is
constexpr size_t   kLocalSize = 30, kCentralSize = 46, kEndSize = 22;
constexpr int      kStored = 0, kDeflated = 8;
constexpr uint16_t kUtf8Names = 0x0800, kEncrypted = 0x0001;
constexpr uint16_t kVersion = 20;
constexpr size_t   kMost = 64u << 20;       // what one archive may unpack to: a patch file is a few kilobytes

uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

void put16(std::vector<uint8_t>& o, uint32_t v) { o.push_back((uint8_t)v); o.push_back((uint8_t)(v >> 8)); }
void put32(std::vector<uint8_t>& o, uint32_t v) { put16(o, v & 0xFFFF); put16(o, v >> 16); }

constexpr uint32_t kZeroDos = 0x00210000u;   // 1980-01-01 00:00 as a DOS date (high 16 bits) and time

std::string timeText(int y, int mo, int d, int h, int mi, int s) {
    char t[32];
    std::snprintf(t, sizeof t, "%04d-%02d-%02dT%02d:%02d:%02d", y, mo, d, h, mi, s);
    return t;
}

// A DOS date and time as yyyy-mm-ddThh:mm:ss, the fields as they are.
std::string timeOfDos(uint16_t date, uint16_t time) {
    return timeText(1980 + (date >> 9), (date >> 5) & 15, date & 31, time >> 11, (time >> 5) & 63, (time & 31) * 2);
}

// yyyy-mm-ddThh:mm:ss as a DOS date and time, seconds rounded down to even. A time a zip cannot hold, before 1980 or
// after 2107, or not in that form, is the zip's zero.
uint32_t dosOf(const std::string& t) {
    if (t.size() != 19 || t[4] != '-' || t[7] != '-' || t[10] != 'T' || t[13] != ':' || t[16] != ':') return kZeroDos;
    for (size_t k : {0, 1, 2, 3, 5, 6, 8, 9, 11, 12, 14, 15, 17, 18})
        if (t[k] < '0' || t[k] > '9') return kZeroDos;
    auto num = [&](size_t at, size_t n) {
        int v = 0;
        for (size_t k = 0; k < n; ++k) v = v * 10 + (t[at + k] - '0');
        return v;
    };
    const int y = num(0, 4), mo = num(5, 2), d = num(8, 2), h = num(11, 2), mi = num(14, 2), s = num(17, 2);
    if (y < 1980 || y > 2107 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 59) return kZeroDos;
    return (uint32_t)((y - 1980) << 9 | mo << 5 | d) << 16 | (uint32_t)(h << 11 | mi << 5 | s >> 1);
}

} // namespace

const char* const kTimeZero = "1980-01-01T00:00:00";

std::string timeOf(int64_t ms, bool local) {
    const std::time_t t = (std::time_t)(ms / 1000 - (ms < 0 && ms % 1000 ? 1 : 0));
    std::tm tm{};
#ifdef _WIN32
    if (local ? localtime_s(&tm, &t) : gmtime_s(&tm, &t)) return kTimeZero;
#else
    if (!(local ? localtime_r(&t, &tm) : gmtime_r(&t, &tm))) return kTimeZero;
#endif
    return timeText(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
}

std::string now() { return timeOf((int64_t)std::time(nullptr) * 1000, true); }

std::string newest(const std::vector<Entry>& entries) {
    std::string best;
    for (auto& e : entries)
        if (e.modified > best && e.modified != kTimeZero) best = e.modified;
    return best;
}

uint32_t crc32(const std::vector<uint8_t>& d) {
    struct Table {
        uint32_t t[256];
        Table() {
            for (uint32_t i = 0; i < 256; ++i) {
                uint32_t c = i;
                for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
                t[i] = c;
            }
        }
    };
    static const Table table;
    uint32_t c = 0xFFFFFFFFu;
    for (uint8_t b : d) c = table.t[(c ^ b) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

namespace {

// ---- inflate (RFC 1951) ---------------------------------------------------------------------------------

struct Bits {
    const uint8_t* p;
    size_t n, at = 0;
    uint32_t held = 0;
    int count = 0;
    bool ended = false;   // it asked for bits past the end

    int get(int need) {
        uint32_t v = held;
        while (count < need) {
            if (at >= n) { ended = true; return 0; }
            v |= (uint32_t)p[at++] << count;
            count += 8;
        }
        held = v >> need;
        count -= need;
        return (int)(v & ((1u << need) - 1));
    }
};

constexpr int kMaxBits = 15, kLengthCodes = 286, kDistanceCodes = 30, kFixedCodes = 288, kOrderCodes = 19;

// A canonical Huffman code: how many codes there are of each length, and the symbols in code order.
struct Huffman {
    short count[kMaxBits + 1];
    short symbol[kFixedCodes];
};

// Negative when the lengths say more codes than fit, 0 for a complete code, positive for an incomplete one.
int build(Huffman& h, const short* length, int n) {
    std::memset(h.count, 0, sizeof h.count);
    for (int s = 0; s < n; ++s) h.count[length[s]]++;
    if (h.count[0] == n) return 0;
    int left = 1;
    for (int len = 1; len <= kMaxBits; ++len) {
        left = (left << 1) - h.count[len];
        if (left < 0) return left;
    }
    short at[kMaxBits + 1];
    at[1] = 0;
    for (int len = 1; len < kMaxBits; ++len) at[len + 1] = (short)(at[len] + h.count[len]);
    for (int s = 0; s < n; ++s)
        if (length[s]) h.symbol[at[length[s]]++] = (short)s;
    return left;
}

int decode(Bits& in, const Huffman& h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= kMaxBits; ++len) {
        code |= in.get(1);
        if (in.ended) return -1;
        const int count = h.count[len];
        if (code - count < first) return h.symbol[index + (code - first)];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    return -1;
}

// A match's length (3 to 258) and distance (1 to 32768) as a code and the extra bits after it, both ways.
const short lengthBase[29]    = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const short lengthExtra[29]   = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const int   distanceBase[30]  = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
const short distanceExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
constexpr int kEndOfBlock = 256;

bool codes(Bits& in, std::vector<uint8_t>& out, const Huffman& lengths, const Huffman& distances, size_t limit) {
    for (;;) {
        int s = decode(in, lengths);
        if (s < 0) return false;
        if (s == kEndOfBlock) return true;
        if (s < kEndOfBlock) {
            out.push_back((uint8_t)s);
        } else {
            s -= kEndOfBlock + 1;
            if (s >= 29) return false;
            int run = lengthBase[s] + in.get(lengthExtra[s]);
            s = decode(in, distances);
            if (s < 0 || s >= kDistanceCodes) return false;
            const size_t back = (size_t)distanceBase[s] + (size_t)in.get(distanceExtra[s]);
            if (in.ended || back > out.size()) return false;
            for (; run > 0; --run) {
                const uint8_t b = out[out.size() - back];
                out.push_back(b);
            }
        }
        if (out.size() > limit) return false;
    }
}

bool inflate(const uint8_t* p, size_t n, std::vector<uint8_t>& out, size_t limit) {
    Bits in{p, n};
    for (;;) {
        const int last = in.get(1), type = in.get(2);
        if (in.ended) return false;
        if (type == 0) {   // stored: a length, its complement, the bytes
            in.held = 0;
            in.count = 0;
            if (n - in.at < 4) return false;
            const size_t len = le16(p + in.at);
            if ((len ^ 0xFFFF) != le16(p + in.at + 2)) return false;
            in.at += 4;
            if (n - in.at < len) return false;
            out.insert(out.end(), p + in.at, p + in.at + len);
            in.at += len;
        } else if (type == 1) {   // the fixed codes
            short length[kFixedCodes];
            int s = 0;
            for (; s < 144; ++s) length[s] = 8;
            for (; s < 256; ++s) length[s] = 9;
            for (; s < 280; ++s) length[s] = 7;
            for (; s < kFixedCodes; ++s) length[s] = 8;
            Huffman lengths, distances;
            build(lengths, length, kFixedCodes);
            for (s = 0; s < kDistanceCodes; ++s) length[s] = 5;
            build(distances, length, kDistanceCodes);
            if (!codes(in, out, lengths, distances, limit)) return false;
        } else if (type == 2) {   // codes of the block's own, their lengths coded in turn
            static const short order[kOrderCodes] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            const int nlen = in.get(5) + 257, ndist = in.get(5) + 1, ncode = in.get(4) + 4;
            if (in.ended || nlen > kLengthCodes || ndist > kDistanceCodes) return false;
            short length[kLengthCodes + kDistanceCodes] = {};
            for (int i = 0; i < ncode; ++i) length[order[i]] = (short)in.get(3);
            Huffman lengths, distances;
            if (build(lengths, length, kOrderCodes) != 0) return false;
            for (int i = 0; i < nlen + ndist;) {
                const int s = decode(in, lengths);
                if (s < 0) return false;
                if (s < 16) { length[i++] = (short)s; continue; }
                short len = 0;
                int repeat;
                if (s == 16) {
                    if (i == 0) return false;
                    len = length[i - 1];
                    repeat = 3 + in.get(2);
                } else {
                    repeat = s == 17 ? 3 + in.get(3) : 11 + in.get(7);
                }
                if (in.ended || i + repeat > nlen + ndist) return false;
                while (repeat--) length[i++] = len;
            }
            if (!length[256]) return false;   // no end of block
            int left = build(lengths, length, nlen);
            if (left < 0 || (left > 0 && nlen - lengths.count[0] != 1)) return false;   // incomplete only with one code
            left = build(distances, length + nlen, ndist);
            if (left < 0 || (left > 0 && ndist - distances.count[0] != 1)) return false;
            if (!codes(in, out, lengths, distances, limit)) return false;
        } else {
            return false;
        }
        if (out.size() > limit) return false;
        if (last) return true;
    }
}

// ---- deflate (RFC 1951) ---------------------------------------------------------------------------------
//
// Matches are found in a window of 32 KiB by a hash of three bytes, at most 256 earlier places tried, and a match
// is put off by a byte when the next one is longer. Every 16,384 symbols make a block, written in whichever is
// shortest of its own codes, the fixed codes, or stored. The same bytes always pack to the same bytes.

struct BitsOut {
    std::vector<uint8_t> out;
    uint64_t held = 0;
    int count = 0;
    void put(uint32_t v, int n) {   // n bits of v, the lowest first
        held |= (uint64_t)v << count;
        count += n;
        while (count >= 8) { out.push_back((uint8_t)held); held >>= 8; count -= 8; }
    }
    void align() { if (count > 0) put(0, 8 - count); }
};

// A literal byte (length 0, value the byte) or a match (its length, value its distance back).
struct Symbol { uint16_t length, value; };

int lengthCode(int length) { return (int)(std::upper_bound(lengthBase, lengthBase + 29, length) - lengthBase) - 1; }
int distanceCode(int distance) { return (int)(std::upper_bound(distanceBase, distanceBase + 30, distance) - distanceBase) - 1; }

// Huffman code lengths for these counts, none longer than limit: the counts are halved until the code fits. A code
// of fewer than two symbols gets the first unused ones besides, so that every code written is complete.
std::vector<uint8_t> codeLengths(std::vector<uint32_t> count, int limit) {
    const int n = (int)count.size();
    int used = 0;
    for (uint32_t c : count) used += c > 0;
    for (int s = 0; s < n && used < 2; ++s)
        if (!count[(size_t)s]) { count[(size_t)s] = 1; ++used; }
    std::vector<uint8_t> length((size_t)n, 0);
    for (;;) {
        using Node = std::pair<uint64_t, int>;   // a weight and its node: the symbols, then the nodes joined
        std::priority_queue<Node, std::vector<Node>, std::greater<Node>> heap;
        std::vector<int> parent((size_t)n, -1);
        for (int s = 0; s < n; ++s)
            if (count[(size_t)s]) heap.push({count[(size_t)s], s});
        while (heap.size() > 1) {
            const Node a = heap.top();
            heap.pop();
            const Node b = heap.top();
            heap.pop();
            const int joined = (int)parent.size();
            parent.push_back(-1);
            parent[(size_t)a.second] = parent[(size_t)b.second] = joined;
            heap.push({a.first + b.first, joined});
        }
        int longest = 0;
        for (int s = 0; s < n; ++s) {
            int depth = 0;
            if (count[(size_t)s])
                for (int p = parent[(size_t)s]; p >= 0; p = parent[(size_t)p]) ++depth;
            length[(size_t)s] = (uint8_t)depth;
            longest = std::max(longest, depth);
        }
        if (longest <= limit) return length;
        for (auto& c : count)
            if (c) c = std::max<uint32_t>(1, c / 2);
    }
}

// Each symbol's code from the lengths, its bits reversed, as they are written.
std::vector<uint16_t> codesOf(const std::vector<uint8_t>& length) {
    int count[kMaxBits + 1] = {}, next[kMaxBits + 1] = {};
    for (uint8_t l : length)
        if (l) count[l]++;
    for (int l = 1, code = 0; l <= kMaxBits; ++l) next[l] = code = (code + count[l - 1]) << 1;
    std::vector<uint16_t> out(length.size(), 0);
    for (size_t s = 0; s < length.size(); ++s) {
        const int l = length[s];
        if (!l) continue;
        int c = next[l]++, r = 0;
        for (int b = 0; b < l; ++b, c >>= 1) r = r << 1 | (c & 1);
        out[s] = (uint16_t)r;
    }
    return out;
}

const std::vector<uint8_t>& fixedLengths() {
    static const std::vector<uint8_t> lengths = [] {
        std::vector<uint8_t> l(kFixedCodes, 8);
        std::fill(l.begin() + 144, l.begin() + 256, (uint8_t)9);
        std::fill(l.begin() + 256, l.begin() + 280, (uint8_t)7);
        return l;
    }();
    return lengths;
}

// One block: the symbols, which stand for data[from, to), in the shortest of the three ways.
void block(BitsOut& w, const std::vector<Symbol>& symbols, const uint8_t* data, size_t from, size_t to, bool last) {
    std::vector<uint32_t> litCount(kLengthCodes, 0), distCount(kDistanceCodes, 0);
    for (auto& s : symbols) {
        if (!s.length) { litCount[s.value]++; continue; }
        litCount[(size_t)(kEndOfBlock + 1 + lengthCode(s.length))]++;
        distCount[(size_t)distanceCode(s.value)]++;
    }
    litCount[kEndOfBlock] = 1;
    const std::vector<uint8_t> litLength = codeLengths(litCount, kMaxBits), distLength = codeLengths(distCount, kMaxBits);

    // The block's own codes are sent as their lengths, run-length coded, in a code of their own.
    int nlit = kLengthCodes, ndist = kDistanceCodes;
    while (nlit > kEndOfBlock + 1 && !litLength[(size_t)nlit - 1]) --nlit;
    while (ndist > 1 && !distLength[(size_t)ndist - 1]) --ndist;
    std::vector<uint8_t> lengths(litLength.begin(), litLength.begin() + nlit);
    lengths.insert(lengths.end(), distLength.begin(), distLength.begin() + ndist);
    struct Run { uint8_t symbol, extra; };   // 0..15 a length; 16 the last again 3-6 times, 17 3-10 zeros, 18 11-138
    std::vector<Run> runs;
    for (size_t i = 0; i < lengths.size();) {
        const uint8_t l = lengths[i];
        size_t n = 1;
        while (i + n < lengths.size() && lengths[i + n] == l) ++n;
        i += n;
        if (l == 0) {
            for (; n >= 11; n -= std::min<size_t>(n, 138)) runs.push_back({18, (uint8_t)(std::min<size_t>(n, 138) - 11)});
            if (n >= 3) { runs.push_back({17, (uint8_t)(n - 3)}); n = 0; }
        } else {
            runs.push_back({l, 0});
            for (--n; n >= 3; n -= std::min<size_t>(n, 6)) runs.push_back({16, (uint8_t)(std::min<size_t>(n, 6) - 3)});
        }
        for (; n > 0; --n) runs.push_back({l, 0});
    }
    std::vector<uint32_t> runCount(kOrderCodes, 0);
    for (auto& r : runs) runCount[r.symbol]++;
    const std::vector<uint8_t> runLength = codeLengths(runCount, 7);
    static const uint8_t order[kOrderCodes] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    int ncode = kOrderCodes;
    while (ncode > 4 && !runLength[order[ncode - 1]]) --ncode;
    auto runExtra = [](uint8_t s) { return s == 16 ? 2 : s == 17 ? 3 : s == 18 ? 7 : 0; };

    // What each way costs, in bits.
    const std::vector<uint8_t>& fixed = fixedLengths();
    uint64_t ownBits = 3 + 14 + 3 * (uint64_t)ncode, fixedBits = 3;
    for (auto& r : runs) ownBits += runLength[r.symbol] + runExtra(r.symbol);
    for (int s = 0; s < kLengthCodes; ++s) {
        const uint64_t extra = s > kEndOfBlock ? (uint64_t)lengthExtra[s - kEndOfBlock - 1] : 0;
        ownBits += litCount[(size_t)s] * (litLength[(size_t)s] + extra);
        fixedBits += litCount[(size_t)s] * (fixed[(size_t)s] + extra);
    }
    for (int d = 0; d < kDistanceCodes; ++d) {
        ownBits += distCount[(size_t)d] * (uint64_t)(distLength[(size_t)d] + distanceExtra[d]);
        fixedBits += distCount[(size_t)d] * (uint64_t)(5 + distanceExtra[d]);
    }
    const size_t bytes = to - from;
    const uint64_t storedBits = (uint64_t)std::max<size_t>(1, (bytes + 0xFFFE) / 0xFFFF) * (3 + 7 + 32) + 8 * (uint64_t)bytes;

    if (storedBits < ownBits && storedBits < fixedBits) {   // in pieces of 64 KiB at most: a length, its complement, the bytes
        for (size_t at = from;;) {
            const size_t n = std::min<size_t>(to - at, 0xFFFF);
            w.put(last && at + n == to, 1);
            w.put(0, 2);
            w.align();
            w.put((uint32_t)n, 16);
            w.put((uint32_t)n ^ 0xFFFF, 16);
            w.out.insert(w.out.end(), data + at, data + at + n);
            if ((at += n) == to) return;
        }
    }
    const bool useFixed = fixedBits <= ownBits;
    const std::vector<uint8_t> litLen = useFixed ? fixed : litLength;
    const std::vector<uint8_t> distLen = useFixed ? std::vector<uint8_t>(kDistanceCodes, 5) : distLength;
    const std::vector<uint16_t> litCode = codesOf(litLen), distCode = codesOf(distLen);
    w.put(last, 1);
    w.put(useFixed ? 1 : 2, 2);
    if (!useFixed) {
        w.put((uint32_t)(nlit - 257), 5);
        w.put((uint32_t)(ndist - 1), 5);
        w.put((uint32_t)(ncode - 4), 4);
        for (int i = 0; i < ncode; ++i) w.put(runLength[order[i]], 3);
        const std::vector<uint16_t> runCode = codesOf(runLength);
        for (auto& r : runs) {
            w.put(runCode[r.symbol], runLength[r.symbol]);
            if (runExtra(r.symbol)) w.put(r.extra, runExtra(r.symbol));
        }
    }
    for (auto& s : symbols) {
        if (!s.length) { w.put(litCode[s.value], litLen[s.value]); continue; }
        const int lc = lengthCode(s.length), dc = distanceCode(s.value);
        w.put(litCode[(size_t)(kEndOfBlock + 1 + lc)], litLen[(size_t)(kEndOfBlock + 1 + lc)]);
        if (lengthExtra[lc]) w.put((uint32_t)(s.length - lengthBase[lc]), lengthExtra[lc]);
        w.put(distCode[(size_t)dc], distLen[(size_t)dc]);
        if (distanceExtra[dc]) w.put((uint32_t)(s.value - distanceBase[dc]), distanceExtra[dc]);
    }
    w.put(litCode[kEndOfBlock], litLen[kEndOfBlock]);
}

// The upper half of code page 437, which a name without the UTF-8 flag is written in.
const char16_t kCp437[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
    0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9, 0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192,
    0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA, 0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556, 0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F, 0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B, 0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4, 0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
    0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248, 0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0};

// An entry's path as the patch library reads it, in either implementation: UTF-8 under the flag, code
// page 437 without it; '/' between folders; empty and "." parts dropped. Empty for what is no file of the
// archive's own: a folder, a hidden file, the Mac's __MACOSX.
std::string entryPath(const uint8_t* p, size_t n, bool utf8) {
    std::string raw;
    if (utf8) raw = json::decodeUtf8(p, n);
    else
        for (size_t i = 0; i < n; ++i) {
            const uint32_t c = p[i] < 0x80 ? p[i] : kCp437[p[i] - 0x80];
            if (c < 0x80) raw += (char)c;
            else if (c < 0x800) { raw += (char)(0xC0 | c >> 6); raw += (char)(0x80 | (c & 63)); }
            else { raw += (char)(0xE0 | c >> 12); raw += (char)(0x80 | (c >> 6 & 63)); raw += (char)(0x80 | (c & 63)); }
        }
    for (char& c : raw)
        if (c == '\\') c = '/';
    if (raw.empty() || raw.back() == '/') return {};
    std::string out;
    for (size_t a = 0; a <= raw.size();) {
        const size_t e = std::min(raw.find('/', a), raw.size());
        const std::string part = raw.substr(a, e - a);
        a = e + 1;
        if (part.empty() || part == ".") continue;
        if (part == "__MACOSX" || part[0] == '.') return {};
        out += (out.empty() ? "" : "/") + part;
    }
    return out;
}

} // namespace

std::vector<uint8_t> deflate(const std::vector<uint8_t>& in) {
    constexpr size_t kWindow = 32768, kHashSize = 1 << 15, kBlock = 16384;
    constexpr int kMinMatch = 3, kMaxMatch = 258, kChain = 256, kLazy = 32, kFar = 4096;
    const uint8_t* d = in.data();
    const size_t n = in.size();
    std::vector<int32_t> head(kHashSize, -1), prev(kWindow, -1);   // the last place of each hash, and the one before each place
    auto hash = [&](size_t i) { return (((uint32_t)d[i] << 16 | (uint32_t)d[i + 1] << 8 | d[i + 2]) * 2654435761u) >> 17; };
    auto insert = [&](size_t i) {
        if (i + kMinMatch > n) return;
        const uint32_t h = hash(i);
        prev[i & (kWindow - 1)] = head[h];
        head[h] = (int32_t)i;
    };
    // The longest match for the bytes at i among the places before it, 0 for none of 3 bytes or more.
    auto longest = [&](size_t i, int& distance) {
        if (i + kMinMatch > n) return 0;
        const int most = (int)std::min<size_t>(kMaxMatch, n - i);
        int best = 0;
        int32_t c = head[hash(i)];
        for (int tries = kChain; c >= 0 && tries > 0; --tries, c = prev[(size_t)c & (kWindow - 1)]) {
            const size_t back = i - (size_t)c;
            if (back > kWindow) break;
            if (d[(size_t)c + (size_t)best] != d[i + (size_t)best]) continue;   // it cannot be longer
            int len = 0;
            while (len < most && d[(size_t)c + (size_t)len] == d[i + (size_t)len]) ++len;
            if (len > best) {
                best = len;
                distance = (int)back;
                if (len == most) break;
            }
        }
        return best >= kMinMatch ? best : 0;
    };
    BitsOut w;
    std::vector<Symbol> symbols;
    size_t from = 0;
    for (size_t i = 0; i < n;) {
        int distance = 0, later = 0, unused = 0;
        const int len = longest(i, distance);
        insert(i);
        if (len && len < kLazy && i + 1 < n) later = longest(i + 1, unused);
        if (len && later <= len && !(len == kMinMatch && distance > kFar)) {   // a short match far back costs more than its bytes
            symbols.push_back({(uint16_t)len, (uint16_t)distance});
            for (size_t k = i + 1; k < i + (size_t)len; ++k) insert(k);
            i += (size_t)len;
        } else {
            symbols.push_back({0, d[i]});
            ++i;
        }
        if (symbols.size() >= kBlock) {
            block(w, symbols, d, from, i, false);
            symbols.clear();
            from = i;
        }
    }
    block(w, symbols, d, from, n, true);
    w.align();
    return w.out;
}

bool is(const std::vector<uint8_t>& file) {
    return file.size() >= kEndSize && (le32(file.data()) == kLocal || le32(file.data()) == kEnd);   // the end record alone: an empty archive
}

bool read(const std::vector<uint8_t>& file, std::vector<Entry>& out) {
    out.clear();
    if (!is(file)) return false;
    const uint8_t* p = file.data();
    const size_t n = file.size();
    // The end record is the last thing in the file but for its comment, 64 KiB at most.
    size_t end = n - kEndSize;
    for (size_t back = 0; le32(p + end) != kEnd; ++back, --end)
        if (back == 0xFFFF || end == 0) return false;
    const size_t count = le16(p + end + 10), dirSize = le32(p + end + 12);
    size_t at = le32(p + end + 16);
    if (at > n || dirSize > n - at) return false;
    size_t total = 0;
    for (size_t k = 0; k < count; ++k) {
        if (n - at < kCentralSize || le32(p + at) != kCentral) return false;
        const uint16_t flags = le16(p + at + 8), method = le16(p + at + 10);
        const uint32_t crc = le32(p + at + 16);
        const size_t packed = le32(p + at + 20), size = le32(p + at + 24);
        const size_t nameLen = le16(p + at + 28), extraLen = le16(p + at + 30), commentLen = le16(p + at + 32);
        const size_t local = le32(p + at + 42);
        if (n - at - kCentralSize < nameLen + extraLen + commentLen) return false;
        Entry e;
        e.name = entryPath(p + at + kCentralSize, nameLen, flags & kUtf8Names);
        e.modified = timeOfDos(le16(p + at + 14), le16(p + at + 12));
        at += kCentralSize + nameLen + extraLen + commentLen;
        if (e.name.empty()) continue;   // a folder, a hidden file
        if (flags & kEncrypted) return false;
        if (local > n || n - local < kLocalSize || le32(p + local) != kLocal) return false;
        const size_t data = local + kLocalSize + le16(p + local + 26) + le16(p + local + 28);
        if (data > n || packed > n - data) return false;
        if (size > kMost || (total += size) > kMost) return false;
        if (method == kStored) {
            if (packed != size) return false;
            e.data.assign(p + data, p + data + size);
        } else if (method == kDeflated) {
            if (!inflate(p + data, packed, e.data, size) || e.data.size() != size) return false;
        } else {
            return false;
        }
        if (crc32(e.data) != crc) return false;
        out.push_back(std::move(e));
    }
    return true;
}

std::vector<uint8_t> write(const std::vector<Entry>& entries, const std::vector<bool>& tryDeflate) {
    std::vector<uint8_t> out, dir;
    for (size_t k = 0; k < entries.size(); ++k) {
        const Entry& e = entries[k];
        std::vector<uint8_t> packed;
        if (k < tryDeflate.size() && tryDeflate[k] && !e.data.empty()) packed = deflate(e.data);
        const bool deflated = !packed.empty() && packed.size() < e.data.size();
        const std::vector<uint8_t>& body = deflated ? packed : e.data;
        const uint32_t at = (uint32_t)out.size(), crc = crc32(e.data), size = (uint32_t)e.data.size(), dos = dosOf(e.modified);
        auto fields = [&](std::vector<uint8_t>& o) {   // what a file's header and its directory entry share
            put16(o, kVersion);
            put16(o, kUtf8Names);
            put16(o, deflated ? kDeflated : kStored);
            put16(o, dos & 0xFFFF);   // time
            put16(o, dos >> 16);      // date
            put32(o, crc);
            put32(o, (uint32_t)body.size());
            put32(o, size);
            put16(o, (uint32_t)e.name.size());
            put16(o, 0);   // extra field
        };
        put32(out, kLocal);
        fields(out);
        out.insert(out.end(), e.name.begin(), e.name.end());
        out.insert(out.end(), body.begin(), body.end());
        put32(dir, kCentral);
        put16(dir, kVersion);   // made by
        fields(dir);
        put16(dir, 0);   // comment
        put16(dir, 0);   // disk
        put16(dir, 0);   // internal attributes
        put32(dir, 0);   // external attributes
        put32(dir, at);
        dir.insert(dir.end(), e.name.begin(), e.name.end());
    }
    const uint32_t dirAt = (uint32_t)out.size();
    out.insert(out.end(), dir.begin(), dir.end());
    put32(out, kEnd);
    put16(out, 0);   // this disk
    put16(out, 0);   // the directory's disk
    put16(out, (uint32_t)entries.size());
    put16(out, (uint32_t)entries.size());
    put32(out, (uint32_t)dir.size());
    put32(out, dirAt);
    put16(out, 0);   // comment
    return out;
}

} // namespace synp::zip
