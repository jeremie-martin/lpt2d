// Angles and arcs, winding, and what a group's transform does to a path and to a beam.

#include "test_harness.h"
#include "contacts.h"
#include "geometry.h"
#include "outline.h"
#include "tube.h"
#include "scene.h"

#include <cmath>
#include <numbers>
#include <vector>

namespace {

Arc make_arc(Vec2 center, float radius, float angle_start, float sweep) {
    return {.id = {}, .center = center, .radius = radius,
            .angle_start = angle_start, .sweep = sweep, .material_id = {}};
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
    const Outline traced = trace_outline(quarter);
    REQUIRE_TRUE(traced.pieces.size() == 1);
    ASSERT_NEAR(traced.pieces[0].p0.x, 4.0f, 1e-6f);
    ASSERT_NEAR(traced.pieces[0].p0.y, 2.0f, 1e-6f);
    ASSERT_NEAR(traced.pieces[0].p2.x, 1.0f, 1e-6f);
    ASSERT_NEAR(traced.pieces[0].p2.y, 5.0f, 1e-6f);
    ASSERT_NEAR(arc_mid_point(quarter).x, 1.0f + 3.0f * std::sqrt(0.5f), 1e-6f);
    ASSERT_NEAR(arc_mid_point(quarter).y, 2.0f + 3.0f * std::sqrt(0.5f), 1e-6f);
}

// Its ends are where the angles say, however many turns the first is from zero.
TEST(an_arc_that_starts_many_turns_round_is_the_same_arc) {
    for (const float start : {-1.0f, 7.0f, 1e8f, -1e8f}) {
        const Outline traced = trace_outline(make_arc({0, 0}, 1.0f, start, 1.0f));
        REQUIRE_TRUE(traced.pieces.size() == 1);
        const OutlinePiece& piece = traced.pieces[0];
        const double ends[2] = {(double)start, (double)start + 1.0};
        ASSERT_NEAR(piece.p0.x, (float)std::cos(ends[0]), 1e-7f);
        ASSERT_NEAR(piece.p0.y, (float)std::sin(ends[0]), 1e-7f);
        ASSERT_NEAR(piece.p2.x, (float)std::cos(ends[1]), 1e-7f);
        ASSERT_NEAR(piece.p2.y, (float)std::sin(ends[1]), 1e-7f);
        ASSERT_NEAR(traced.length(), 1.0f, 1e-4f);
    }
}

TEST(the_box_of_an_arc_holds_its_ends_and_the_extremes_it_passes) {
    const auto expect = [](const Arc& arc, float x0, float y0, float x1, float y1) {
        const Bounds b = shape_bounds(arc);
        ASSERT_NEAR(b.min.x, x0, 1e-5f);
        ASSERT_NEAR(b.min.y, y0, 1e-5f);
        ASSERT_NEAR(b.max.x, x1, 1e-5f);
        ASSERT_NEAR(b.max.y, y1, 1e-5f);
    };
    expect(make_arc({1, 2}, 3.0f, 0.0f, TWO_PI), -2.0f, -1.0f, 4.0f, 5.0f);
    expect(make_arc({0, 0}, 1.0f, 0.0f, PI / 2.0f), 0.0f, 0.0f, 1.0f, 1.0f);
    // From straight up to straight down by the left: through (-1, 0), and no further right than its ends.
    expect(make_arc({0, 0}, 1.0f, PI / 2.0f, PI), -1.0f, -1.0f, 0.0f, 1.0f);
}

TEST(winding_is_the_sign_of_the_area) {
    const auto itself = [](Vec2 p) { return p; };
    for (const float far : {0.0f, 100000.0f}) { // where a square's corners times one another are ten thousand million squares
        const std::vector<Vec2> square{{far, far}, {far + 1, far}, {far + 1, far + 1}, {far, far + 1}};
        ASSERT_NEAR(signed_area2(square, itself), 2.0, 1e-9);
        ASSERT_NEAR(signed_area2(std::vector<Vec2>(square.rbegin(), square.rend()), itself), -2.0, 1e-9);
    }
    ASSERT_NEAR(signed_area2(std::vector<Vec2>{{0, 0}, {1, 0}, {2, 0}}, itself), 0.0, 1e-9);
}

TEST(a_group_moves_a_path_and_scales_its_corner_radii) {
    const Path path{{}, {{{0, 0}}, {{1, 0}, 0.1f}, {{1, 1}, 0.0f, true}, {{0, 1}}}, "glass", true};
    Transform2D t;
    t.translate = {2.0f, 0.0f};
    t.scale = {3.0f, 3.0f};
    const Path moved = std::get<Path>(transform_shape(path, t));
    ASSERT_NEAR(moved.vertices[1].at.x, 5.0f, 1e-6f);
    ASSERT_NEAR(moved.vertices[1].radius, 0.3f, 1e-6f);
    ASSERT_TRUE(moved.vertices[2].smooth && moved.closed);
    const Bounds box = shape_bounds(moved);
    ASSERT_NEAR(box.min.x, 2.0f, 1e-6f);
    ASSERT_NEAR(box.max.y, 3.0f, 1e-6f);
}

// A beam is the directions between its two edges. Moved by a group, it is the same set of
// directions moved: inside stays inside and outside stays outside, also when the scale is
// uneven and the angle changes, and for the half turn whose edges are opposite before and after.
TEST(a_group_moves_a_beam_as_the_directions_it_holds) {
    Transform2D t;
    t.rotate = 0.7f;
    t.scale = {2.0f, 0.5f};
    for (const float spread : {0.6f, 0.5f * TWO_PI, 4.0f, 6.0f}) {
        ProjectorLight beam;
        beam.direction = {0.6f, 0.8f};
        beam.spread = spread;
        const ProjectorLight moved = std::get<ProjectorLight>(transform_light(beam, t));
        const auto holds = [](const ProjectorLight& light, Vec2 d, float margin) {
            const float off = std::acos(std::clamp(light.direction.normalized().dot(d.normalized()), -1.0f, 1.0f));
            return off < 0.5f * light.spread - margin ? 1 : off > 0.5f * light.spread + margin ? -1 : 0;
        };
        int inside = 0, outside = 0;
        for (int i = 0; i < 720; ++i) {
            const float angle = TWO_PI * ((float)i + 0.5f) / 720.0f;
            const Vec2 d{std::cos(angle), std::sin(angle)};
            const int before = holds(beam, d, 0.02f), after = holds(moved, t.apply_direction(d), 0.02f);
            if (before == 0 || after == 0) continue; // too near an edge to call
            ASSERT_EQ(before, after);
            (before > 0 ? inside : outside)++;
        }
        ASSERT_TRUE(inside > 30 && outside > 10);
    }
}

// The box of an outline is exact: of a conic arc, the furthest it bulges and no more.
TEST(the_box_of_an_outline_holds_its_arcs_and_not_their_control_points) {
    const Arc arc = make_arc({1.0f, 2.0f}, 0.5f, 0.3f, 4.0f);
    const Bounds exact = shape_bounds(arc), traced = trace_outline(arc).bounds();
    ASSERT_NEAR(traced.min.x, exact.min.x, 1e-6f);
    ASSERT_NEAR(traced.min.y, exact.min.y, 1e-6f);
    ASSERT_NEAR(traced.max.x, exact.max.x, 1e-6f);
    ASSERT_NEAR(traced.max.y, exact.max.y, 1e-6f);
}

// A group that scales unevenly makes an ellipse of a circle, and one that mirrors turns an arc over.
TEST(a_shape_is_traced_where_its_group_puts_it) {
    Transform2D uneven;
    uneven.scale = {3.0f, 0.5f};
    uneven.rotate = 0.5f * PI;
    const Traced oval = trace_shape(Circle{{}, {1.0f, 0.0f}, 1.0f, {}}, uneven);
    REQUIRE_TRUE(std::holds_alternative<Ellipse>(oval));
    const Bounds box = traced_bounds(oval);
    ASSERT_NEAR(box.max.x - box.min.x, 1.0f, 1e-5f);
    ASSERT_NEAR(box.max.y - box.min.y, 6.0f, 1e-5f);
    ASSERT_NEAR(0.5f * (box.min.y + box.max.y), 3.0f, 1e-5f);

    Transform2D mirror;
    mirror.scale = {-2.0f, 2.0f};
    const Arc arc = make_arc({1.0f, 0.0f}, 1.0f, 0.0f, 0.5f * PI); // from (2, 0) up to (1, 1)
    const Arc turned = std::get<Arc>(transform_shape(arc, mirror));   // from (-2, 2) down to (-4, 0)
    ASSERT_NEAR(turned.center.x, -2.0f, 1e-6f);
    ASSERT_NEAR(turned.radius, 2.0f, 1e-6f);
    ASSERT_NEAR(turned.angle_start, 0.5f * PI, 1e-6f);
    const Outline traced = std::get<Outline>(trace_shape(arc, mirror));
    ASSERT_NEAR(traced.pieces.front().p0.x, -2.0f, 1e-6f);
    ASSERT_NEAR(traced.pieces.front().p0.y, 2.0f, 1e-6f);
    ASSERT_NEAR(traced.pieces.back().p2.x, -4.0f, 1e-6f);
    ASSERT_NEAR(traced.pieces.back().p2.y, 0.0f, 1e-6f);
}

// A path that goes out to a hole and back along the same cut: what is left is two loops, and the
// points along them enclose the body and not the hole, for the fill, the areas and the picking.
TEST(a_cut_gone_along_twice_is_no_part_of_an_outline) {
    for (const bool same_way : {false, true}) { // round the hole as round the outside, or the other way
    Path frame{"frame", {{{0, 0}}, {{4, 0}}, {{4, 4}}, {{0, 4}}, {{0, 0}}, {{1, 1}}, {{1, 3}}, {{3, 3}}, {{3, 1}}, {{1, 1}}}, "m", true};
    if (same_way) std::swap(frame.vertices[6].at, frame.vertices[8].at);
    frame.vertices[6].surface_id = "far"; // of the edge that sets out from there, wherever it then runs
    const Outline outline = trace_outline(frame);
    ASSERT_TRUE(outline.closed);
    REQUIRE_TRUE(outline.pieces.size() == 8);
    ASSERT_NEAR(outline.length(), 16.0f + 8.0f, 1e-5f);
    const Contours points = outline.flatten(1);
    REQUIRE_TRUE(points.size() == 2);
    ASSERT_NEAR((float)outline.area(), 16.0f - 4.0f, 1e-5f);
    ASSERT_TRUE(contours_contain(points, {0.5f, 0.4f}) && contours_contain(points, {3.5f, 2.0f}));
    ASSERT_TRUE(!contours_contain(points, {2.0f, 2.1f}));
    // The inside is on the left of every piece, and the edge with a surface of its own is where it was drawn.
    for (const OutlinePiece& p : outline.pieces) {
        const Vec2 middle = p.at(0.5f);
        ASSERT_TRUE(contours_contain(points, middle + (p.p2 - p.p0).perp() * 0.01f));
        ASSERT_EQ(p.surface_from == "far", same_way ? middle.x == 3.0f : middle.y == 3.0f);
    }
    }
}

// Two holes reached from the same corner, and one inside the other's detour: each its own contour,
// every one ending where it starts, and what they enclose the plate less the holes.
TEST(holes_that_share_a_corner_stay_holes) {
    const auto at = [](std::initializer_list<Vec2> points) {
        Path p{"plate", {}, "m", true};
        for (Vec2 v : points) p.vertices.push_back({v});
        return p;
    };
    const Path shared = at({{0, 0}, {1, 1}, {1, 2}, {2, 2}, {2, 1}, {1, 1}, {0, 0}, {4, 1}, {4, 2}, {5, 2}, {5, 1}, {4, 1},
                            {0, 0}, {10, 0}, {10, 10}, {0, 10}});
    // To one hole, round half of it, from its far corner to the next, and back the same way.
    const Path chained = at({{0, 0}, {1, 1}, {1, 2}, {2, 2}, {4, 4}, {4, 5}, {5, 5}, {5, 4}, {4, 4}, {2, 2}, {2, 1}, {1, 1},
                             {0, 0}, {10, 0}, {10, 10}, {0, 10}});
    for (const Path& plate : {shared, chained})
        for (float x : {1.0f, -1.0f}) { // and mirrored
            Transform2D placed;
            placed.scale = {x, 1.0f};
            const Outline outline = std::get<Outline>(trace_shape(plate, placed));
            REQUIRE_TRUE(outline.pieces.size() == 12);
            const auto contours = outline.contours();
            REQUIRE_TRUE(contours.size() == 3);
            for (const auto& contour : contours) {
                ASSERT_TRUE(contour.size() == 4);
                for (size_t i = 0; i < contour.size(); ++i) ASSERT_TRUE(contour[i].p2 == contour[(i + 1) % 4].p0);
            }
            const Contours points = outline.flatten(1);
            ASSERT_NEAR((float)outline.area(), 98.0f, 1e-4f);
            ASSERT_TRUE(contours_contain(points, {3.0f * x, 2.0f}) && !contours_contain(points, {1.5f * x, 1.4f}));
        }
}

// Far from the origin the area is the same.
TEST(an_area_does_not_depend_on_where_it_is) {
    const Path square{"square", {{{8000.0f, 8000.0f}}, {{8000.125f, 8000.0f}}, {{8000.125f, 8000.125f}}, {{8000.0f, 8000.125f}}}, "m", true};
    ASSERT_NEAR((float)trace_outline(square).area(), 0.015625f, 1e-7f);
}

// Of arcs of a circle and of an ellipse, wide and narrow, and of a stadium with a round hole.
TEST(the_area_of_an_outline_is_exact) {
    for (const int sides : {3, 4, 7, 100, 3000}) {
        Path round{"round", {}, "m", true};
        for (int i = 0; i < sides; ++i) {
            const double a = 2.0 * std::numbers::pi * i / sides, r = 1.0 / std::cos(std::numbers::pi / sides);
            round.vertices.push_back({{(float)(r * std::cos(a)), (float)(r * std::sin(a))}, 0.0f, true});
        }
        ASSERT_NEAR((float)(trace_outline(round).area() / std::numbers::pi), 1.0f, 1e-6f);
        const Traced stretched = trace_shape(round, {.translate = {5, 0}, .rotate = 0.3f, .scale = {3.0f, -0.5f}});
        ASSERT_NEAR((float)(traced_area(stretched) / std::numbers::pi), 1.5f, 1e-5f);
    }
}

// What goes out and back along the same edges is not there: it neither takes room nor leaves the scene without any.
TEST(a_path_that_cancels_itself_has_no_bounds) {
    Scene scene;
    const Path nothing{"nothing", {{{-50, 0}}, {{0, 0}}, {{-50, 0}}}, "m", true};
    const Path spur{"spur", {{{0, 0}}, {{1, 0}}, {{9, 0}}, {{1, 0}}, {{1, 1}}, {{0, 1}}}, "m", true};
    scene.shapes = {nothing, spur};
    const Bounds loose = compute_bounds(scene, 0.0f);
    scene.shapes.clear();
    scene.groups.push_back({"g", {}, {nothing, spur}, {}});
    const Bounds grouped = compute_bounds(scene, 0.0f);
    for (const Bounds& b : {loose, grouped}) {
        ASSERT_NEAR(b.min.x, 0.0f, 1e-6f);
        ASSERT_NEAR(b.max.x, 1.0f, 1e-6f);
        ASSERT_NEAR(b.max.y, 1.0f, 1e-6f);
    }
    scene.groups[0].shapes = {nothing}; // and alone it leaves the frame of an empty scene
    for (const Bounds& b : {compute_bounds(scene), compute_bounds(Scene{})})
        ASSERT_TRUE(b.min == Vec2(-1.0f, -1.0f) && b.max == Vec2(1.0f, 1.0f));
}

TEST(round_contacts_keep_scene_order_across_rounding_and_gaps) {
    std::vector<Traced> shapes;
    for (float x : {0.0f, 20.0f, 2e-7f, -20.0f, -2e-7f, 1e-4f})
        shapes.emplace_back(Circle{{}, {x, 0.0f}, 1.0f, {}});
    const auto contacts = find_contacts(shapes);
    ASSERT_TRUE(contacts.size() == 1 && contacts.front().size() == 3);
    const auto& group = contacts.front();
    ASSERT_TRUE(group[0].shape == 0 && group[1].shape == 2 && group[2].shape == 4);
}

// Ends of two shapes that differ by rounding are made one point; two points of one shape stay two,
// also where another shape has an end near both.
TEST(ends_are_joined_between_shapes_and_not_within_one) {
    const float hair = 3e-7f;
    std::vector<Traced> shapes{trace_outline(Path{"slit", {{{0, 0}}, {{1, 1}}, {{hair, 0}}, {{1, -1}}}, "m", false}),
                               trace_outline(Segment{"wall", {2.0f * hair, 0.0f}, {-1.0f, 0.0f}, "m"})};
    ASSERT_TRUE(find_contacts(shapes).empty());
    const Outline &a = std::get<Outline>(shapes[0]), &b = std::get<Outline>(shapes[1]);
    ASSERT_TRUE(!(a.pieces[0].p0 == a.pieces[1].p2));
    ASSERT_TRUE(a.pieces[1].p2 == a.pieces[2].p0);
    ASSERT_TRUE(b.pieces[0].p0 == a.pieces[0].p0 || b.pieces[0].p0 == a.pieces[1].p2);
}

TEST(all_copies_of_one_corner_join_without_closing_a_nearby_slit) {
    const Vec2 p{3e-7f, 0}, q{6e-7f, 0};
    // Both paths store their shared corner twice. Only one distinct
    // point of the second path may join the first path's corner.
    std::vector<Traced> shapes{
        trace_outline(Path{"left", {{{-1, 1}}, {{0, 0}}, {{-1, -1}}}, "m", false}),
        trace_outline(Path{"right", {{{1, 1}}, {p}, {{1, -1}}, {q}, {{1, 0}}}, "m", false}),
    };
    ASSERT_TRUE(find_contacts(shapes).empty());
    const auto& pieces = std::get<Outline>(shapes[1]).pieces;
    REQUIRE_TRUE(pieces.size() == 4);
    ASSERT_TRUE(pieces[0].p2 == Vec2() && pieces[1].p0 == Vec2());
    ASSERT_TRUE(pieces[2].p2 == q && pieces[3].p0 == q);
}

TEST(a_shorter_edge_can_share_a_stretch_just_outside_the_longer_edges_box) {
    // At this scale 3e-6 is within the rounding of the longer edge.
    std::vector<Traced> shapes{
        trace_outline(Segment{"long", {0, 0}, {4, 0}, "m"}),
        trace_outline(Segment{"short", {3, 3e-6f}, {1, 3e-6f}, "m"}),
    };
    const auto contacts = find_contacts(shapes);
    REQUIRE_TRUE(contacts.size() == 1 && contacts.front().size() == 2);
    const auto& shared = contacts.front();
    ASSERT_TRUE(shared[0].shape == 0 && shared[0].piece == 1 && !shared[0].reversed);
    ASSERT_TRUE(shared[1].shape == 1 && shared[1].piece == 0 && shared[1].reversed);
}

TEST(a_tube_follows_its_line_or_says_why_not) {
    const Circle line{"ring", {1.0f, 2.0f}, 0.5f, "glass"};
    const std::optional<Path> ring = tube(line, 0.2f);
    REQUIRE_TRUE(ring.has_value());
    ASSERT_TRUE(ring->id == "ring" && ring->material_id == "glass");
    for (const OutlinePiece& piece : trace_outline(*ring).pieces)
        for (float u : {0.0f, 0.3f, 0.5f, 1.0f})
            ASSERT_NEAR(std::abs((piece.at(u) - line.center).length() - 0.5f), 0.1f, 1e-6f);
    ASSERT_NEAR(shape_perimeter(*ring), TWO_PI * (0.6f + 0.4f), 1e-3f);
    std::string error;
    ASSERT_TRUE(!tube(line, 1.0f, {}, &error).has_value());
    ASSERT_TRUE(error.find("bends on a radius of 0.5") != std::string::npos);
}

TEST(a_projectors_aperture_depends_on_direction_not_magnitude) {
    ProjectorLight beam;
    beam.source_radius = 0.5f;
    for (float length : {1e-4f, 1.0f, 1e20f}) {
        beam.direction = {0, length};
        ASSERT_EQ(light_bounds(beam), (Bounds{{-0.5f, 0}, {0.5f, 0}}));
    }
}

TEST(auto_fit_centres_a_lone_point_light_in_a_nonempty_view) {
    Scene scene;
    scene.lights.push_back(PointLight{"lamp", {3, -7}});
    const auto bounds = compute_bounds(scene);
    ASSERT_TRUE(bounds.max.x > bounds.min.x && bounds.max.y > bounds.min.y);
    ASSERT_EQ((bounds.max + bounds.min) * 0.5f, (Vec2{3, -7}));
}

// Whatever a transform does to an ellipse it does to each of its points, large or small, and thin or round.
TEST(an_ellipse_under_a_transform_is_the_ellipse_through_its_points) {
    const auto expect = [](const Ellipse& e, const Transform2D& t) {
        const auto after = std::get<Ellipse>(transform_shape(e, t));
        const double c = std::cos((double)after.rotation), s = std::sin((double)after.rotation);
        for (int i = 0; i < 16; ++i) {
            const double u = i * std::numbers::pi / 8.0, ec = std::cos((double)e.rotation), es = std::sin((double)e.rotation);
            const double x = e.semi_a * std::cos(u), y = e.semi_b * std::sin(u);
            // About the centre, so that the place takes nothing from the size.
            const double px = t.scale.x * (ec * x - es * y), py = t.scale.y * (es * x + ec * y);
            const double tc = std::cos((double)t.rotate), ts = std::sin((double)t.rotate);
            const double qx = tc * px - ts * py, qy = ts * px + tc * py;
            const double along = (c * qx + s * qy) / after.semi_a, across = (c * qy - s * qx) / after.semi_b;
            ASSERT_NEAR((float)std::hypot(along, across), 1.0f, 1e-3f);
        }
    };
    const Ellipse small{"e", {0.5f, 0.0f}, 0.004f, 0.002f, 0.3f, "m"};
    const auto moved = std::get<Ellipse>(transform_shape(small, {.translate = {1, 0}}));
    ASSERT_EQ(moved.semi_a, small.semi_a);
    ASSERT_EQ(moved.semi_b, small.semi_b);
    ASSERT_NEAR(moved.rotation, small.rotation, 1e-6f);
    expect(small, {.translate = {1, 0}, .rotate = 0.7f});
    expect(small, {.translate = {1, 0}, .rotate = 0.7f, .scale = {-2, 2}});
    expect(small, {.rotate = -0.4f, .scale = {3, 0.5f}});
    expect({"e", {}, 1.0f, 1.0f, 0.0f, "m"}, {.rotate = 0.2f, .scale = {1, 1e-3f}});
    expect({"e", {}, 1.0f, 0.5f, 0.0f, "m"}, {.scale = {1, 2}}); // it is a circle
}
