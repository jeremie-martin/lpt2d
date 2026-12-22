// Angles and arcs, polygon winding and per-corner options, and how deep media nest.

#include "test_harness.h"
#include "geometry.h"
#include "scene.h"

#include <cmath>
#include <vector>

namespace {

Arc make_arc(Vec2 center, float radius, float angle_start, float sweep) {
    return {.id = {}, .center = center, .radius = radius,
            .angle_start = angle_start, .sweep = sweep, .material_id = {}};
}

Polygon triangle() {
    Polygon p;
    p.vertices = {{0, 0}, {1, 0}, {0, 1}};
    return p;
}

} // namespace

// ─── Angles and arcs ────────────────────────────────────────────────────

TEST(angles_are_brought_into_one_turn) {
    const float cases[][2] = {
        {0.0f, 0.0f}, {PI, PI}, {-PI, PI}, {TWO_PI, 0.0f}, {-PI / 2.0f, 1.5f * PI},
        {3.0f * TWO_PI + 0.5f, 0.5f}, {-7.0f, 2.0f * TWO_PI - 7.0f},
    };
    for (const auto& c : cases) {
        const float angle = normalize_angle(c[0]);
        ASSERT_TRUE(angle >= 0.0f && angle < TWO_PI);
        ASSERT_NEAR(angle, c[1], 1e-5f);
    }
}

TEST(a_sweep_is_between_nothing_and_a_full_turn) {
    const float cases[][2] = {{0.0f, 0.0f}, {PI, PI}, {TWO_PI, TWO_PI}, {-1.0f, 0.0f}, {10.0f, TWO_PI}};
    for (const auto& c : cases)
        ASSERT_NEAR(clamp_arc_sweep(c[0]), c[1], 0.0f);
}

TEST(an_arc_runs_counter_clockwise_from_its_start) {
    const Arc quarter = make_arc({1, 2}, 3.0f, 0.0f, PI / 2.0f);
    ASSERT_NEAR(arc_end_angle(quarter), PI / 2.0f, 1e-6f);
    ASSERT_NEAR(arc_mid_angle(quarter), PI / 4.0f, 1e-6f);
    ASSERT_NEAR(arc_start_point(quarter).x, 4.0f, 1e-6f);
    ASSERT_NEAR(arc_start_point(quarter).y, 2.0f, 1e-6f);
    ASSERT_NEAR(arc_end_point(quarter).x, 1.0f, 1e-6f);
    ASSERT_NEAR(arc_end_point(quarter).y, 5.0f, 1e-6f);
    ASSERT_NEAR(arc_mid_point(quarter).x, 1.0f + 3.0f * std::sqrt(0.5f), 1e-6f);
    ASSERT_NEAR(arc_mid_point(quarter).y, 2.0f + 3.0f * std::sqrt(0.5f), 1e-6f);

    // Past the angle zero: from 5.5 over 2 radians, to 7.5 - 2 pi.
    const Arc across = make_arc({0, 0}, 1.0f, 5.5f, 2.0f);
    ASSERT_NEAR(arc_end_angle(across), 7.5f - TWO_PI, 1e-6f);
    ASSERT_TRUE(angle_in_arc(0.2f, across));
    ASSERT_TRUE(angle_in_arc(6.0f, across));
    ASSERT_FALSE(angle_in_arc(3.0f, across));

    const Arc half = make_arc({0, 0}, 1.0f, 0.0f, PI);
    ASSERT_TRUE(angle_in_arc(0.5f, half));
    ASSERT_FALSE(angle_in_arc(4.0f, half));
    const Arc full = make_arc({0, 0}, 1.0f, 0.0f, TWO_PI);
    ASSERT_NEAR(arc_end_angle(full), 0.0f, 1e-5f);
    for (const float angle : {0.0f, PI, 4.0f})
        ASSERT_TRUE(angle_in_arc(angle, full));
}

TEST(the_box_of_an_arc_holds_its_ends_and_the_extremes_it_passes) {
    const auto expect = [](const Arc& arc, float x0, float y0, float x1, float y1) {
        const Bounds b = arc_bounds(arc);
        ASSERT_NEAR(b.min.x, x0, 1e-5f);
        ASSERT_NEAR(b.min.y, y0, 1e-5f);
        ASSERT_NEAR(b.max.x, x1, 1e-5f);
        ASSERT_NEAR(b.max.y, y1, 1e-5f);
    };
    expect(make_arc({1, 2}, 3.0f, 0.0f, TWO_PI), -2.0f, -1.0f, 4.0f, 5.0f);
    expect(make_arc({0, 0}, 1.0f, 0.0f, PI / 2.0f), 0.0f, 0.0f, 1.0f, 1.0f);
    // From straight up to straight down by the left: through (-1, 0), and no further right than its ends.
    expect(make_arc({0, 0}, 1.0f, PI / 2.0f, PI), -1.0f, -1.0f, 0.0f, 1.0f);
    // A short arc that passes no extreme is boxed by its two ends.
    const float c = std::cos(0.5f), s = std::sin(0.5f);
    expect(make_arc({0, 0}, 2.0f, 0.5f, 0.5f), 2.0f * std::cos(1.0f), 2.0f * s, 2.0f * c, 2.0f * std::sin(1.0f));
}

// ─── Polygons ───────────────────────────────────────────────────────────

TEST(winding_is_the_sign_of_the_area) {
    Polygon p = triangle();
    ASSERT_NEAR(polygon_signed_area2(p), 1.0f, 1e-6f);
    ASSERT_FALSE(polygon_is_clockwise(p));
    p.vertices = {{0, 0}, {0, 1}, {1, 0}};
    ASSERT_NEAR(polygon_signed_area2(p), -1.0f, 1e-6f);
    ASSERT_TRUE(polygon_is_clockwise(p));
    p.vertices = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    ASSERT_NEAR(polygon_signed_area2(p), 2.0f, 1e-6f);
    p.vertices = {{0, 0}, {1, 0}, {2, 0}};
    ASSERT_NEAR(polygon_signed_area2(p), 0.0f, 1e-6f);
}

TEST(a_corner_takes_its_own_radius_and_join_or_the_polygons) {
    Polygon p = triangle();
    p.corner_radius = 0.5f;
    for (int i = 0; i < 3; ++i) {
        ASSERT_NEAR(polygon_effective_corner_radius(p, i), 0.5f, 0.0f);
        ASSERT_EQ(polygon_effective_join_mode(p, i), PolygonJoinMode::Auto);
    }
    p.corner_radii = {0.1f, 0.2f, 0.3f};
    p.join_modes = {PolygonJoinMode::Sharp, PolygonJoinMode::Smooth, PolygonJoinMode::Auto};
    ASSERT_NEAR(polygon_effective_corner_radius(p, 1), 0.2f, 0.0f);
    ASSERT_NEAR(polygon_effective_corner_radius(p, 2), 0.3f, 0.0f);
    ASSERT_EQ(polygon_effective_join_mode(p, 0), PolygonJoinMode::Sharp);
    ASSERT_EQ(polygon_effective_join_mode(p, 1), PolygonJoinMode::Smooth);
    // Lists of the wrong length are not valid (test_scene.cpp) and are not read.
    p.corner_radii = {0.1f, 0.2f};
    p.join_modes = {PolygonJoinMode::Sharp};
    ASSERT_NEAR(polygon_effective_corner_radius(p, 0), 0.5f, 0.0f);
    ASSERT_EQ(polygon_effective_join_mode(p, 0), PolygonJoinMode::Auto);
}
