// Frame analysis: what `GpuImageAnalyzer` (the analyser every rendered frame
// goes through) reports about images whose statistics are known by
// construction.

#include "test_harness.h"

#include "gpu_image_analysis.h"
#include "headless.h"
#include "image_analysis.h"
#include "scene.h"
#include "session.h"

#include <GL/glew.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace {

constexpr float kPi = 3.14159265358979323846f;

using Image = std::vector<std::uint8_t>; // RGB8, top row first

struct Rgb {
    std::uint8_t r, g, b;
};

Image solid(int w, int h, Rgb c) {
    Image image(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 3u);
    for (std::size_t i = 0; i < image.size(); i += 3) {
        image[i] = c.r;
        image[i + 1] = c.g;
        image[i + 2] = c.b;
    }
    return image;
}

Image pixels(std::initializer_list<Rgb> row) {
    Image image;
    for (const Rgb& c : row) image.insert(image.end(), {c.r, c.g, c.b});
    return image;
}

Image half_black_half_white(int w, int h) {
    Image image = solid(w, h, {0, 0, 0});
    std::fill(image.begin() + static_cast<std::ptrdiff_t>(image.size() / 2), image.end(), std::uint8_t{255});
    return image;
}

void draw_disc(Image& image, int w, int h, float cx, float cy, float radius, Rgb c) {
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const float dx = static_cast<float>(x) - cx, dy = static_cast<float>(y) - cy;
            if (dx * dx + dy * dy > radius * radius) continue;
            const std::size_t i = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 3u;
            image[i] = c.r;
            image[i + 1] = c.g;
            image[i + 2] = c.b;
        }
}

Image disc(int w, int h, float cx, float cy, float radius, Rgb c = {255, 255, 255}) {
    Image image = solid(w, h, {0, 0, 0});
    draw_disc(image, w, h, cx, cy, radius, c);
    return image;
}

const Bounds kSquare{Vec2{-1.0f, -1.0f}, Vec2{1.0f, 1.0f}};

// The analyser in a context of its own, as a renderer has it; made current for each call because
// render sessions elsewhere in this binary bring theirs.
FrameAnalysis analyze(const Image& rgb, int w, int h, const Bounds& bounds = kSquare,
                      std::span<const LightRef> lights = {}, const FrameAnalysisParams& params = {}) {
    struct Gpu {
        HeadlessGL gl;
        GpuImageAnalyzer analyzer;
        bool ready = false;
    };
    static Gpu gpu;
    if (!gpu.ready) {
        REQUIRE_TRUE(gpu.gl.init() && gpu.gl.make_current());
        glewExperimental = GL_TRUE;
        REQUIRE_TRUE(glewContextInit() == GLEW_OK);
        REQUIRE_TRUE(gpu.analyzer.init());
        gpu.ready = true;
    }
    REQUIRE_TRUE(gpu.gl.make_current());
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, w, h, 0, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);
    FrameAnalysis analysis = gpu.analyzer.analyze(texture, w, h, bounds, lights, params);
    glDeleteTextures(1, &texture);
    return analysis;
}

constexpr float u8(float value) { return value / 255.0f; }

} // namespace

// ─── Image statistics ───────────────────────────────────────────────────

TEST(a_flat_grey_image_has_one_luminance_and_no_contrast_or_colour) {
    for (int size : {1, 4, 16}) {
        const FrameAnalysis a = analyze(solid(size, size, {128, 128, 128}), size, size);
        ASSERT_EQ(a.image.width, size);
        ASSERT_EQ(a.image.height, size);
        for (float luma : {a.image.mean_luma, a.image.p05_luma, a.image.median_luma, a.image.p95_luma,
                           a.debug.p01_luma, a.debug.p10_luma, a.debug.p90_luma, a.debug.p99_luma})
            ASSERT_NEAR(luma, u8(128.0f), u8(1.0f));
        for (float none : {a.image.rms_contrast, a.image.local_contrast, a.image.mean_saturation,
                           a.image.colorfulness, a.debug.colored_fraction, a.debug.saturation_coverage,
                           a.debug.hue_entropy, a.debug.luma_entropy_normalized, a.image.near_black_fraction,
                           a.image.near_white_fraction, a.image.clipped_channel_fraction})
            ASSERT_NEAR(none, 0.0f, 1e-6f);
        ASSERT_TRUE(a.lights.empty());
    }
}

TEST(near_black_and_near_white_are_counted_up_to_their_thresholds) {
    // The defaults are 10 and 245: one pixel on each side of both.
    const FrameAnalysis a = analyze(pixels({{7, 7, 7}, {10, 10, 10}, {245, 245, 245}, {248, 248, 248}}), 4, 1);
    ASSERT_NEAR(a.image.near_black_fraction, 0.5f, 1e-6f);
    ASSERT_NEAR(a.image.near_white_fraction, 0.5f, 1e-6f);
}

