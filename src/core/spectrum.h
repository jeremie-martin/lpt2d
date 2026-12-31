#pragma once

#include "color.h"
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

// What a black body at `kelvin` radiates at a wavelength, per unit wavelength,
// up to a constant factor.
double blackbody_radiance(double nm, double kelvin);

// The colour of all the light of a spectrum together, in white-normalised XYZ, and what the
// spectrum is multiplied by for an intensity to be the power emitted: 1, but for a black body.
struct LightColour {
    float level;
    Vec3 whole;
    SpectralCoeffs coeffs{}; // of the filter, for a colour
};
LightColour light_colour(const LightSpectrum& spectrum);
Vec3 spectrum_rgb(const LightSpectrum& spectrum); // linear sRGB, possibly out of gamut

// The light inside a closed shape of a material that glows, in linear sRGB and the unit of
// RenderSession::read_light(). As there, a component can be negative: the light of bodies that
// overlap adds up first, and is brought into the gamut when it is displayed. A surface of emission e sends e / 2 per radian in every
// direction outwards (Lambert, in the plane), so that right outside it, where light comes from
// half of all directions, there is pi e / 2. A body that glows is as bright from every side of a
// point inside it as its surface is from outside: pi e. Nothing for one that does not glow.
Vec3 body_glow(const Material& m);
