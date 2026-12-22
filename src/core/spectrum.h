#pragma once

#include "scene.h"

// Colour of light by wavelength.
//
// The renderer accumulates light in white-normalised CIE XYZ: the CIE 1931
// colour matching functions, each divided by its mean over 380-780 nm. Every
// channel is non-negative, and a spectrum that is flat over the visible range
// sums to (1, 1, 1). The display matrix takes that to linear sRGB, adapting
// equal-energy white to the sRGB white point, so flat spectra display neutral.
//
// A single wavelength lies outside the sRGB gamut, so its linear sRGB has
// negative components. They are kept: mixtures of wavelengths then come out
// with the right colour, and what is still outside the gamut is brought in
// per pixel when the image is displayed.

// White-normalised XYZ of a wavelength in [380, 780] nm.
Vec3 wavelength_to_wxyz(float nm);

// Row-major 3x3 matrix from white-normalised XYZ to linear sRGB.
const float* wxyz_to_rgb_matrix();

// Linear sRGB of a wavelength; components can be negative. Averages to
// (1, 1, 1) over the visible range.
Vec3 wavelength_to_rgb(float nm);

// Bring a linear sRGB colour with negative components into the gamut by
// moving it towards grey of the same luminance, as the display shader does.
Vec3 to_srgb_gamut(Vec3 rgb);

// Compute fill RGB from sigmoid spectral coefficients. Returns neutral white
// {1,1,1} when all coefficients are zero. Result is normalized so max channel = 1.
Vec3 spectral_fill_rgb(float c0, float c1, float c2);