TEST(percentiles_and_entropy_of_four_levels) {
    const FrameAnalysis a = analyze(pixels({{0, 0, 0}, {64, 64, 64}, {128, 128, 128}, {255, 255, 255}}), 4, 1);
    ASSERT_NEAR(a.debug.p01_luma, 0.0f, 1e-6f);
    ASSERT_NEAR(a.debug.p10_luma, 0.0f, 1e-6f);
    ASSERT_NEAR(a.image.p05_luma, 0.0f, 1e-6f);
    ASSERT_NEAR(a.debug.p90_luma, 1.0f, 1e-6f);
    ASSERT_NEAR(a.image.p95_luma, 1.0f, 1e-6f);
    ASSERT_NEAR(a.image.interdecile_luma_range, 1.0f, 1e-6f);
    // Four levels equally filled: two bits, of the eight a byte can hold.
    ASSERT_NEAR(a.debug.luma_entropy, 2.0f, 1e-6f);
    ASSERT_NEAR(a.debug.luma_entropy_normalized, 0.25f, 1e-6f);
}

TEST(half_black_half_white) {
    const FrameAnalysis a = analyze(half_black_half_white(32, 32), 32, 32);
    ASSERT_NEAR(a.image.mean_luma, 0.5f, u8(1.0f));
    ASSERT_NEAR(a.image.rms_contrast, 0.5f, u8(1.0f)); // the standard deviation of half 0, half 1
    ASSERT_NEAR(a.image.p05_luma, 0.0f, u8(1.0f));
    ASSERT_NEAR(a.debug.p99_luma, 1.0f, u8(1.0f));
    ASSERT_NEAR(a.image.near_black_fraction, 0.5f, 1e-4f);
    ASSERT_NEAR(a.image.near_white_fraction, 0.5f, 1e-4f);
    ASSERT_NEAR(a.image.clipped_channel_fraction, 0.5f, 1e-4f);
}

TEST(local_contrast_sees_structure_at_any_resolution_and_not_pixel_noise) {
    // One edge across the image: the same at twice the resolution.
    const float low = analyze(half_black_half_white(32, 32), 32, 32).image.local_contrast;
    const float high = analyze(half_black_half_white(64, 64), 64, 64).image.local_contrast;
    ASSERT_TRUE(low > 0.05f && low < 0.25f);
    ASSERT_NEAR(low, high, 0.02f);

    // A checkerboard of single pixels has as much contrast as can be told from noise, and no structure.
    const int size = 128;
    Image noise = solid(size, size, {96, 96, 96});
    for (int y = 0; y < size; ++y)
        for (int x = (y + 1) % 2; x < size; x += 2)
            std::fill_n(noise.begin() + (y * size + x) * 3, 3, std::uint8_t{160});
    const FrameAnalysis a = analyze(noise, size, size);
    ASSERT_NEAR(a.image.rms_contrast, u8(32.0f), u8(1.0f));
    ASSERT_TRUE(a.image.local_contrast < 0.02f);
}

TEST(colour_statistics) {
    // Bright and neutral: the two whites, not the red (coloured) nor the dark grey.
    ASSERT_NEAR(analyze(pixels({{255, 255, 255}, {220, 220, 220}, {255, 0, 0}, {64, 64, 64}}), 4, 1)
                    .image.bright_neutral_fraction, 0.5f, 1e-6f);

    // One channel at its maximum is enough to be clipped.
    ASSERT_NEAR(analyze(solid(2, 2, {255, 0, 0}), 2, 2).image.clipped_channel_fraction, 1.0f, 1e-6f);

    // Saturation (200 - 190) / 200 = 0.05 is the threshold itself: not coloured. A step over, it is.
    const FrameAnalysis at = analyze(pixels({{200, 190, 190}}), 1, 1);
    ASSERT_NEAR(at.image.mean_saturation, 0.05f, u8(1.0f));
    ASSERT_NEAR(at.debug.colored_fraction, 0.0f, 1e-6f);
    ASSERT_NEAR(at.debug.mean_saturation_colored, 0.0f, 1e-6f);
    const FrameAnalysis over = analyze(pixels({{200, 190, 190}, {200, 188, 188}}), 2, 1);
    ASSERT_NEAR(over.image.mean_saturation, 0.5f * (0.05f + 0.06f), u8(1.0f));
    ASSERT_NEAR(over.debug.colored_fraction, 0.5f, 1e-6f);
    ASSERT_NEAR(over.debug.mean_saturation_colored, 0.06f, u8(1.0f)); // measured in steps of 1 / 255

    // Columns of pure red, green and blue: every pixel saturated, three hues equally (log2 3 bits).
    const int w = 36, h = 4;
    Image primaries = solid(w, h, {0, 0, 0});
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            primaries[static_cast<std::size_t>((y * w + x) * 3 + x % 3)] = 255;
    const FrameAnalysis a = analyze(primaries, w, h);
    ASSERT_NEAR(a.debug.colored_fraction, 1.0f, 1e-4f);
    ASSERT_NEAR(a.image.mean_saturation, 1.0f, 0.01f);
    ASSERT_NEAR(a.image.p95_saturation, 1.0f, 0.01f);
    ASSERT_NEAR(a.debug.saturation_coverage, 1.0f, 0.01f);
    ASSERT_NEAR(a.debug.hue_entropy, std::log2(3.0f), 0.02f);
    ASSERT_TRUE(a.image.colorfulness > 0.5f);
}

