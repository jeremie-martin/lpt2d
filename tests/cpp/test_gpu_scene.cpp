// What of a scene the tracer is given: its pieces, contacts, regions and lights. No GPU needed.

#include "test_harness.h"
#include "gpu_scene.h"
#include "outline.h"
#include "scene.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace {

constexpr Bounds kView{{-1, -1}, {1, 1}};

Circle circle(std::string id, float radius, std::string material) { return {std::move(id), {0, 0}, radius, std::move(material)}; }

} // namespace

TEST(only_used_wavelength_dependent_indices_need_dispersion) {
    Scene scene;
    scene.materials["lens"] = mat_glass(1.5f, 0.02f);
    ASSERT_FALSE(GPUScene(scene).dispersive);
    scene.shapes.push_back(circle("body", 0.5f, "lens"));
    ASSERT_TRUE(GPUScene(scene).dispersive);

    Material& lens = scene.materials["lens"];
    lens = mat_glass(1.5f, 0.0f, 0.5f);
    lens.color = {1.0f, 0.5f, 0.3f};
    const GPUScene coloured(scene);
    ASSERT_FALSE(coloured.dispersive);
    ASSERT_EQ(coloured.records_per_piece, 4);
    REQUIRE_TRUE(set_glass(lens, "N-BK7"));
    ASSERT_TRUE(GPUScene(scene).dispersive);
}

TEST(what_is_far_away_does_not_join_what_is_near) {
    Scene scene;
    scene.materials = {{"glass", mat_glass(1.5f)}, {"mirror", mat_mirror(1.0f)}};
    scene.shapes = {circle("outer", 1.0f, "glass"), circle("inner", 0.95f, "glass"),
                    // Two ends 1e-3 apart: two points.
                    Segment{"left", {-1, 0}, {0, 0}, "mirror"}, Segment{"right", {0.001f, 0}, {1, 0}, "mirror"}};
    const GPUScene alone(scene);
    scene.shapes.push_back(Segment{"far", {100000, 0}, {100000, 1}, "mirror"});
    const GPUScene both(scene);
    ASSERT_EQ(alone.circles.size(), 2u);
    ASSERT_EQ(both.circles.size(), 2u);
    ASSERT_EQ(both.regions.size(), (size_t)both.num_regions); // no contact layers
    REQUIRE_TRUE(alone.segments.size() == 2 && both.segments.size() == 3);
    for (int i = 0; i < 2; ++i) {
        ASSERT_EQ(both.segments[i].a[0], alone.segments[i].a[0]);
        ASSERT_EQ(both.segments[i].b[0], alone.segments[i].b[0]);
    }
}

TEST(a_mirror_on_a_circle_touches_it_wherever_it_is_and_however_short) {
    for (const float sweep : {1.5f, 0.1f, 0.001f})
        for (const float start : {0.3f, 1.57f, 1.5703f, 1.5705f, 3.1412f, 4.7f, 6.2829f}) {
            Scene scene;
            scene.materials = {{"glass", mat_glass(1.5f)}, {"mirror", mat_mirror(1.0f)}};
            scene.shapes = {circle("ball", 1.0f, "glass"), Arc{"cap", {0, 0}, 1.0f, start, sweep, "mirror"}};
            const GPUScene gpu(scene);
            float shared = 0.0f, all = 0.0f;
            for (const GPUConic& k : gpu.conics) {
                const OutlinePiece piece{{k.p0[0], k.p0[1]}, {k.p1[0], k.p1[1]}, {k.p2[0], k.p2[1]}, k.w};
                const float length = piece.length();
                all += length;
                if ((k.material >> 16) >= 1024u) shared += length; // a contact
            }
            ASSERT_NEAR(shared, sweep, 3e-5f * sweep + 5e-7f);
            ASSERT_NEAR(all, TWO_PI, 1e-3f); // each part of the circle once
        }
}

TEST(the_smaller_of_two_bodies_is_the_innermost_whatever_its_shape) {
    // The unit circle as a path, and circles just within and just around it.
    Path round{.id = "path", .vertices = {}, .material_id = "path", .closed = true};
    for (const Vec2 v : {Vec2{-1, -1}, Vec2{1, -1}, Vec2{1, 1}, Vec2{-1, 1}}) round.vertices.push_back({v, 0.0f, true});
    for (const float radius : {0.99998f, 1.00002f}) {
        Scene scene;
        scene.materials = {{"path", mat_glass(1.4f)}, {"circle", mat_glass(1.6f)}};
        scene.shapes = {round, circle("circle", radius, "circle")};
        const GPUScene gpu(scene);
        REQUIRE_TRUE(gpu.num_regions == 2);
        const float innermost = gpu.materials[gpu.regions[0].medium & 0x7fffu].cauchy_a;
        ASSERT_NEAR(innermost, radius < 1.0f ? 1.6f : 1.4f, 1e-6f);
    }
}

