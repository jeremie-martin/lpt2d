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

// ─── How deep media nest ────────────────────────────────────────────────

namespace {

Scene glass_scene() {
    Scene scene;
    scene.materials["glass"] = mat_glass(1.5f);
    scene.materials["mirror"] = mat_mirror(0.9f);
    return scene;
}

void add_disc(Scene& scene, Vec2 center, float radius, const char* material = "glass") {
    scene.shapes.push_back(Circle{.id = "", .center = center, .radius = radius, .material_id = material});
}

// A thin bar over the origin, turned by `angle`, most of it on one side: the middle of none of
// its sides is near the origin.
Polygon bar(float angle) {
    Polygon p;
    p.material_id = "glass";
    const Vec2 along{std::cos(angle), std::sin(angle)}, across{-0.02f * along.y, 0.02f * along.x};
    p.vertices = {along * -0.3f - across, along * 1.7f - across, along * 1.7f + across, along * -0.3f + across};
    return p;
}

} // namespace

TEST(media_nest_as_deep_as_shapes_overlap_at_one_point) {
    // Discs inside one another: as deep as there are discs, at their centre.
    Scene nested = glass_scene();
    for (int i = 0; i < 9; ++i) add_disc(nested, {0.3f, -0.2f}, 0.9f - 0.05f * static_cast<float>(i));
    ASSERT_FALSE(media_nested_deeper_than(nested, 9).has_value());
    const auto where = media_nested_deeper_than(nested, 8);
    REQUIRE_TRUE(where.has_value());
    ASSERT_TRUE((*where - Vec2{0.3f, -0.2f}).length() < 0.5f); // inside the smallest
    ASSERT_TRUE(media_nested_deeper_than(nested).has_value());  // the tracer's limit is 8

    // Only what bounds a medium counts: with one of the nine a mirror there are eight.
    Scene one_mirror = nested;
    shape_material_id(one_mirror.shapes[4]) = "mirror";
    ASSERT_FALSE(media_nested_deeper_than(one_mirror, 8).has_value());

    // The same discs in a group that is moved, turned and enlarged nest as deep, somewhere else.
    Scene grouped = glass_scene();
    Group group;
    group.transform = {.translate = {5.0f, 0.0f}, .rotate = 0.5f, .scale = {2.0f, 2.0f}};
    group.shapes = nested.shapes;
    grouped.groups.push_back(group);
    const auto moved = media_nested_deeper_than(grouped, 8);
    REQUIRE_TRUE(moved.has_value());
    ASSERT_TRUE((*moved - group.transform.apply({0.3f, -0.2f})).length() < 1.0f);
}

TEST(media_that_cross_nest_only_where_they_all_do) {
    // Nine bars through one point overlap there and nowhere else: a patch bounded by none of
    // their corners. Eight do not exceed eight.
    Scene star = glass_scene();
    for (int i = 0; i < 9; ++i) star.shapes.push_back(bar(TWO_PI * static_cast<float>(i) / 9.0f));
    ASSERT_FALSE(media_nested_deeper_than(star, 9).has_value());
    const auto where = media_nested_deeper_than(star, 8);
    REQUIRE_TRUE(where.has_value());
    ASSERT_TRUE(where->length() < 0.02f);
    star.shapes.pop_back();
    ASSERT_FALSE(media_nested_deeper_than(star, 8).has_value());
}

TEST(media_whose_boxes_overlap_need_not_nest) {
    // Two stacks of five discs on a diagonal: the boxes of all ten hold the origin, no disc does,
    // and the stacks do not touch.
    Scene scene = glass_scene();
    for (int i = 0; i < 5; ++i) {
        add_disc(scene, {0.6f, 0.6f}, 0.8f - 0.01f * static_cast<float>(i));
        add_disc(scene, {-0.6f, -0.6f}, 0.8f - 0.01f * static_cast<float>(i));
    }
    ASSERT_FALSE(media_nested_deeper_than(scene, 8).has_value());
    ASSERT_FALSE(media_nested_deeper_than(scene, 5).has_value());
    ASSERT_TRUE(media_nested_deeper_than(scene, 4).has_value());

    // A chain of twelve discs, each overlapping the next: two deep and no more.
    Scene chain = glass_scene();
    for (int i = 0; i < 12; ++i) add_disc(chain, {0.3f * static_cast<float>(i), 0.0f}, 0.2f);
    ASSERT_FALSE(media_nested_deeper_than(chain, 2).has_value());
    ASSERT_TRUE(media_nested_deeper_than(chain, 1).has_value());
}