// ─── The appearance of a light ──────────────────────────────────────────

TEST(a_disc_around_a_light_is_measured_as_that_disc) {
    const int size = 128;
    const float radius = 20.0f;
    const std::vector<LightRef> lights = {LightRef{"lamp", 0.0f, 0.0f}};
    for (const Rgb colour : {Rgb{255, 255, 255}, Rgb{0, 255, 0}}) {
        const FrameAnalysis a = analyze(disc(size, size, 64.0f, 64.0f, radius, colour), size, size, kSquare, lights);
        REQUIRE_TRUE(a.lights.size() == 1);
        const PointLightAppearance& light = a.lights[0];
        const float luminance = colour.r ? 1.0f : 0.7152f; // a green disc is measured by its luminance
        ASSERT_TRUE(light.visible);
        ASSERT_NEAR(light.image_x, 64.0f, 0.5f);
        ASSERT_NEAR(light.image_y, 64.0f, 0.5f);
        ASSERT_NEAR(light.radius_ratio, radius / size, 0.01f);
        ASSERT_NEAR(light.saturated_radius_ratio, radius / size, 0.01f);
        ASSERT_NEAR(light.coverage_fraction, kPi * radius * radius / (size * size), 0.005f);
        ASSERT_NEAR(light.background_luminance, 0.0f, 1e-6f);
        ASSERT_NEAR(light.peak_luminance, luminance, 0.01f);
        ASSERT_NEAR(light.peak_contrast, luminance, 0.01f);
        ASSERT_TRUE(light.transition_width_ratio <= 0.06f); // a hard edge, to the width of a ring of the profile
        ASSERT_TRUE(!light.touches_frame_edge);
    }
}

TEST(the_measure_of_a_disc_does_not_depend_on_the_resolution) {
    const std::vector<LightRef> lights = {LightRef{"lamp", 0.0f, 0.0f}};
    const FrameAnalysis low = analyze(disc(64, 64, 32.0f, 32.0f, 9.0f), 64, 64, kSquare, lights);
    const FrameAnalysis high = analyze(disc(128, 128, 64.0f, 64.0f, 18.0f), 128, 128, kSquare, lights);
    REQUIRE_TRUE(low.lights.size() == 1 && high.lights.size() == 1);
    ASSERT_NEAR(low.lights[0].radius_ratio, 9.0f / 64.0f, 0.02f);
    ASSERT_NEAR(high.lights[0].radius_ratio, 9.0f / 64.0f, 0.02f);
    ASSERT_NEAR(low.lights[0].saturated_radius_ratio, high.lights[0].saturated_radius_ratio, 0.02f);
}

TEST(two_lights_keep_their_own_discs) {
    const int w = 128, h = 64;
    Image image = solid(w, h, {0, 0, 0});
    draw_disc(image, w, h, 32.0f, 32.0f, 10.0f, {255, 255, 255});
    draw_disc(image, w, h, 96.0f, 32.0f, 6.0f, {255, 255, 255});
    const Bounds bounds{Vec2{-1.0f, -0.5f}, Vec2{1.0f, 0.5f}};
    const std::vector<LightRef> lights = {LightRef{"left", -0.5f, 0.0f}, LightRef{"right", 0.5f, 0.0f}};
    const FrameAnalysis a = analyze(image, w, h, bounds, lights);
    REQUIRE_TRUE(a.lights.size() == 2);
    ASSERT_EQ(a.lights[0].id, std::string("left"));
    ASSERT_EQ(a.lights[1].id, std::string("right"));
    ASSERT_NEAR(a.lights[0].image_x, 32.0f, 0.5f);
    ASSERT_NEAR(a.lights[1].image_x, 96.0f, 0.5f);
    ASSERT_TRUE(a.lights[0].visible && a.lights[1].visible);
    ASSERT_NEAR(a.lights[0].radius_ratio, 10.0f / 64.0f, 0.03f);
    ASSERT_NEAR(a.lights[1].radius_ratio, 6.0f / 64.0f, 0.03f);
}