TEST(what_a_material_does_not_use_does_not_choose_the_coating_of_a_contact) {
    Material red = mat_diffuse(1.0f), blue = mat_diffuse(1.0f);
    red.color = {1, 0, 0};
    blue.color = {0, 0, 1};
    red.emission_spectrum = light_spectrum_color({0, 1, 0}); // it does not shine
    const auto shown = [&](float roughness, float temperature) {
        blue.roughness = roughness;
        blue.emission_spectrum.temperature = temperature;
        Scene scene;
        scene.materials = {{"red", red}, {"blue", blue}};
        scene.shapes = {Segment{"a", {0, 0}, {1, 1}, "red"}, Segment{"b", {0, 0}, {1, 1}, "blue"}};
        const GPUScene gpu(scene);
        const GPUMaterial& first = gpu.materials[gpu.regions[gpu.num_regions].medium & 0x7fffu];
        return std::vector<float>{first.spectral_c0, first.spectral_c1, first.spectral_c2};
    };
    ASSERT_TRUE(shown(0.0f, 6500.0f) == shown(1.0f, 6500.0f));
    ASSERT_TRUE(shown(0.0f, 6500.0f) == shown(0.0f, 3000.0f));
}

TEST(a_light_has_its_share_of_the_rays_however_weak_and_in_any_order) {
    constexpr int kPieces = 1024;
    constexpr float kPower = 0.00002f;
    NeonLight neon;
    neon.intensity = kPower;
    for (int i = 0; i <= kPieces; ++i) neon.vertices.push_back({{(float)i / kPieces, (float)(i % 2) / kPieces}});
    PointLight lamp;
    const double total = 1.0 + kPower * std::sqrt(2.0);
    for (const bool neon_first : {false, true}) {
        Scene scene;
        if (neon_first) scene.lights = {neon, lamp};
        else scene.lights = {lamp, neon};
        const GPULighting gpu(scene, kView, {200, 200}, {});
        REQUIRE_TRUE(gpu.lights.size() == kPieces + 1 && gpu.shares.size() == gpu.lights.size());
        ASSERT_NEAR((float)(gpu.total_power / total - 1.0), 0.0f, 1e-6f);
        double before = 0.0;
        for (size_t i = 0; i < gpu.lights.size(); ++i) {
            const double end = double(gpu.shares[i].last) + 1;
            const double share = (end - before) / 0x1p32, own = gpu.lights[i].type == 0 ? 1.0 : kPower * std::sqrt(2.0) / kPieces;
            ASSERT_NEAR((float)((share - own / total) * 0x1p32), 0.0f, 1.0f); // to the last of the 2^32 coordinates
            ASSERT_NEAR(share * gpu.shares[i].weight * total / own, 1.0, 2e-6);
            before = end;
        }
        ASSERT_EQ(before, 0x1p32);
    }
}

TEST(sub_tick_lights_do_not_take_the_whole_share_of_a_later_light) {
    Scene scene;
    PointLight bright;
    bright.spectrum = light_spectrum_lines({{500, 0, 0}, {400, 0, 1}, {600, 0, 1e-10f}, {450, 0, 0}});
    scene.lights.emplace_back(bright);
    for (int i = 0; i < 1024; ++i)
        scene.lights.emplace_back(PointLight{"", {}, 1e-15f});
    scene.lights.emplace_back(PointLight{"", {}, 0});
    scene.lights.emplace_back(PointLight{"", {}, 1e-7f});
    const GPULighting gpu(scene, kView, {200, 200}, {});
    REQUIRE_TRUE(gpu.shares.size() == 1026 && gpu.spectral_lines.size() == 2);
    uint64_t first = 0;
    for (size_t i = 0; i < gpu.shares.size(); ++i) {
        const auto share = gpu.shares[i];
        const uint64_t end = uint64_t(share.last) + 1;
        const double power = i == 0 ? 1 : i == 1025 ? 1e-7 : 1e-15;
        ASSERT_TRUE(end > first && share.weight > 0 && share.weight < 2);
        ASSERT_NEAR((end - first) * share.weight * gpu.total_power / (power * 0x1p32), 1.0, 2e-6);
        first = end;
    }
    ASSERT_EQ(first, 1ull << 32);
    ASSERT_EQ(gpu.spectral_lines[0].share.last, 0xfffffffeu);
    ASSERT_EQ(gpu.spectral_lines[1].share.last, 0xffffffffu);
    ASSERT_NEAR(gpu.spectral_lines[1].share.weight, 0x1p32 * 1e-10, 1e-7);
}

