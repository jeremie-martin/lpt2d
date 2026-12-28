#pragma once

#include "scene.h"

#include <array>
#include <cmath>

// Fixed input gains. Match the default film response to 18% grey at default depth:
// x = .18^2 / (.18 + .04), style(x * gain) = .13108252 linear (green channel).
// Neither the picture nor the two film-only controls enter this calibration.
inline float style_gain(FilmStyle style) {
    switch (style) {
        case FilmStyle::AgX: return 0.67746118f;
        case FilmStyle::ACES2: return 1.54814901f;
        case FilmStyle::Neutral: return 1.16167142f;
        case FilmStyle::Film: return 1;
    }
    return 1;
}

// Shared by the Look panel and the display shader's uniforms. Each quarter of
// the graph is a cubic Bezier with equally spaced x controls. The harmonic
// mean of adjacent rises keeps the slope continuous and the curve increasing.
inline std::array<float, 16> curve_segments(const Look& look) {
    const auto& [a, b, c] = look.curve;
    const float y[] = {0, a, b, c, 1};
    const auto slope = [](float l, float r) { return 2 * l * r / (l + r); };
    const float m[] = {a, slope(a, b - a), slope(b - a, c - b), slope(c - b, 1 - c), 1 - c};
    std::array<float, 16> segments;
    for (int i = 0; i < 4; ++i) {
        segments[4 * i] = y[i];
        segments[4 * i + 1] = y[i] + m[i] / 3;
        segments[4 * i + 2] = y[i + 1] - m[i + 1] / 3;
        segments[4 * i + 3] = y[i + 1];
    }
    return segments;
}

// Red at the right, green 120 degrees counterclockwise from it, then blue.
inline Vec3 wheel_color(Vec2 point) {
    return {point.x, -0.5f * point.x + 0.8660254f * point.y, -0.5f * point.x - 0.8660254f * point.y};
}

inline float luminance(Vec3 c) {
    return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
}

// Balance the light and fill together, preserving the luminance of a neutral grey.
inline Vec3 exposure_gain(const Look& look) {
    const float gain = std::exp2(look.exposure);
    if (look.warmth == 0 && look.tint == 0) return {gain, gain, gain};
    const Vec3 balance{std::exp2(look.warmth), std::exp2(-look.tint), std::exp2(-look.warmth)};
    return balance * (gain / luminance(balance));
}
