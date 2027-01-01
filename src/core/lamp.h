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

// Width of a spectral line as the standard deviation of a bell.
inline double line_sigma(const SpectralLine& line) { return line.width / 2.3548200450309493; }
