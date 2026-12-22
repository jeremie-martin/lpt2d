#include "image_analysis.h"

#include "scene.h"  // for Bounds, Vec2

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace {

constexpr float kColorfulnessNormalizingMax = 1.8f;
// Coarse-grid Sobel magnitude is multiplied by grid short side so geometric
// edges remain comparable across resolutions. A scale of 64 maps one full-frame
// hard black/white step to about 0.125 instead of saturating the metric.
constexpr float kLocalContrastGradientScale = 64.0f;

template <typename T>
T clamp01(T v) {
    return std::clamp(v, static_cast<T>(0), static_cast<T>(1));
}

int local_luma_cell_index(int x, int y) {
    return y * kLocalLumaGridMaxSide + x;
}

template <std::size_t N>
float histogram_quantile_unit(const std::array<int, N>& histogram,
                              std::size_t n,
                              float pct,
                              float denominator) {
    if (n == 0 || denominator <= 0.0f) return 0.0f;
    const double p = std::clamp(static_cast<double>(pct), 0.0, 1.0);
    const auto target = static_cast<std::size_t>(
        std::ceil(p * static_cast<double>(n)));
    const std::size_t rank = std::clamp<std::size_t>(target, 1u, n);
    std::size_t cumul = 0;
    for (std::size_t i = 0; i < N; ++i) {
        cumul += static_cast<std::size_t>(std::max(histogram[i], 0));
        if (cumul >= rank) {
            return static_cast<float>(i) / denominator;
        }
    }
    return static_cast<float>(N - 1u) / denominator;
}

template <std::size_t N>
double entropy_bits_from_histogram(const std::array<int, N>& histogram,
                                   std::size_t total) {
    if (total == 0) return 0.0;
    double entropy = 0.0;
    const double inv = 1.0 / static_cast<double>(total);
    for (int count_i : histogram) {
        if (count_i <= 0) continue;
        const double p = static_cast<double>(count_i) * inv;
        entropy -= p * std::log2(p);
    }
    return entropy;
}

}  // namespace

LocalLumaGridSize local_luma_grid_size(int width, int height) {
    if (width <= 0 || height <= 0) return {};

    const int image_short = std::max(1, std::min(width, height));
    const int grid_short = std::min(image_short, kLocalLumaGridShortSide);

    if (width >= height) {
        const int grid_width = std::clamp(
            static_cast<int>(std::lround(static_cast<double>(width) *
                                         static_cast<double>(grid_short) /
                                         static_cast<double>(height))),
            1, std::min(width, kLocalLumaGridMaxSide));
        return {grid_width, grid_short};
    }

    const int grid_height = std::clamp(
        static_cast<int>(std::lround(static_cast<double>(height) *
                                     static_cast<double>(grid_short) /
                                     static_cast<double>(width))),
        1, std::min(height, kLocalLumaGridMaxSide));
    return {grid_short, grid_height};
}

double local_luma_grid_gradient_sum(std::span<const float> luma,
                                    LocalLumaGridSize grid) {
    if (grid.width <= 0 || grid.height <= 0 ||
        luma.size() < static_cast<std::size_t>(kLocalLumaGridCells)) {
        return 0.0;
    }

    const auto lum_at = [&](int x, int y) -> float {
        const int cx = std::clamp(x, 0, grid.width - 1);
        const int cy = std::clamp(y, 0, grid.height - 1);
        return luma[static_cast<std::size_t>(local_luma_cell_index(cx, cy))];
    };

    double sum = 0.0;
    for (int y = 0; y < grid.height; ++y) {
        for (int x = 0; x < grid.width; ++x) {
            const float tl = lum_at(x - 1, y - 1);
            const float tc = lum_at(x,     y - 1);
            const float tr = lum_at(x + 1, y - 1);
            const float ml = lum_at(x - 1, y);
            const float mr = lum_at(x + 1, y);
            const float bl = lum_at(x - 1, y + 1);
            const float bc = lum_at(x,     y + 1);
            const float br = lum_at(x + 1, y + 1);
            const float gx = -tl - 2.0f * ml - bl + tr + 2.0f * mr + br;
            const float gy = -tl - 2.0f * tc - tr + bl + 2.0f * bc + br;
            sum += static_cast<double>(std::sqrt(gx * gx + gy * gy));
        }
    }
    return sum;
}

