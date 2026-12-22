#include "test_harness.h"
#include "color.h"
#include "spectrum.h"

#include <algorithm>
#include <cmath>

static float luminance(float r, float g, float b) {
    return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

static float luminance(Vec3 rgb) {
    return luminance(rgb.r, rgb.g, rgb.b);
}

// --- wavelength_to_rgb ---

TEST(wavelength_green_peak) {
    // Green channel should peak somewhere around 520-550nm
    Vec3 at520 = wavelength_to_rgb(520.0f);
    Vec3 at380 = wavelength_to_rgb(380.0f);
    Vec3 at700 = wavelength_to_rgb(700.0f);
    ASSERT_TRUE(at520.g > at380.g);
    ASSERT_TRUE(at520.g > at700.g);
}

TEST(wavelength_red_dominant_at_640) {
    Vec3 rgb = wavelength_to_rgb(640.0f);
    ASSERT_TRUE(rgb.r > rgb.g);
    ASSERT_TRUE(rgb.r > rgb.b);
}

TEST(wavelength_blue_dominant_at_450) {
    Vec3 rgb = wavelength_to_rgb(450.0f);
    ASSERT_TRUE(rgb.b > rgb.r);
    ASSERT_TRUE(rgb.b > rgb.g);
}

TEST(wavelength_wxyz_is_non_negative) {
    // The accumulation basis never goes negative, unlike sRGB for single wavelengths.
    for (float nm = 380.0f; nm <= 780.0f; nm += 1.0f) {
        Vec3 c = wavelength_to_wxyz(nm);
        ASSERT_TRUE(c.r >= 0.0f);
        ASSERT_TRUE(c.g >= 0.0f);
        ASSERT_TRUE(c.b >= 0.0f);
    }
}

TEST(flat_spectrum_is_white) {
    // Averaged over the visible range, both bases give (1, 1, 1): a flat
    // spectrum is neutral, with single wavelengths' negative sRGB kept.
    double wxyz[3] = {0, 0, 0}, rgb[3] = {0, 0, 0};
    for (int i = 0; i <= 400; ++i) {
        Vec3 w = wavelength_to_wxyz(380.0f + (float)i);
        Vec3 c = wavelength_to_rgb(380.0f + (float)i);
        wxyz[0] += w.r / 401.0; wxyz[1] += w.g / 401.0; wxyz[2] += w.b / 401.0;
        rgb[0] += c.r / 401.0; rgb[1] += c.g / 401.0; rgb[2] += c.b / 401.0;
    }
    for (int c = 0; c < 3; ++c) {
        ASSERT_NEAR((float)wxyz[c], 1.0f, 1e-4f);
        ASSERT_NEAR((float)rgb[c], 1.0f, 1e-4f);
    }
}

TEST(single_wavelengths_are_outside_the_srgb_gamut) {
    Vec3 green = wavelength_to_rgb(520.0f);
    ASSERT_TRUE(green.r < 0.0f);
    Vec3 mapped = to_srgb_gamut(green);
    ASSERT_TRUE(mapped.r >= 0.0f && mapped.g >= 0.0f && mapped.b >= 0.0f);
    ASSERT_NEAR(luminance(mapped), luminance(green), 1e-4f);
}

TEST(wavelength_clamps_out_of_range) {
    // Out-of-range wavelengths clamp to edges
    Vec3 below = wavelength_to_rgb(300.0f);
    Vec3 at380 = wavelength_to_rgb(380.0f);
    ASSERT_NEAR(below.r, at380.r, 1e-6f);
    ASSERT_NEAR(below.g, at380.g, 1e-6f);
    ASSERT_NEAR(below.b, at380.b, 1e-6f);

    Vec3 above = wavelength_to_rgb(900.0f);
    Vec3 at780 = wavelength_to_rgb(780.0f);
    ASSERT_NEAR(above.r, at780.r, 1e-6f);
    ASSERT_NEAR(above.g, at780.g, 1e-6f);
    ASSERT_NEAR(above.b, at780.b, 1e-6f);
}

// --- A colour as a spectrum ---

TEST(a_grey_is_a_flat_spectrum_of_its_own_value) {
    for (float grey : {0.0f, 0.03f, 0.18f, 0.5f, 0.9f, 1.0f}) {
        const SpectralCoeffs c = rgb_to_spectral({grey, grey, grey});
        ASSERT_TRUE(c.c1 == 0.0f && c.c2 == 0.0f);
        for (float nm : {380.0f, 500.0f, 640.0f, 780.0f})
            ASSERT_NEAR(spectral_response(nm, c), grey, 2e-6f);
    }
}

TEST(a_colour_comes_back_from_its_spectrum) {
    // Colours inside the gamut are met closely; the corners of the gamut,
    // which no smooth spectrum reaches, only in which channel leads.
    const Vec3 inside[] = {{0.8f, 0.3f, 0.2f}, {0.2f, 0.6f, 0.3f}, {0.2f, 0.3f, 0.8f}, {0.9f, 0.8f, 0.3f},
                           {0.5f, 0.2f, 0.6f}, {0.1f, 0.12f, 0.1f}};
    for (const Vec3& colour : inside) {
        const SpectralCoeffs c = rgb_to_spectral(colour);
        const Vec3 back = spectral_to_rgb(c.c0, c.c1, c.c2);
        ASSERT_NEAR(back.r, colour.r, 0.01f);
        ASSERT_NEAR(back.g, colour.g, 0.01f);
        ASSERT_NEAR(back.b, colour.b, 0.01f);
    }
    for (int lead = 0; lead < 3; ++lead) {
        float corner[3] = {0.0f, 0.0f, 0.0f};
        corner[lead] = 1.0f;
        const SpectralCoeffs c = rgb_to_spectral({corner[0], corner[1], corner[2]});
        const Vec3 back = spectral_to_rgb(c.c0, c.c1, c.c2);
        const float v[] = {back.r, back.g, back.b};
        ASSERT_TRUE(v[lead] > 0.5f && v[lead] > v[(lead + 1) % 3] && v[lead] > v[(lead + 2) % 3]);
    }
}

TEST(a_spectrum_of_a_colour_stays_between_nothing_and_everything) {
    for (const char* name : {"red", "orange", "yellow", "green", "cyan", "blue", "violet", "magenta", "pink", "warm", "cool"}) {
        const auto colour = named_color(name);
        REQUIRE_TRUE(colour.has_value());
        const SpectralCoeffs c = rgb_to_spectral(*colour);
        for (float nm = 380.0f; nm <= 780.0f; nm += 10.0f) {
            const float r = spectral_response(nm, c);
            ASSERT_TRUE(r >= 0.0f && r <= 1.0f);
        }
    }
}

// --- Named colours ---

TEST(named_color_unknown_returns_nullopt) {
    ASSERT_FALSE(named_color("nonexistent_color_xyz").has_value());
}

TEST(named_primaries_have_their_own_channel_dominant) {
    const char* names[] = {"red", "green", "blue"};
    for (int i = 0; i < 3; ++i) {
        const auto c = named_color(names[i]);
        REQUIRE_TRUE(c.has_value());
        const float v[] = {c->r, c->g, c->b};
        ASSERT_TRUE(v[i] > v[(i + 1) % 3]);
        ASSERT_TRUE(v[i] > v[(i + 2) % 3]);
    }
}

// --- Black body ---

TEST(a_black_body_peaks_where_wien_says) {
    // The peak of Planck's law per unit wavelength is at 2.897772e6 nm K / T.
    for (double kelvin : {4000.0, 5000.0, 6500.0}) {
        double best = 0.0, at = 0.0;
        for (double nm = 380.0; nm <= 780.0; nm += 0.25) {
            const double b = blackbody_radiance(nm, kelvin);
            if (b > best) { best = b; at = nm; }
        }
        ASSERT_NEAR((float)at, (float)(2.897772e6 / kelvin), 0.5f);
    }
}

TEST(a_black_body_has_the_chromaticity_of_the_planckian_locus) {
    // CIE 1931 chromaticities of a black body, from the tables: illuminant A
    // is one at 2856 K. The accumulation basis is XYZ with each of the three
    // scaled to 1 for an even spectrum, which is what XYZ already is.
    struct { double kelvin, x, y; } const locus[] = {
        {2856.0, 0.4476, 0.4074}, {4000.0, 0.3805, 0.3768}, {5000.0, 0.3451, 0.3516},
        {6500.0, 0.3135, 0.3237}, {10000.0, 0.2807, 0.2884},
    };
    for (const auto& point : locus) {
        double xyz[3] = {0.0, 0.0, 0.0};
        for (int i = 0; i <= 400; ++i) {
            const Vec3 c = wavelength_to_wxyz(380.0f + (float)i);
            const double b = blackbody_radiance(380.0 + i, point.kelvin);
            xyz[0] += b * c.r; xyz[1] += b * c.g; xyz[2] += b * c.b;
        }
        const double sum = xyz[0] + xyz[1] + xyz[2];
        ASSERT_NEAR((float)(xyz[0] / sum), (float)point.x, 0.002f);
        ASSERT_NEAR((float)(xyz[1] / sum), (float)point.y, 0.002f);
    }
}