// At the boundary of two slope bins either bin may be chosen by rounding.
// Every line through a vertex or tangent to a disk must find that primitive.
static void check_ray_index(RayGrid grid) {
    GPUScene gpu(Scene{});
    for (int i = 0; i < 10; ++i) {
        const float x = 5.0f + i, y = 2.0f - i;
        gpu.circles.push_back({{x, y}, 0.3f, 0});
        gpu.segments.push_back({{x, y}, {x + 1, y + 1}, 0, 0});
        gpu.conics.push_back({{x, y}, {x + 2, y + 1}, {x, y + 1}, 0.7f, 0});
        gpu.ellipses.push_back({{x, y}, 4, 25, 1, 0, 0, 0});
    }
    const auto data = gpu.ray_index(grid);
    REQUIRE_TRUE(data.size() > 6);
    const int slopes = data[0], bins = data[1];
    ASSERT_EQ(slopes, grid == RayGrid::Fine ? 64 : 32);
    const float cx = std::bit_cast<float>(data[2]), cy = std::bit_cast<float>(data[3]);
    const float scale = std::bit_cast<float>(data[4]);
    const auto words = std::span(data).subspan(6);
    const int cells = 2 * slopes * bins;
    const size_t sentinel = 4 * (cells + 1);
    REQUIRE_TRUE(words.size() > sentinel);
    ASSERT_EQ(words.front(), 2 * (sentinel + 1));
    ASSERT_EQ((words[sentinel] + 1) / 2, words.size());
    const auto list = [&](int cell, int kind) {
        const int j = cell * 4 + kind;
        REQUIRE_TRUE(words[j] <= words[j + 1] && words[j + 1] <= 2 * words.size());
        std::vector<uint32_t> indices;
        for (uint32_t k = words[j]; k < words[j + 1]; ++k)
            indices.push_back((words[k / 2] >> (16 * (k % 2))) & 0xffffu);
        return indices;
    };
    for (int kind = 0; kind < 4; ++kind) {
        for (int cell = 0; cell <= cells; ++cell) {
            const auto indices = list(cell, kind);
            REQUIRE_TRUE(std::adjacent_find(indices.begin(), indices.end(), std::greater_equal<>()) == indices.end());
            REQUIRE_TRUE(indices.empty() || indices.back() < 10);
        }
        // The extra cell is the exhaustive search used for distant origins.
        ASSERT_EQ(list(cells, kind).size(), 10u);
    }
    for (int row = 0; row < 2 * slopes; ++row) {
        for (int side : {0, 1}) {
            const float m = 2.0f * ((row % slopes) + side) / slopes - 1;
            for (uint32_t i = 0; i < gpu.circles.size(); ++i) {
                const auto check = [&](int kind, const float* p, float radius = 0) {
                    const float x = p[0] - cx, y = p[1] - cy;
                    const float b = row < slopes ? y - m * x : x - m * y;
                    const float tangent = b + radius * std::hypot(1.0f, m);
                    const int col = std::clamp(int(tangent * scale + 0.5f * bins), 0, bins - 1);
                    const auto candidates = list(row * bins + col, kind);
                    REQUIRE_TRUE(std::binary_search(candidates.begin(), candidates.end(), i));
                };
                for (float sign : {-1.0f, 1.0f}) {
                    check(0, gpu.circles[i].center, sign * 0.3f);
                    check(3, gpu.ellipses[i].center, sign * 0.5f);
                }
                check(1, gpu.segments[i].a);
                check(1, gpu.segments[i].b);
                check(2, gpu.conics[i].p0);
                check(2, gpu.conics[i].p1);
                check(2, gpu.conics[i].p2);
            }
        }
    }
}

TEST(ray_index_covers_both_ends_of_every_slope_interval) {
    check_ray_index(RayGrid::Standard);
    check_ray_index(RayGrid::Fine);
}

TEST(ray_index_keeps_large_primitive_numbers) {
    GPUScene gpu(Scene{});
    for (int i = 0; i < 8192; ++i)
        gpu.circles.push_back({{static_cast<float>(i), 0}, 0.1f, 0});
    const auto data = gpu.ray_index();
    REQUIRE_TRUE(data.size() > 6);
    const auto words = std::span(data).subspan(6);
    const auto last_cell = 2 * data[0] * data[1];
    const uint32_t first = words[4 * last_cell];
    ASSERT_EQ(words[4 * last_cell + 1] - first, 8192u);
    REQUIRE_TRUE(first + 8192 <= 2 * words.size());
    for (uint32_t i = 0; i < 8192; ++i) {
        const auto j = first + i;
        ASSERT_EQ((words[j / 2] >> (16 * (j % 2))) & 0xffffu, i);
    }
}

TEST(a_fine_grid_falls_back_to_standard_when_roundoff_exceeds_its_bin_width) {
    GPUScene gpu(Scene{});
    gpu.circles.resize(32, GPUCircle{{75, 0}, 1, 0});
    const auto standard = gpu.ray_index();
    REQUIRE_TRUE(!standard.empty());
    ASSERT_TRUE(standard == gpu.ray_index(RayGrid::Fine));
}

TEST(ray_index_falls_back_when_the_lists_would_exceed_the_budget) {
    GPUScene gpu(Scene{});
    gpu.circles.resize(1024, GPUCircle{{0, 0}, 1, 0});
    ASSERT_TRUE(gpu.ray_index().empty());
}