void finalize_image_stats(const ImageAnalysisInputs& inputs,
                          const FrameAnalysisParams& params,
                          ImageStats& image,
                          ImageDebugStats& debug) {
    image = {};
    debug = {};
    image.width = inputs.width;
    image.height = inputs.height;
    debug.luma_histogram = inputs.luma_histogram;
    debug.saturation_histogram = inputs.saturation_histogram;
    debug.hue_histogram = inputs.hue_histogram;

    const std::size_t n = static_cast<std::size_t>(std::max(inputs.width, 0)) *
                          static_cast<std::size_t>(std::max(inputs.height, 0));
    if (n == 0) return;

    const int near_black_cutoff_bin = std::clamp(
        static_cast<int>(std::floor(static_cast<double>(params.near_black_luma) * 255.0 +
                                    1.0e-6)),
        0, 255);
    const int near_white_cutoff_bin = std::clamp(
        static_cast<int>(std::ceil(static_cast<double>(params.near_white_luma) * 255.0 -
                                   1.0e-6)),
        0, 255);

    double luma_sum = 0.0;
    double luma_squared_sum = 0.0;
    std::size_t near_black_count = 0;
    std::size_t near_white_count = 0;
    for (int i = 0; i < kLumaBins; ++i) {
        const int count_i = std::max(inputs.luma_histogram[i], 0);
        const double count = static_cast<double>(count_i);
        const double luma = static_cast<double>(i) / 255.0;
        luma_sum += count * luma;
        luma_squared_sum += count * luma * luma;
        if (i <= near_black_cutoff_bin) {
            near_black_count += static_cast<std::size_t>(count_i);
        }
        if (i >= near_white_cutoff_bin) {
            near_white_count += static_cast<std::size_t>(count_i);
        }
    }

    const double inv_n = 1.0 / static_cast<double>(n);
    const double mean = luma_sum * inv_n;
    const double variance = std::max(0.0, luma_squared_sum * inv_n - mean * mean);
    image.mean_luma = static_cast<float>(mean);
    image.median_luma = histogram_quantile_unit(inputs.luma_histogram, n, 0.50f, 255.0f);
    image.p05_luma = histogram_quantile_unit(inputs.luma_histogram, n, 0.05f, 255.0f);
    image.p95_luma = histogram_quantile_unit(inputs.luma_histogram, n, 0.95f, 255.0f);
    debug.p01_luma = histogram_quantile_unit(inputs.luma_histogram, n, 0.01f, 255.0f);
    debug.p10_luma = histogram_quantile_unit(inputs.luma_histogram, n, 0.10f, 255.0f);
    debug.p90_luma = histogram_quantile_unit(inputs.luma_histogram, n, 0.90f, 255.0f);
    debug.p99_luma = histogram_quantile_unit(inputs.luma_histogram, n, 0.99f, 255.0f);
    image.near_black_fraction =
        static_cast<float>(static_cast<double>(near_black_count) * inv_n);
    image.near_white_fraction =
        static_cast<float>(static_cast<double>(near_white_count) * inv_n);
    image.clipped_channel_fraction =
        static_cast<float>(static_cast<double>(std::max(inputs.clipped, 0)) * inv_n);
    image.rms_contrast = static_cast<float>(std::sqrt(variance));
    image.interdecile_luma_range = std::max(0.0f, debug.p90_luma - debug.p10_luma);
    image.interdecile_luma_contrast =
        image.interdecile_luma_range /
        std::max(debug.p90_luma + debug.p10_luma, 1.0e-6f);
    const int local_width = inputs.local_gradient_width > 0
        ? inputs.local_gradient_width
        : inputs.width;
    const int local_height = inputs.local_gradient_height > 0
        ? inputs.local_gradient_height
        : inputs.height;
    const std::size_t local_n =
        static_cast<std::size_t>(std::max(local_width, 0)) *
        static_cast<std::size_t>(std::max(local_height, 0));
    const float local_short_side =
        static_cast<float>(std::max(1, std::min(local_width, local_height)));
    image.local_contrast = local_n > 0
        ? clamp01(static_cast<float>((inputs.local_gradient_sum /
                                      static_cast<double>(local_n)) *
                                     local_short_side /
                                     static_cast<double>(kLocalContrastGradientScale)))
        : 0.0f;
    image.bright_neutral_fraction =
        static_cast<float>(static_cast<double>(std::max(inputs.bright_neutral, 0)) * inv_n);

    double sat_sum = 0.0;
    for (int i = 0; i < kSaturationBins; ++i) {
        const int count_i = std::max(inputs.saturation_histogram[i], 0);
        const double count = static_cast<double>(count_i);
        const double sat = static_cast<double>(i) / 255.0;
        sat_sum += count * sat;
    }
    image.mean_saturation = static_cast<float>(sat_sum * inv_n);
    image.p95_saturation =
        histogram_quantile_unit(inputs.saturation_histogram, n, 0.95f, 255.0f);

    std::size_t colored_count = 0;
    for (int count_i : inputs.hue_histogram) {
        colored_count += static_cast<std::size_t>(std::max(count_i, 0));
    }
    debug.colored_fraction =
        static_cast<float>(static_cast<double>(colored_count) * inv_n);
    debug.mean_saturation_colored = colored_count > 0
        ? static_cast<float>(inputs.colored_saturation_sum /
                             static_cast<double>(colored_count))
        : 0.0f;
    debug.saturation_coverage = debug.mean_saturation_colored * debug.colored_fraction;

    debug.luma_entropy =
        static_cast<float>(entropy_bits_from_histogram(inputs.luma_histogram, n));
    debug.luma_entropy_normalized =
        static_cast<float>(std::clamp(static_cast<double>(debug.luma_entropy) / 8.0,
                                      0.0, 1.0));
    const double hue_total =
        static_cast<double>(std::max<std::size_t>(colored_count, 1u));
    double hue_entropy = 0.0;
    for (int count_i : inputs.hue_histogram) {
        if (count_i <= 0) continue;
        const double p = static_cast<double>(count_i) / hue_total;
        hue_entropy -= p * std::log2(p);
    }
    debug.hue_entropy = static_cast<float>(hue_entropy);

    double rg_sum = 0.0;
    double rg_squared_sum = 0.0;
    for (int i = 0; i < kRgOpponentBins; ++i) {
        const double count = static_cast<double>(std::max(inputs.rg_histogram[i], 0));
        const double value = static_cast<double>(i - 255) / 255.0;
        rg_sum += count * value;
        rg_squared_sum += count * value * value;
    }
    double yb_sum = 0.0;
    double yb_squared_sum = 0.0;
    for (int i = 0; i < kYbOpponentBins; ++i) {
        const double count = static_cast<double>(std::max(inputs.yb_histogram[i], 0));
        const double value = static_cast<double>(i - 510) / 510.0;
        yb_sum += count * value;
        yb_squared_sum += count * value * value;
    }
    const double rg_mean = rg_sum * inv_n;
    const double yb_mean = yb_sum * inv_n;
    const double rg_var = std::max(0.0, rg_squared_sum * inv_n - rg_mean * rg_mean);
    const double yb_var = std::max(0.0, yb_squared_sum * inv_n - yb_mean * yb_mean);
    const double colorfulness =
        std::sqrt(rg_var + yb_var) + 0.3 * std::sqrt(rg_mean * rg_mean + yb_mean * yb_mean);
    debug.colorfulness_raw = static_cast<float>(colorfulness);
    image.colorfulness =
        clamp01(static_cast<float>(colorfulness / static_cast<double>(kColorfulnessNormalizingMax)));
}

ViewportXform viewport_xform(const Bounds& bounds, int width, int height) {
    const Vec2 size = bounds.max - bounds.min;
    if (size.x <= 0.0f || size.y <= 0.0f || width <= 0 || height <= 0) {
        return {1.0f, 0.0f, 0.0f};
    }
    const float sx = static_cast<float>(width) / size.x;
    const float sy = static_cast<float>(height) / size.y;
    const float s = std::min(sx, sy);
    const float ox = (static_cast<float>(width) - size.x * s) * 0.5f;
    const float oy = (static_cast<float>(height) - size.y * s) * 0.5f;
    return {s, ox, oy};
}
