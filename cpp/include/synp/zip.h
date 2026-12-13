// SPDX-License-Identifier: MIT
// synp/zip.h - a zip archive's files, read and written.
//
// Enough of the format for a patch file. Entries stored or deflated are read, so a file another tool has
// repacked still loads. Each entry's date is read and written as a zip keeps it (APPNOTE 4.4.6), a clock time with no
// zone, to two seconds; the same entries always give the same bytes: each entry stored, or deflated where the writer
// asks and that makes it smaller.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace synp::zip {

struct Entry {
    std::string name;             // its path in the archive, forward slashes
    std::vector<uint8_t> data;
    // When it was written, yyyy-mm-ddThh:mm:ss, as the clock where it was written showed it. A read entry has it;
    // one written without it is dated 1980-01-01 00:00.
    std::string modified;
};

extern const char* const kTimeZero;   // 1980-01-01T00:00:00, the first time a zip can hold
// Now on this machine's clock, as yyyy-mm-ddThh:mm:ss: the time a writer dates its entries.
std::string now();
// A time given in milliseconds since 1970 in UTC, as yyyy-mm-ddThh:mm:ss: UTC's clock, or this machine's when local.
std::string timeOf(int64_t ms, bool local);
// The newest of the entries' dates, or "" when none has one.
std::string newest(const std::vector<Entry>& entries);

bool is(const std::vector<uint8_t>& file);   // it starts as a zip does
// Every file in the archive, in its directory's order. False for a file that is no zip, or a damaged one: a
// size past the file's end, a method other than stored and deflated, a checksum that does not match.
bool read(const std::vector<uint8_t>& file, std::vector<Entry>& out);
// The entries in their order, each dated with its modified (else 1980-01-01 00:00): each stored, or deflated where
// tryDeflate says so for it and that is smaller.
std::vector<uint8_t> write(const std::vector<Entry>& entries, const std::vector<bool>& tryDeflate = {});
uint32_t crc32(const std::vector<uint8_t>& data);    // the checksum a zip keeps of each file
std::vector<uint8_t> deflate(const std::vector<uint8_t>& data);   // raw deflate (RFC 1951), as an entry is packed

} // namespace synp::zip