TEST(a_disc_cut_by_the_frame_is_measured_with_less_confidence) {
    const int size = 128;
    const std::vector<LightRef> whole = {LightRef{"lamp", 0.0f, 0.0f}};
    const std::vector<LightRef> cut = {LightRef{"lamp", -0.875f, 0.0f}};
    const FrameAnalysis inside = analyze(disc(size, size, 64.0f, 64.0f, 16.0f), size, size, kSquare, whole);
    const FrameAnalysis at_edge = analyze(disc(size, size, 8.0f, 64.0f, 16.0f), size, size, kSquare, cut);
    REQUIRE_TRUE(inside.lights.size() == 1 && at_edge.lights.size() == 1);
    ASSERT_TRUE(at_edge.lights[0].visible);
    ASSERT_TRUE(at_edge.lights[0].touches_frame_edge);
    ASSERT_TRUE(at_edge.lights[0].radius_ratio > 0.0f);
    ASSERT_TRUE(at_edge.lights[0].confidence < 0.8f * inside.lights[0].confidence);
}

TEST(lights_are_listed_but_not_measured_when_that_is_turned_off) {
    FrameAnalysisParams params;
    params.analyze_lights = false;
    const std::vector<LightRef> lights = {LightRef{"a", -0.3f, 0.0f}, LightRef{"b", 0.3f, 0.0f}};
    const FrameAnalysis a = analyze(disc(64, 64, 32.0f, 32.0f, 10.0f), 64, 64, kSquare, lights, params);
    REQUIRE_TRUE(a.lights.size() == 2);
    ASSERT_EQ(a.lights[0].id, std::string("a"));
    ASSERT_EQ(a.lights[1].id, std::string("b"));
    ASSERT_TRUE(!a.lights[0].visible && !a.lights[1].visible);
    ASSERT_NEAR(a.lights[0].radius_ratio, 0.0f, 1e-6f);
    ASSERT_NEAR(a.image.mean_luma, kPi * 100.0f / (64.0f * 64.0f), 0.01f); // the image is still measured
}

// ─── Through a render session ───────────────────────────────────────────

TEST(render_session_analysis_keeps_display_texture_y_convention) {
    constexpr int w = 128;
    constexpr int h = 128;

    Scene scene;
    Material fill;
    fill.fill = 5.0f;
    scene.materials["fill"] = fill;
    scene.shapes.emplace_back(Circle{"disc", Vec2{0.0f, 0.5f}, 0.2f, "fill"});
    scene.lights.emplace_back(PointLight{"light_0", Vec2{0.0f, 0.5f}, 1.0f});

    Shot shot;
    shot.scene = scene;
    shot.camera.center = Vec2{0.0f, 0.0f};
    shot.camera.width = 2.0f;
    shot.canvas = Canvas{w, h};
    shot.look.exposure = 0.0f;
    shot.look.gamma = 1.0f;
    shot.look.tonemap = ToneMap::None;
    shot.look.normalize = NormalizeMode::Fixed;
    shot.look.normalize_ref = 1.0f;
    shot.trace.rays = 0;
    shot.trace.batch = 1;
    shot.trace.depth = 1;

    RenderSession session(w, h);
    RenderResult rr = session.render_shot(shot, 0, true);

    double sum_x = 0.0;
    double sum_y = 0.0;
    int bright = 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::size_t i =
                (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                 static_cast<std::size_t>(x)) * 3u;
            const auto mx = std::max({rr.pixels[i + 0], rr.pixels[i + 1], rr.pixels[i + 2]});
            if (mx > 100u) {
                sum_x += static_cast<double>(x);
                sum_y += static_cast<double>(y);
                ++bright;
            }
        }
    }

    REQUIRE_TRUE(bright > 0);
    const double image_cx = sum_x / static_cast<double>(bright);
    const double image_cy = sum_y / static_cast<double>(bright);
    REQUIRE_TRUE(rr.analysis.lights.size() == 1);
    const auto& light = rr.analysis.lights[0];

    ASSERT_NEAR(image_cx, 63.5, 1.0);
    ASSERT_NEAR(image_cy, 31.5, 1.0);
    ASSERT_NEAR(light.image_x, 64.0f, 0.5f);
    ASSERT_NEAR(light.image_y, 32.0f, 0.5f);
    ASSERT_TRUE(light.visible);
    ASSERT_NEAR(light.radius_ratio, 0.10f, 0.03f);
    ASSERT_TRUE(light.confidence > 0.0f);
}
