// SPDX-License-Identifier: MIT
// synp/riff.h - a patch's riff (spec/format.md, section 3.6): a Standard MIDI File, read as the channel messages a
// player sends, each timed in microseconds from the start.
#pragma once
#include "synp/synp.h"
#include <cstdint>
#include <string>
#include <vector>

namespace synp {

// One channel message: its time in µs from the riff's start, and its status and data bytes (two or three in all).
struct RiffEvent {
    int64_t us = 0;
    uint8_t size = 0;
    uint8_t bytes[3] = {};
};

struct Riff {
    int64_t length = 0;              // µs: the latest end of a track
    std::vector<RiffEvent> events;   // by tick, then track, then place in the track
};

// A MIDI file of format 0 or 1, ticks per quarter note, read as format.md 3.6 says: the tempo map in whole µs, SysEx,
// meta events, program changes and bank selects left out. False, with `err`, for a file that is not one.
bool readRiff(const std::vector<uint8_t>& smf, Riff& out, std::string& err);

// The riffs a patch's meta.riffs lists, in its order, as library.md's get answers them: { name, file, from, length,
// events } with events [µs, status, data...], or { name, file, from, error } for a riff the patch does not hold or
// that is no MIDI file.
json::Value riffAnswers(const Patch& patch);

} // namespace synp
