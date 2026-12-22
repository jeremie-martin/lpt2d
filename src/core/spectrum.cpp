#include "spectrum.h"
#include "color.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace {

// CIE 1931 colour matching functions, multi-lobe Gaussian fit of
// Wyman, Sloan, Shirley, "Simple Analytic Approximations to the CIE XYZ
// Color Matching Functions" (JCGT 2013).
double lobe(double x, double mu, double sigma_below, double sigma_above) {
    const double t = (x - mu) / (x < mu ? sigma_below : sigma_above);
    return std::exp(-0.5 * t * t);
}

std::array<double, 3> cie_xyz(double nm) {
    const double x = 1.056 * lobe(nm, 599.8, 37.9, 31.0) + 0.362 * lobe(nm, 442.0, 16.0, 26.7) -
                     0.065 * lobe(nm, 501.1, 20.4, 26.2);
    const double y = 0.821 * lobe(nm, 568.8, 46.9, 40.5) + 0.286 * lobe(nm, 530.9, 16.3, 31.1);
    const double z = 1.217 * lobe(nm, 437.0, 11.8, 36.0) + 0.681 * lobe(nm, 459.0, 26.0, 13.8);
    return {std::max(x, 0.0), std::max(y, 0.0), std::max(z, 0.0)};
}

using Mat3 = std::array<std::array<double, 3>, 3>;

Mat3 mul(const Mat3& a, const Mat3& b) {
    Mat3 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            for (int k = 0; k < 3; ++k)
                r[i][j] += a[i][k] * b[k][j];
    return r;
}

Mat3 inverse(const Mat3& m) {
    const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
                       m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                       m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    Mat3 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            const int a = (j + 1) % 3, b = (j + 2) % 3, c = (i + 1) % 3, d = (i + 2) % 3;
            r[i][j] = (m[a][c] * m[b][d] - m[a][d] * m[b][c]) / det;
        }
    return r;
}

Mat3 diagonal(double a, double b, double c) { return {{{a, 0, 0}, {0, b, 0}, {0, 0, c}}}; }

struct Tables {
    std::array<Vec3, 401> wxyz; // 1 nm steps from 380 nm
    std::array<float, 9> to_rgb;
};

const Tables& tables() {
    static const Tables t = [] {
        Tables out{};
        std::array<double, 3> mean{};
        std::array<std::array<double, 3>, 401> xyz{};
        for (int i = 0; i <= 400; ++i) {
            xyz[i] = cie_xyz(380.0 + i);
            for (int c = 0; c < 3; ++c)
                mean[c] += xyz[i][c] / 401.0;
        }
        for (int i = 0; i <= 400; ++i)
            out.wxyz[i] = {static_cast<float>(xyz[i][0] / mean[0]), static_cast<float>(xyz[i][1] / mean[1]),
                           static_cast<float>(xyz[i][2] / mean[2])};

        // White-normalised (1, 1, 1) is the flat spectrum: XYZ = mean, scaled
        // to luminance 1. Adapt that white to D65 (Bradford), then to sRGB.
        const Mat3 bradford = {{{0.8951, 0.2664, -0.1614}, {-0.7502, 1.7135, 0.0367}, {0.0389, -0.0685, 1.0296}}};
        const Mat3 xyz_to_srgb = {
            {{3.2404542, -1.5371385, -0.4985314}, {-0.9692660, 1.8760108, 0.0415560}, {0.0556434, -0.2040259, 1.0572252}}};
        const std::array<double, 3> src = {mean[0] / mean[1], 1.0, mean[2] / mean[1]};
        // D65 as the sRGB matrix defines it: the XYZ that maps to RGB (1, 1, 1).
        const Mat3 srgb_to_xyz = inverse(xyz_to_srgb);
        std::array<double, 3> dst{}, cone_src{}, cone_dst{};
        for (int i = 0; i < 3; ++i)
            dst[i] = srgb_to_xyz[i][0] + srgb_to_xyz[i][1] + srgb_to_xyz[i][2];
        for (int i = 0; i < 3; ++i)
            for (int k = 0; k < 3; ++k) {
                cone_src[i] += bradford[i][k] * src[k];
                cone_dst[i] += bradford[i][k] * dst[k];
            }
        const Mat3 adapt = mul(inverse(bradford),
                               mul(diagonal(cone_dst[0] / cone_src[0], cone_dst[1] / cone_src[1], cone_dst[2] / cone_src[2]),
                                   bradford));
        const Mat3 m = mul(xyz_to_srgb, mul(adapt, diagonal(src[0], src[1], src[2])));
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                out.to_rgb[3 * i + j] = static_cast<float>(m[i][j]);
        return out;
    }();
    return t;
}

} // namespace

Vec3 wavelength_to_wxyz(float nm) {
    nm = std::clamp(nm, 380.0f, 780.0f);
    const float idx = nm - 380.0f;
    const int i = std::min(static_cast<int>(idx), 399);
    const float frac = idx - static_cast<float>(i);
    const Vec3& a = tables().wxyz[i];
    const Vec3& b = tables().wxyz[i + 1];
    return {a.r + (b.r - a.r) * frac, a.g + (b.g - a.g) * frac, a.b + (b.b - a.b) * frac};
}

const float* wxyz_to_rgb_matrix() { return tables().to_rgb.data(); }

Vec3 wavelength_to_rgb(float nm) {
    const Vec3 w = wavelength_to_wxyz(nm);
    const float* m = wxyz_to_rgb_matrix();
    return {m[0] * w.r + m[1] * w.g + m[2] * w.b, m[3] * w.r + m[4] * w.g + m[5] * w.b,
            m[6] * w.r + m[7] * w.g + m[8] * w.b};
}

Vec3 to_srgb_gamut(Vec3 rgb) {
    const float low = std::min({rgb.r, rgb.g, rgb.b});
    if (low >= 0.0f)
        return rgb;
    const float lum = std::max(0.2126f * rgb.r + 0.7152f * rgb.g + 0.0722f * rgb.b, 0.0f);
    const float keep = lum / (lum - low);
    return {std::max(lum + (rgb.r - lum) * keep, 0.0f), std::max(lum + (rgb.g - lum) * keep, 0.0f),
            std::max(lum + (rgb.b - lum) * keep, 0.0f)};
}

double blackbody_radiance(double nm, double kelvin) {
    // Planck's law per unit wavelength, without the constant factor: only its shape is used.
    const double c2 = 1.438776877e7; // h c / k, in nm K
    return 1.0 / (std::pow(nm * 1e-3, 5.0) * std::expm1(c2 / (nm * kelvin)));
}
