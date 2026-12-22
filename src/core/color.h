#pragma once

#include "scene.h"

#include <cmath>
#include <optional>
#include <string_view>

// Colours as spectra.
//
// A colour is authored as linear sRGB and traced as a smooth spectrum that
// looks like it: R(nm) = sigmoid(c0 + c1 t + c2 t^2) with t = (nm - 380) / 400
// and sigmoid(x) = 1/2 + x / (2 sqrt(1 + x^2)) (Jakob & Hanika 2019). It is
// what a surface reflects, what a glass lets through, or what a light emits,
// at each wavelength, and lies in [0, 1]. A grey is the constant spectrum of
// its value, and white is 1 everywhere.
struct SpectralCoeffs {
    float c0, c1, c2;
};

// c0 from which the sigmoid is 1 in single precision.
inline constexpr float kSpectralWhite = 1.0e4f;

// The spectrum of a colour: exact for greys, fitted (Gauss-Newton) otherwise.
SpectralCoeffs rgb_to_spectral(Vec3 color);

// The spectrum at a wavelength, between 0 and 1, as spectral_response in trace.comp.
inline float spectral_response(float nm, const SpectralCoeffs& c) {
    const float t = (nm - 380.0f) / 400.0f;
    const float x = c.c0 + c.c1 * t + c.c2 * t * t;
    return 0.5f + x / (2.0f * std::sqrt(1.0f + x * x));
}

// The colour of a spectrum: what a flat white light looks like through it.
Vec3 spectral_to_rgb(float c0, float c1, float c2);

// A colour by name, or nothing if the name is not known.
std::optional<Vec3> named_color(std::string_view name);
