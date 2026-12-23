#pragma once

// The index of refraction of a glass at each wavelength, and real transparent
// materials by name.
//
// A glass is authored by the two numbers every table of glasses gives:
//
//   ior         the index for yellow light, at the d line (587.6 nm);
//   dispersion  how much higher the index is for blue than for red, between
//               the F line (486.1 nm) and the C line (656.3 nm): n_F - n_C.
//               Crown glass is near 0.008, dense flint 0.03, and the Abbe
//               number of a glass is (ior - 1) / dispersion.
//
// Between and beyond those lines the index follows Cauchy's A + B / nm^2
// through them, which is within 0.0005 of crown glasses, water and fused
// silica over the visible range, and up to 0.01 off for dense flints, whose
// index climbs faster towards the violet.
//
// A glass can instead be one of the catalogue below, by name. Its index is
// then the Sellmeier formula of its maker, n^2 = 1 + sum b nm^2 / (nm^2 - c),
// good to the fifth decimal; its `ior` and `dispersion` are that glass's.

#include <span>
#include <string>
#include <string_view>

struct Material;

namespace fraunhofer {
inline constexpr double d = 587.5618, F = 486.1327, C = 656.2725; // nm
}

struct Glass {
    const char* name;
    const char* what;  // a few words, for a list
    double ior;        // at the d line
    double dispersion; // n_F - n_C
    // Sellmeier terms, c in um^2; all zero for a material known by its two numbers only.
    double b[3], c[3];

    bool sellmeier() const { return b[0] != 0.0; }
    double index(double nm) const;
};

std::span<const Glass> glasses();
const Glass* find_glass(std::string_view name);
// What is wrong with a name that is not in the catalogue: it, and the names that are.
std::string unknown_glass(std::string_view name);

// Cauchy's A and B (nm^2) of the glass with these two numbers.
struct Cauchy {
    double a, b;
    double index(double nm) const { return a + b / (nm * nm); }
};
Cauchy cauchy_of(double ior, double dispersion);

// The index of a glass material at a wavelength, as the tracer has it.
double index_of(const Material& glass, double nm);
