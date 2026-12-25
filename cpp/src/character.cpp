// SPDX-License-Identifier: MIT
#include "synp/character.h"
#include <algorithm>
#include <cmath>

namespace synp {

std::vector<std::string> characterOf(const Sound& sound) {
    const size_t n = sound.left.size();
    if (!n || sound.rate <= 0) return {};
    std::vector<double> level((n - 1) * 1000 / (size_t)sound.rate + 1);   // each millisecond's energy
    double energy = 0, slope = 0, was = 0;
    for (size_t k = 0; k < n; ++k) {
        const double x = sound.left[k] + (k < sound.right.size() ? sound.right[k] : 0.0f);
        level[k * 1000 / (size_t)sound.rate] += x * x;
        energy += x * x;
        slope += (x - was) * (x - was);
        was = x;
    }
    if (energy < 1e-6) return {};
    std::vector<std::string> out;
    // The steeper a wave is for its level, the higher it sounds: the root mean square of its frequencies.
    const double hz = std::sqrt(slope / energy) * sound.rate / (2 * 3.14159265358979);
    if (hz >= 1400) out.push_back("Bright");
    if (hz <= 400) out.push_back("Dark");
    // From the first sound, within 40 dB of the loudest, to within 3 dB of the loudest of the half second after it.
    const auto over = [&](auto from, double least) { return std::find_if(from, level.end(), [&](double e) { return e >= least; }); };
    const auto start = over(level.begin(), *std::max_element(level.begin(), level.end()) * 1e-4);
    const auto attack = over(start, *std::max_element(start, start + std::min<std::ptrdiff_t>(500, level.end() - start)) * 0.5) - start;
    if (attack <= 1) out.push_back("Fast");
    if (attack >= 50) out.push_back("Slow");
    return out;
}

Analyser characterAnalyser(PlayNote play, const std::string& version) {
    return {"character", "1/" + version, [play = std::move(play)](const AnalyserItem& item) {
                Sound sound;
                return play(item, 60, 100, 2, sound) ? characterOf(sound) : std::vector<std::string>();
            }};
}

} // namespace synp
