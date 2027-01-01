#include "test_harness.h"

#include "session.h"

#include <array>

// Exercise the path estimator independently of how the pilot fits rates.
TEST(ears_roulette_before_and_after_a_split) {
    Shot shot;
    shot.canvas = {160, 90};
    shot.camera.bounds = Bounds{{-1, -0.5625f}, {1, 0.5625f}};
    shot.trace.depth = 5;
    shot.scene.lights.emplace_back(ProjectorLight{
        .id = "beam", .position = {-1, 0.35f}, .source_radius = 0.01f, .spread = 0,
    });
    shot.scene.materials["attenuator"] = mat_mirror(0.25f);
    shot.scene.materials["mirror"] = mat_mirror(1);
    auto bend = [&](const char* id, float x, float y, float dy, const char* material) {
        shot.scene.shapes.emplace_back(Segment{id, {x - 0.05f, y - dy}, {x + 0.05f, y + dy}, material});
    };
    // Right, down, right, up, right. Only the first reflection costs light.
    bend("a", -0.5f, 0.35f, -0.05f, "attenuator");
    bend("b", -0.5f, -0.35f, -0.05f, "mirror");
    bend("c", 0.5f, -0.35f, 0.05f, "mirror");
    bend("d", 0.5f, 0.35f, 0.05f, "mirror");

    // Roulette at b keeps about one ray in four. Make c (in the right
    // half of the 8 by 8 grid) send three copies of each survivor.
    ears::Policy plan;
    plan.records = 5;
    plan.stats.splits = 1;
    for (int i = 0; i < ears::kCells; ++i)
        plan.rates[i] = {1, i % 8 >= 4 ? 3.0f : 0.0f};

    constexpr int rays = 8192;
    RenderSession session(160, 90, Profiling::Off, plan);
    const auto paths = session.trace_paths(shot, rays);
    std::array<double, 5> energy{};
    std::array<int, 5> count{};
    for (size_t i = 0; i < paths.size(); i += kSegmentFloats) {
        const float x = paths[i], y = paths[i + 1];
        const int edge = x < -0.9f ? 0 : x < 0 ? (y > 0 ? 1 : 2) : (y < 0 ? 3 : 4);
        ++count[edge];
        energy[edge] += paths[i + 4] + paths[i + 5] + paths[i + 6];
    }
    ASSERT_EQ(count[0], rays);
    ASSERT_EQ(count[1], rays);
    ASSERT_NEAR(count[2], rays / 4, 16);
    ASSERT_EQ(count[3], 3 * count[2]);
    ASSERT_EQ(count[4], count[2]); // d keeps exactly one of each family
    for (int i = 1; i < 5; ++i)
        ASSERT_NEAR(energy[i] / energy[0], 0.25, 0.0002);
}
