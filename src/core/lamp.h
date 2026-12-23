#pragma once

// Lamps by name: what a few kinds of real light source emit at each
// wavelength, as a spectrum a light can be given.

#include "scene.h"

#include <span>
#include <string_view>

struct Lamp {
    const char* name;
    const char* what; // a few words, for a list
    LightSpectrum spectrum;
};

std::span<const Lamp> lamps();
const Lamp* find_lamp(std::string_view name);

// The share of a spectrum of lines that each of its lines emits, and its
// width as the standard deviation of a bell.
double line_share(const LightSpectrum& lines, size_t index);
inline double line_sigma(const SpectralLine& line) { return line.width / 2.3548200450309493; }
