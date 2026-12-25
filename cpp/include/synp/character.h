// SPDX-License-Identifier: MIT
// synp/character.h - an analyser of how a patch sounds (spec/library.md, 11.2): the tags character:Bright, Dark, Fast
// and Slow, worked out from the sound of one note, which the app's engine plays.
#pragma once
#include "synp/library.h"
#include <functional>
#include <string>
#include <vector>

namespace synp {

struct Sound {
    int rate = 0;                     // samples a second
    std::vector<float> left, right;   // right empty for mono
};

// Plays an item: a MIDI key at a velocity, held from the start for seconds, which is also how long the sound is. False
// when it cannot. Called on the library's analyser thread, so on an engine of its own.
using PlayNote = std::function<bool(const AnalyserItem& item, int key, int velocity, double seconds, Sound& out)>;

// Bright or Dark, and Fast or Slow; neither of a pair for a sound between them, and nothing for silence.
std::vector<std::string> characterOf(const Sound& sound);
// version: the app's engine's, another when it sounds different.
Analyser characterAnalyser(PlayNote play, const std::string& version);

} // namespace synp
