#include "picture.h"

#include <cmath>
#include <numeric>

double burnt(const Tone& tone) {
    const double pixels = std::accumulate(tone.histogram.begin(), tone.histogram.end(), 0.0);
    return pixels > 0.0 ? tone.histogram.back() / pixels : 0.0;
}

MainHue main_hue(const Colors& colors) {
    constexpr double kHardlyAny = 0.01; // mean chroma; a pure red has 0.26
    constexpr int kWide = 6;
    if (!(colors.chroma >= kHardlyAny)) return {};
    const int n = (int)colors.hues.size();
    double most = 0.0, middle = 0.0;
    for (int first = 0; first < n; ++first) {
        double held = 0.0, turn = 0.0;
        for (int i = 0; i < kWide; ++i) {
            const double share = colors.hues[(first + i) % n];
            held += share;
            turn += share * (first + i + 0.5) * 360.0 / n;
        }
        if (held > most) most = held, middle = std::fmod(turn / held, 360.0);
    }
    // sRGB's own red is at 29 degrees, yellow at 110, green at 142, cyan at 195, blue at 264, magenta at 328.
    struct { double below; const char* name; } const names[] = {{12, "pink"}, {42, "red"}, {85, "orange"}, {122, "yellow"}, {165, "green"},
                                                                 {220, "cyan"}, {280, "blue"}, {312, "violet"}, {345, "magenta"}, {360.1, "pink"}};
    for (const auto& hue : names)
        if (middle < hue.below) return {hue.name, most};
    return {};
}
