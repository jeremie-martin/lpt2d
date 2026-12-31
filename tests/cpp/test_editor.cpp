// The editor's logic without a window: the document and its history, picking
// and bounds against traced outlines, handles and gestures through group
// transforms, and edits that have to keep a scene valid.

#include "test_harness.h"

#include "document.h"
#include "export.h"
#include "looks.h"
#include "manipulate.h"
#include "objects.h"
#include "outline.h"
#include "picture.h"
#include "scene_ops.h"
#include "scenes.h"
#include "serialize.h"
#include "tube.h"
#include "versions.h"
#include "view.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <variant>

namespace {

Path regular_polygon(int sides, float radius) {
    Path p;
    p.material_id = "glass";
    p.closed = true;
    for (int i = 0; i < sides; ++i) {
        const float a = TWO_PI * (float)i / (float)sides;
        p.vertices.push_back({{radius * std::cos(a), radius * std::sin(a)}});
    }
    return p;
}

Scene scene_with(Shape shape, ObjectRef* ref = nullptr) {
    Scene scene;
    scene.materials["glass"] = mat_glass(1.5f);
    const ObjectRef added = add_shape(scene, std::move(shape));
    if (ref) *ref = added;
    return scene;
}

std::string temp_json(const char* name) {
    return (std::filesystem::temp_directory_path() / name).string();
}

Circle circle_at(Vec2 center, float radius) { return Circle{{}, center, radius, "glass"}; }

} // namespace

// ─── Document ───────────────────────────────────────────────────────────

TEST(document_a_drag_is_one_undo_step_and_covers_the_look) {
    Document doc;
    const float exposure = doc.shot.look.exposure;

    // A slider held down for a second: the shot changes every frame.
    double t = 0.0;
    for (int i = 1; i <= 10; ++i) {
        doc.shot.look.exposure = exposure + 0.1f * (float)i;
        doc.settle(t += 0.1, true);
    }
    doc.settle(t += 0.1, false); // released, but only just
    doc.settle(t += 1.0, false);

    doc.shot.trace.rays = 123;   // a second change, settled
    doc.settle(t += 0.1, false);
    doc.settle(t += 1.0, false);

    REQUIRE_TRUE(doc.undo());
    ASSERT_EQ(doc.shot.trace.rays, TraceDefaults{}.rays);
    ASSERT_NEAR(doc.shot.look.exposure, exposure + 1.0f, 1e-6f);
    REQUIRE_TRUE(doc.undo());
    ASSERT_NEAR(doc.shot.look.exposure, exposure, 1e-6f);
    ASSERT_FALSE(doc.undo());
    REQUIRE_TRUE(doc.redo());
    REQUIRE_TRUE(doc.redo());
    ASSERT_EQ(doc.shot.trace.rays, (int64_t)123);
    ASSERT_FALSE(doc.redo());
}

TEST(document_undo_takes_back_a_change_that_has_not_settled_yet) {
    Document doc;
    doc.shot.canvas.width = 640;
    doc.settle(0.0, false); // seen, but too recent to be a step
    REQUIRE_TRUE(doc.undo());
    ASSERT_EQ(doc.shot.canvas.width, Canvas{}.width);
    REQUIRE_TRUE(doc.redo());
    ASSERT_EQ(doc.shot.canvas.width, 640);
}

TEST(document_a_new_change_drops_what_could_be_redone) {
    Document doc;
    doc.shot.trace.depth = 5;
    doc.commit();
    doc.undo();
    doc.shot.trace.depth = 7;
    doc.commit();
    ASSERT_FALSE(doc.can_redo());
    doc.undo();
    ASSERT_EQ(doc.shot.trace.depth, TraceDefaults{}.depth);
}

TEST(document_modified_means_different_from_the_file) {
    Document doc;
    ASSERT_FALSE(doc.modified());
    doc.shot.look.color = 1.5f;
    doc.commit();
    ASSERT_TRUE(doc.modified());
    doc.undo();
    ASSERT_FALSE(doc.modified());

    doc.shot.name = "saved";
    const std::string path = temp_json("lpt2d_test_document_modified.json");
    REQUIRE_TRUE(doc.save(path));
    ASSERT_FALSE(doc.modified());
    ASSERT_EQ(doc.path, path);
    std::filesystem::remove(path);
}

TEST(document_refuses_to_save_an_invalid_scene) {
    Document doc;
    Path p = regular_polygon(4, 1.0f);
    p.material_id = "no_such_material";
    add_shape(doc.shot.scene, p);
    const std::string path = temp_json("lpt2d_test_document_invalid.json");
    std::filesystem::remove(path);
    std::string error;
    ASSERT_FALSE(doc.save(path, &error));
    ASSERT_FALSE(error.empty());
    ASSERT_FALSE(std::filesystem::exists(path));
    ASSERT_TRUE(doc.modified());
}

TEST(document_only_replaces_a_file_after_confirmation) {
    namespace fs = std::filesystem;
    const fs::path dir = temp_json("lpt2d_test_replace");
    REQUIRE_TRUE(fs::create_directory(dir));
    const fs::path file = dir / "mine.json";
    Document doc;
    REQUIRE_TRUE(doc.save(file));
    const Shot original = doc.shot;
    doc.shot.name = "edited";
    std::string error;
    ASSERT_FALSE(doc.save(file, &error));
    ASSERT_FALSE(error.empty());
    ASSERT_FALSE(doc.save(dir / "missing" / "other.json", &error));
    ASSERT_TRUE(doc.modified());
    ASSERT_EQ(doc.path, file);
    ASSERT_EQ(try_load_shot_json(file), original);
    REQUIRE_TRUE(doc.save(file, &error, SaveMode::Replace));
    ASSERT_EQ(try_load_shot_json(file), doc.shot);
    ASSERT_FALSE(doc.modified());
    REQUIRE_TRUE(doc.undo());
    ASSERT_EQ(doc.shot, original);
    ASSERT_TRUE(doc.modified());
    fs::remove_all(dir);
}

TEST(document_recognises_a_link_to_a_built_in_shot) {
    namespace fs = std::filesystem;
    REQUIRE_TRUE(!get_builtin_scenes().empty());
    const auto& builtin = get_builtin_scenes().front();
    const fs::path link = temp_json("lpt2d_test_builtin_alias.json");
    fs::create_symlink(builtin.path, link);
    Document doc(load_builtin_scene(builtin), link);
    ASSERT_TRUE(built_in_shot(builtin.path));
    ASSERT_TRUE(built_in_shot(link));
    ASSERT_FALSE(built_in_shot(doc.suggested_path()));
    ASSERT_EQ(fs::path(doc.suggested_path()).filename(), link.filename());
    fs::remove(link);
}

TEST(staging_does_not_publish_over_a_concurrent_writer) {
    namespace fs = std::filesystem;
    const fs::path dir = temp_json("lpt2d_concurrent_replace");
    REQUIRE_TRUE(fs::create_directory(dir));
    const auto target = dir / "picture.png";
    for (bool existing : {false, true}) {
        if (existing) std::ofstream(target) << "old";
        std::string error;
        const bool saved = write_file(target, [&](std::ostream& out) {
            out << "staged";
            std::ofstream(dir / "other") << "other";
            fs::rename(dir / "other", target);
        }, &error, SaveMode::Replace);
        ASSERT_FALSE(saved);
        ASSERT_FALSE(error.empty());
        std::string contents;
        std::getline(std::ifstream(target), contents);
        ASSERT_EQ(contents, "other");
    }
    fs::remove_all(dir);
}

TEST(a_png_is_refused_from_the_size_its_encoder_cannot_count) {
    const auto fits = [](int w, int h) { return png_fits(w, h, (size_t)3 * (size_t)w * (size_t)h); };
    ASSERT_TRUE(fits(5'592'405, 1));
    ASSERT_FALSE(fits(5'592'406, 1));
    ASSERT_TRUE(fits(1, 268'435'455));
    ASSERT_FALSE(fits(1, 268'435'456));
    ASSERT_TRUE(png_fits(2, 3, 18));
    ASSERT_FALSE(png_fits(2, 3, 17));
    ASSERT_FALSE(png_fits(-1, -1, 3));
}

TEST(only_the_file_whose_replacement_was_agreed_to_is_replaced) {
    namespace fs = std::filesystem;
    const fs::path dir = temp_json("lpt2d_agreed_replace");
    REQUIRE_TRUE(fs::create_directory(dir));
    const auto target = dir / "picture.png";
    const auto contents = [&] {
        std::string line;
        std::getline(std::ifstream(target), line);
        return line;
    };
    const auto save = [&](const Saving& how) {
        std::string error;
        return write_file(target, [](std::ostream& out) { out << "mine"; }, &error, how);
    };
    std::ofstream(target) << "seen";
    const auto agreed = file_stamp(target);
    std::ofstream(dir / "other") << "theirs"; // comes between the answer and the first byte written
    fs::rename(dir / "other", target);
    ASSERT_FALSE(save({SaveMode::Replace, agreed}));
    ASSERT_EQ(contents(), "theirs");
    ASSERT_TRUE(save({SaveMode::Replace, file_stamp(target)}));
    ASSERT_EQ(contents(), "mine");
    fs::remove(target);
    ASSERT_FALSE(save({SaveMode::Replace, agreed})); // nor is one put where it was
    fs::remove_all(dir);
}

TEST(document_versions_branch_after_the_last_sibling_and_keep_history) {
    namespace fs = std::filesystem;
    const fs::path dir = temp_json("lpt2d_test_versions");
    REQUIRE_TRUE(fs::create_directory(dir));
    const fs::path base = dir / "two_blocks.json";
    Document doc;
    doc.shot.name = "Two blocks";
    REQUIRE_TRUE(doc.save(base));
    const Shot original = doc.shot;
    doc.shot.look.exposure = 2.0f;
    REQUIRE_TRUE(doc.save_version());
    ASSERT_EQ(doc.path, dir / "two_blocks_v001.json");
    const Shot first = doc.shot;
    ASSERT_FALSE(doc.modified());
    doc.shot.look.exposure = 3.0f;
    REQUIRE_TRUE(doc.undo());
    ASSERT_FALSE(doc.modified());
    REQUIRE_TRUE(doc.undo());
    ASSERT_EQ(doc.shot, original);
    ASSERT_TRUE(doc.modified());

    // Gaps stay gaps. Neither unrelated file names nor much larger numbers on other shots count.
    fs::copy_file(base, dir / "two_blocks_v009.json");
    std::ofstream(dir / "two_blocks_v100_notes.json") << "notes";
    std::ofstream(dir / "two_blocks_v012.png") << "picture";
    std::ofstream(dir / "two_blocks2_v999.json") << "another shot";
    doc.shot.look.exposure = -1.0f;
    REQUIRE_TRUE(doc.save_version());
    ASSERT_EQ(doc.path, dir / "two_blocks_v010.json");
    const Shot latest = doc.shot;
    ASSERT_EQ(try_load_shot_json(doc.path), latest);
    ASSERT_EQ(try_load_shot_json(base), original);
    ASSERT_EQ(try_load_shot_json(dir / "two_blocks_v001.json"), first);
    ASSERT_EQ(try_load_shot_json(dir / "two_blocks_v009.json"), original);

    doc.shot.scene.shapes.push_back(circle_at({}, 0.4f)); // missing material
    std::string error;
    ASSERT_FALSE(doc.save_version(&error));
    ASSERT_FALSE(doc.save(doc.path, &error, SaveMode::Replace));
    ASSERT_TRUE(doc.modified());
    ASSERT_EQ(doc.path, dir / "two_blocks_v010.json");
    ASSERT_FALSE(fs::exists(dir / "two_blocks_v011.json"));
    ASSERT_EQ(try_load_shot_json(doc.path), latest);
    fs::remove_all(dir);
}

TEST(versions_find_the_base_and_only_numeric_siblings_in_save_order) {
    namespace fs = std::filesystem;
    const fs::path dir = temp_json("lpt2d_strip");
    REQUIRE_TRUE(fs::create_directory(dir));
    const fs::path base = dir / "mine_violet.json", current = dir / "mine_violet_v010.json";
    Document doc;
    REQUIRE_TRUE(doc.save(current));
    ASSERT_EQ(shot_versions(current), std::vector<fs::path>{current});
    const std::vector<fs::path> expected{base, dir / "mine_violet_v000.json", dir / "mine_violet_v2.json", current,
                                         dir / "mine_violet_v1000.json"};
    for (const auto& path : expected)
        if (path != current) fs::copy_file(current, path);
    for (const auto* name : {"mine_violet_v3.png", "mine_violet_v3a.json", "mine_violet2_v009.json", "mine_violet_v.json"})
        fs::copy_file(current, dir / name);
    fs::create_directory(dir / "mine_violet_v003.json");
    fs::create_symlink(dir / "missing", dir / "mine_violet_v004.json");
    ASSERT_EQ(shot_versions(current), expected);
    ASSERT_EQ(shot_versions(base), expected);
    REQUIRE_TRUE(doc.save_version());
    ASSERT_EQ(doc.path, dir / "mine_violet_v1001.json");
    ASSERT_EQ(shot_versions(base).back(), doc.path);
    fs::remove_all(dir);
}

TEST(renaming_a_version_keeps_history_and_never_replaces_a_sibling) {
    namespace fs = std::filesystem;
    const fs::path dir = temp_json("lpt2d_strip_rename");
    REQUIRE_TRUE(fs::create_directory(dir));
    Document doc;
    const auto base = dir / "blue.json", first = dir / "blue_v001.json", next = dir / "blue_v002.json";
    REQUIRE_TRUE(doc.save(base));
    const Shot original = doc.shot;
    doc.shot.name = "first";
    REQUIRE_TRUE(doc.save_version());
    const Shot saved = doc.shot;
    doc.shot.name = "unsaved";
    std::string error;
    ASSERT_FALSE(rename_version(doc, first, "blue", error));
    ASSERT_FALSE(rename_version(doc, first, "../escape", error));
    ASSERT_FALSE(trash_version(doc, first, error));
    fs::create_hard_link(first, next);
    ASSERT_FALSE(can_trash_version(doc, next));
    fs::remove(next);
    fs::create_symlink(dir / "missing", next);
    ASSERT_FALSE(rename_version(doc, first, next.filename(), error));
    ASSERT_TRUE(fs::is_symlink(next));
    fs::remove(next);
    ASSERT_EQ(doc.path, first);
    ASSERT_EQ(try_load_shot_json(base), original);
    REQUIRE_TRUE(rename_version(doc, first, "blue_v002", error));
    ASSERT_EQ(doc.path, next);
    ASSERT_FALSE(fs::exists(first));
    ASSERT_EQ(try_load_shot_json(next), saved);
    ASSERT_EQ(doc.shot.name, "unsaved");
    ASSERT_TRUE(doc.modified());
    REQUIRE_TRUE(doc.undo());
    ASSERT_FALSE(doc.modified());
    REQUIRE_TRUE(doc.undo());
    ASSERT_EQ(doc.shot, original);
    ASSERT_EQ(doc.last_saved(), saved);
    fs::remove_all(dir);
}

TEST(comparison_zoom_keeps_the_point_under_either_pointer_aligned) {
    CompareView view;
    const Vec2 size{1200, 800};
    view.paired = true;
    const auto point = [&](bool right) {
        const Bounds box = view.picture(size, size * 0.9f, 1.5f, right);
        return box.min + (box.max - box.min) * 0.25f;
    };
    const Vec2 left = point(false), right = point(true);
    view.zoom_about(right, size, 2);
    ASSERT_EQ(point(true), right);
    ASSERT_EQ(point(false), left);
    view.pan = view.pan + Vec2{17, 34};
    ASSERT_NEAR(point(true).x - point(false).x, 600, 0.001f);
    ASSERT_NEAR(point(true).y, left.y + 34, 0.001f);
    const Vec2 before = point(false) - view.pane_size(size) * 0.5f;
    view.side_by_side(false, size * 0.9f, 1.5f);
    const Vec2 after = point(false) - view.pane_size(size) * 0.5f;
    ASSERT_NEAR(after.x, 2 * before.x, 0.001f);
    ASSERT_NEAR(after.y, 2 * before.y, 0.001f);
    view.split = 0.25f;
    ASSERT_EQ(point(true), point(false));
}

TEST(document_concurrent_versions_never_replace_another_file) {
    namespace fs = std::filesystem;
    const fs::path dir = temp_json("lpt2d_test_concurrent");
    REQUIRE_TRUE(fs::create_directory(dir));
    Document a({}, dir / "block_v999.json");
    Document b = a;
    a.shot.name = "left";
    b.shot.name = "right";
    auto other = std::async(std::launch::async, [&] { return a.save_version(); });
    REQUIRE_TRUE(b.save_version());
    REQUIRE_TRUE(other.get());
    ASSERT_TRUE(a.path != b.path);
    ASSERT_TRUE(fs::exists(dir / "block_v1000.json"));
    ASSERT_TRUE(fs::exists(dir / "block_v1001.json"));
    ASSERT_EQ(try_load_shot_json(a.path), a.shot);
    ASSERT_EQ(try_load_shot_json(b.path), b.shot);
    fs::remove_all(dir);
}

// Every authored field of every committed scene comes back from a save as it went in,
// and saving changes nothing in the document.
TEST(document_saves_built_in_shots_unchanged) {
    const std::string path = temp_json("lpt2d_test_document_roundtrip.json");
    for (const BuiltinScene& entry : get_builtin_scenes()) {
        Document doc(load_builtin_scene(entry));
        const Shot before = doc.shot;
        REQUIRE_TRUE(doc.save(path, nullptr, SaveMode::Replace));
        ASSERT_TRUE(doc.shot == before);
        std::string error;
        const auto reloaded = try_load_shot_json(path, &error);
        REQUIRE_TRUE(reloaded.has_value());
        ASSERT_TRUE(*reloaded == before);
    }
    std::filesystem::remove(path);
}

TEST(document_saves_every_kind_of_field) {
    Shot shot;
    shot.name = "everything";
    shot.canvas = {640, 360};
    shot.camera.center = Vec2{0.25f, -0.5f};
    shot.camera.width = 3.0f;
    shot.look = {1.5f, 0.125f, 0.75f, 5.0f, 2.0f, 0.5f, 0.625f, {0.0f, 0.25f, 0.0f}, 0.875f};
    shot.trace = {5'000'000, 123'456, 9, 0.5f, SeedMode::Decorrelated};
    Scene& scene = shot.scene;
    scene.materials["glass"] = mat_glass(1.63f, 0.02f, 0.2f);
    scene.materials["lamp"] = mat_emissive(2.0f);
    Path poly = regular_polygon(5, 0.4f);
    poly.vertices[1].radius = 0.05f;
    poly.vertices[2].smooth = true;
    poly.vertices[3].radius = 0.02f;
    add_shape(scene, poly);
    add_shape(scene, Arc{{}, {1, 0}, 0.3f, 0.5f, 2.0f, "lamp"});
    add_shape(scene, Path{{}, {{{0, 0}}, {{1, 1}, 0.0f, true}, {{2, 0}, 0.1f}, {{3, -1}, 0.0f, true}, {{4, 0}}}, "lamp", false});
    ProjectorLight projector;
    projector.direction = Vec2{0.6f, 0.8f};
    projector.source = ProjectorSource::Ball;
    projector.softness = 0.4f;
    projector.spectrum = light_spectrum_range(450.0f, 650.0f);
    add_light(scene, projector);
    const Selection all{{{ObjectRef::Shape, "path_0", {}}, {ObjectRef::Light, "projector_light_0", {}}}};
    REQUIRE_TRUE(exists(scene, all.items[0]) && exists(scene, all.items[1]));
    const auto group = group_objects(scene, all);
    REQUIRE_TRUE(group.has_value());
    group_at(scene, *group)->transform.rotate = 0.7f;
    group_at(scene, *group)->transform.scale = {1.5f, 1.5f};

    Document doc(shot);
    const std::string path = temp_json("lpt2d_test_document_fields.json");
    REQUIRE_TRUE(doc.save(path));
    const auto reloaded = try_load_shot_json(path);
    std::filesystem::remove(path);
    REQUIRE_TRUE(reloaded.has_value());
    ASSERT_TRUE(*reloaded == doc.shot);
}

// ─── Picking and bounds follow the traced outline ───────────────────────

TEST(pick_follows_a_rounded_corner_not_the_authored_vertex) {
    const Path square{{}, {{{-1, -1}, 0.5f}, {{1, -1}, 0.5f}, {{1, 1}, 0.5f}, {{-1, 1}, 0.5f}}, "glass", true};
    ObjectRef ref;
    const Scene scene = scene_with(square, &ref);

    // The arc of the corner at (1, 1) is centred on (0.5, 0.5) and passes through this point.
    const Vec2 on_arc = Vec2{0.5f, 0.5f} + Vec2{1, 1}.normalized() * 0.5f;
    ASSERT_TRUE(pick(scene, on_arc + Vec2{0.01f, 0.01f}, 0.02f) == ref);
    // The authored vertex is 0.2 beyond the arc and outside the shape: nothing is there.
    ASSERT_FALSE((bool)pick(scene, {1.0f, 1.0f}, 0.02f));
    ASSERT_NEAR(distance(shape_curve(trace_shape(scene.shapes[0])), {1.0f, 1.0f}), std::sqrt(0.5f) - 0.5f, 1e-3f);
}

TEST(a_smooth_regular_polygon_is_picked_and_bounded_as_its_inscribed_circle) {
    Path hexagon = regular_polygon(6, 1.0f);
    for (PathVertex& v : hexagon.vertices) v.smooth = true;
    ObjectRef ref;
    const Scene scene = scene_with(hexagon, &ref);
    const float inscribed = std::cos(PI / 6.0f);

    const auto box = object_bounds(scene, ref);
    REQUIRE_TRUE(box.has_value());
    ASSERT_NEAR(box->max.x, inscribed, 2e-3f);
    ASSERT_NEAR(box->min.y, -inscribed, 2e-3f);
    // Just outside the circle, at a vertex's angle: inside the authored hexagon, outside the traced shape.
    ASSERT_FALSE((bool)pick(scene, {inscribed + 0.05f, 0.0f}, 0.02f));
    ASSERT_TRUE(pick(scene, {0.0f, inscribed}, 0.02f) == ref);
}

TEST(curves_of_arcs_and_paths_lie_on_the_shape) {
    const Arc arc{{}, {0.5f, -0.25f}, 2.0f, 0.3f, 4.0f, "glass"};
    const Curve traced = shape_curve(trace_shape(arc));
    for (Vec2 p : traced.contours[0]) ASSERT_NEAR((p - arc.center).length(), arc.radius, 1e-4f);
    const Path curve{{}, {{{0, 0}}, {{1, 2}, 0.0f, true}, {{2, 0}}}, "glass", false};
    // The curve past a smooth vertex is the conic of weight w, the sine of half the angle there:
    // its top is w / (1 + w) of the way to the vertex, which is itself off the curve.
    const float w = std::sin(0.5f * std::acos(0.6f));
    const auto box = bounds(shape_curve(trace_shape(curve)));
    REQUIRE_TRUE(box.has_value());
    ASSERT_NEAR(box->max.y, 2.0f * w / (1.0f + w), 1e-3f);
    ASSERT_TRUE(distance(shape_curve(trace_shape(curve)), curve.vertices[1].at) > 0.7f);
}

TEST(pick_prefers_the_nearest_outline_then_the_smallest_enclosing_shape) {
    Scene scene;
    scene.materials["glass"] = mat_glass(1.5f);
    const ObjectRef outer = add_shape(scene, circle_at({0, 0}, 2.0f));
    const ObjectRef inner = add_shape(scene, circle_at({0.5f, 0}, 0.5f));
    PointLight lamp;
    lamp.position = {-1.0f, 0.0f};
    const ObjectRef light = add_light(scene, lamp);

    ASSERT_TRUE(pick(scene, {-1.01f, 0.0f}, 0.05f) == light);  // a light inside glass can be picked
    ASSERT_TRUE(pick(scene, {0.5f, 0.1f}, 0.05f) == inner);    // inside both: the smaller
    ASSERT_TRUE(pick(scene, {-0.5f, 1.0f}, 0.05f) == outer);   // inside the big one only
    ASSERT_TRUE(pick(scene, {1.02f, 0.0f}, 0.05f) == inner);   // on the small one's outline
    ASSERT_FALSE((bool)pick(scene, {3.0f, 3.0f}, 0.05f));
}

TEST(pick_respects_groups) {
    Scene scene;
    scene.materials["glass"] = mat_glass(1.5f);
    add_shape(scene, circle_at({0, 0}, 0.5f));
    add_shape(scene, circle_at({2, 0}, 0.5f));
    const Selection both{{{ObjectRef::Shape, "circle_0", {}}, {ObjectRef::Shape, "circle_1", {}}}};
    const ObjectRef group = *group_objects(scene, both);
    const ObjectRef loose = add_shape(scene, circle_at({5, 0}, 0.5f));

    ASSERT_TRUE(pick(scene, {0.5f, 0.0f}, 0.05f) == group);
    const ObjectRef member = pick(scene, {0.5f, 0.0f}, 0.05f, group.id);
    ASSERT_EQ(member.id, std::string("circle_0"));
    ASSERT_EQ(member.group, group.id);
    ASSERT_FALSE((bool)pick(scene, {5.5f, 0.0f}, 0.05f, group.id)); // not a member
    ASSERT_TRUE(pick(scene, {5.5f, 0.0f}, 0.05f) == loose);

    // A rectangle across the gap between the circles touches neither outline; one over an edge does.
    ASSERT_TRUE(pick_in(scene, {{0.8f, -0.1f}, {1.2f, 0.1f}}).empty());
    const auto found = pick_in(scene, {{0.4f, -0.1f}, {0.6f, 0.1f}});
    REQUIRE_TRUE(found.size() == 1);
    ASSERT_TRUE(found[0] == group);
}

// The cut by which a ring goes round its hole is no line of it: nothing is picked or erased there.
TEST(a_ring_is_not_picked_by_its_cut) {
    ObjectRef ref;
    const Scene scene = scene_with(*tube(circle_at({0, 0}, 0.5f), 0.4f), &ref);
    int crossed = 0;
    for (int i = 0; i < 360; ++i) { // strokes within the ring, all round
        const float a = TWO_PI * (float)i / 360.0f, b = TWO_PI * (float)(i + 1) / 360.0f;
        crossed += !pick_along(scene, Vec2{std::cos(a), std::sin(a)} * 0.5f, Vec2{std::cos(b), std::sin(b)} * 0.5f, 0.01f, "").empty();
        ASSERT_TRUE(pick(scene, Vec2{std::cos(a), std::sin(a)} * 0.5f, 0.01f, "") == ref); // but it is all round inside
    }
    ASSERT_EQ(crossed, 0);
    ASSERT_TRUE(!pick(scene, {0.0f, 0.0f}, 0.01f, ""));
    ASSERT_TRUE(pick_along(scene, {0.0f, 0.0f}, {1.0f, 0.1f}, 0.01f, "").size() == 1);
}

// ─── Handles and gestures through a group's transform ───────────────────

namespace {

struct Grouped {
    Scene scene;
    ObjectRef group, member;
};

// A square and a lamp in a group that is moved, turned and enlarged.
Grouped grouped_square() {
    Grouped g;
    g.scene.materials["glass"] = mat_glass(1.5f);
    add_shape(g.scene, Path{{}, {{{-1, -1}}, {{1, -1}}, {{1, 1}}, {{-1, 1}}}, "glass", true});
    add_light(g.scene, PointLight{});
    g.group = *group_objects(g.scene, {{{ObjectRef::Shape, "path_0", {}}, {ObjectRef::Light, "point_light_0", {}}}});
    Group* group = group_at(g.scene, g.group);
    group->transform = {{3.0f, -2.0f}, 0.6f, {2.0f, 2.0f}};
    g.member = {ObjectRef::Shape, "path_0", g.group.id};
    return g;
}

Vec2 world_vertex(const Grouped& g, int i) {
    const Group* group = group_at(g.scene, g.group);
    return group->transform.apply(std::get<Path>(group->shapes[0]).vertices[i].at);
}

} // namespace

TEST(handles_of_a_group_member_are_where_it_is_drawn) {
    Grouped g = grouped_square();
    const std::vector<Handle> handles = handles_of(g.scene, {{g.member}}, 0.1f);
    REQUIRE_TRUE(handles.size() == 4);
    for (int i = 0; i < 4; ++i) {
        ASSERT_NEAR(handles[i].position.x, world_vertex(g, i).x, 1e-5f);
        ASSERT_NEAR(handles[i].position.y, world_vertex(g, i).y, 1e-5f);
    }
    ASSERT_EQ(pick_handle(handles, world_vertex(g, 2) + Vec2{0.01f, 0.0f}, 0.05f), 2);

    const Vec2 target{7.0f, 1.5f};
    drag_handle(g.scene, handles[2], target);
    ASSERT_NEAR(world_vertex(g, 2).x, target.x, 1e-4f);
    ASSERT_NEAR(world_vertex(g, 2).y, target.y, 1e-4f);
}

TEST(moving_a_group_member_moves_it_by_that_much_in_the_world) {
    Grouped g = grouped_square();
    const Selection selection{{g.member}};
    const Bounds before = *object_bounds(g.scene, g.member);

    Gesture gesture;
    gesture.kind = Gesture::Move;
    gesture.before = g.scene;
    gesture.start = {0, 0};
    const Vec2 pointer{0.75f, -0.5f};
    apply_gesture(g.scene, gesture, selection, gesture_value(gesture, pointer, false));

    const Bounds after = *object_bounds(g.scene, g.member);
    ASSERT_NEAR(after.min.x - before.min.x, pointer.x, 1e-4f);
    ASSERT_NEAR(after.max.y - before.max.y, pointer.y, 1e-4f);
    // Putting the scene back abandons the gesture.
    g.scene = gesture.before;
    ASSERT_NEAR(object_bounds(g.scene, g.member)->min.x, before.min.x, 1e-6f);
}

TEST(rotating_and_scaling_keep_a_circle_a_circle_about_the_pivot) {
    ObjectRef ref;
    Scene scene = scene_with(circle_at({1, 0}, 0.25f), &ref);
    Gesture gesture;
    gesture.before = scene;
    gesture.pivot = {0, 0};
    gesture.start = {1, 0};

    gesture.kind = Gesture::Rotate;
    apply_gesture(scene, gesture, {{ref}}, gesture_value(gesture, {0, 2}, false)); // a quarter turn
    ASSERT_NEAR(std::get<Circle>(scene.shapes[0]).center.x, 0.0f, 1e-5f);
    ASSERT_NEAR(std::get<Circle>(scene.shapes[0]).center.y, 1.0f, 1e-5f);

    gesture.kind = Gesture::Scale;
    gesture.typed = "3";
    apply_gesture(scene, gesture, {{ref}}, gesture_value(gesture, {5, 5}, false)); // the typed factor wins
    ASSERT_NEAR(std::get<Circle>(scene.shapes[0]).center.x, 3.0f, 1e-5f);
    ASSERT_NEAR(std::get<Circle>(scene.shapes[0]).radius, 0.75f, 1e-5f);
}

TEST(arc_end_handles_move_one_end_and_leave_the_other) {
    ObjectRef ref;
    Scene scene = scene_with(Arc{{}, {0, 0}, 1.0f, 0.5f, 1.0f, "glass"}, &ref);
    const std::vector<Handle> handles = handles_of(scene, {{ref}}, 0.1f);
    const auto arc = [&] { return std::get<Arc>(scene.shapes[0]); };
    const auto far_end = [&] { return arc_point(arc(), arc().angle_start + arc().sweep); };
    const Vec2 end = far_end();

    // The start is the third handle (after the centre and the radius).
    REQUIRE_TRUE(handles[2].kind == Handle::Angle && handles[2].index == 0);
    drag_handle(scene, handles[2], {1.0f, 0.0f});
    ASSERT_NEAR(arc().angle_start, 0.0f, 1e-5f);
    ASSERT_NEAR(far_end().x, end.x, 1e-5f);
    ASSERT_NEAR(far_end().y, end.y, 1e-5f);
}

TEST(align_snaps_to_the_nearest_edge_or_centre_within_reach) {
    const Bounds moving{{0.0f, 0.0f}, {1.0f, 1.0f}};
    const Bounds others[] = {{{1.04f, 5.0f}, {2.0f, 6.0f}},    // its left edge is 0.04 right of our right edge
                             {{-3.0f, 0.47f}, {-2.0f, 0.57f}}}; // its centre is 0.02 above ours
    std::vector<AlignGuide> guides;
    const Vec2 shift = align(moving, others, 0.05f, &guides);
    ASSERT_NEAR(shift.x, 0.04f, 1e-6f);
    ASSERT_NEAR(shift.y, 0.02f, 1e-6f);
    REQUIRE_TRUE(guides.size() == 2);
    ASSERT_TRUE(guides[0].vertical);
    ASSERT_NEAR(guides[0].at, 1.04f, 1e-6f);
    ASSERT_NEAR(guides[0].to, 6.0f, 1e-6f);

    const Vec2 none = align(moving, others, 0.01f);
    ASSERT_NEAR(none.x, 0.0f, 1e-9f);
    ASSERT_NEAR(none.y, 0.0f, 1e-9f);
}

// ─── Edits keep the scene valid ─────────────────────────────────────────

TEST(copies_of_groups_get_ids_of_their_own) {
    Grouped g = grouped_square();
    const Bounds original = *object_bounds(g.scene, g.group);
    const Selection copies = duplicate_objects(g.scene, {{g.group}}, {10.0f, 0.0f});
    REQUIRE_TRUE(copies.items.size() == 1);
    std::string error;
    ASSERT_TRUE(validate_scene(g.scene, &error));
    const Bounds copy = *object_bounds(g.scene, copies.items[0]);
    ASSERT_NEAR(copy.min.x - original.min.x, 10.0f, 1e-4f);
    ASSERT_NEAR(copy.max.y, original.max.y, 1e-4f);
}

TEST(paste_brings_its_materials_without_overwriting_the_scenes) {
    ObjectRef ref;
    const Scene source = scene_with(circle_at({1, 1}, 0.5f), &ref);
    const Clipboard clip = copy_objects(source, {{ref}});

    Scene target;
    target.materials["glass"] = mat_absorber(); // same name, another material
    const Selection pasted = paste_objects(target, clip, {4.0f, 4.0f});
    REQUIRE_TRUE(pasted.items.size() == 1);
    ASSERT_TRUE(target.materials.at("glass") == mat_absorber());
    const Circle& circle = std::get<Circle>(*shape_at(target, pasted.items[0]));
    ASSERT_TRUE(circle.material_id != "glass");
    ASSERT_TRUE(target.materials.at(circle.material_id) == mat_glass(1.5f));
    ASSERT_NEAR(circle.center.x, 4.0f, 1e-6f);
    ASSERT_TRUE(validate_scene(target));

    // The material of a surface comes along, and by its new name if it has to have one.
    Scene coated = source;
    coated.materials["silver"] = mat_mirror(1.0f);
    std::get<Circle>(coated.shapes[0]).surface_id = "silver";
    target.materials["silver"] = mat_mirror(0.5f);
    const Selection silvered = paste_objects(target, copy_objects(coated, {{ref}}), {0, 0});
    const Circle& disc = std::get<Circle>(*shape_at(target, silvered.items[0]));
    ASSERT_TRUE(target.materials.at(disc.surface_id) == mat_mirror(1.0f));
    ASSERT_TRUE(validate_scene(target));

    // Pasting where the material is the same adds none.
    Scene same = source;
    paste_objects(same, clip, {0, 0});
    ASSERT_EQ(same.materials.size(), (size_t)1);
    ASSERT_TRUE(validate_scene(same));
}

TEST(grouping_and_ungrouping_leave_shapes_where_they_were) {
    Scene scene;
    scene.materials["glass"] = mat_glass(1.5f);
    scene.materials["steel"] = mat_mirror(1.0f);
    const ObjectRef a = add_shape(scene, circle_at({1, 2}, 0.5f));
    const ObjectRef b = add_shape(scene, Segment{{}, {3, 3}, {4, 5}, "steel"});
    const Bounds before = *selection_bounds(scene, {{a, b}});

    const auto group = group_objects(scene, {{a, b}});
    REQUIRE_TRUE(group.has_value());
    ASSERT_TRUE(scene.shapes.empty());
    group_at(scene, *group)->transform.rotate = 0.5f;
    const Selection freed = ungroup_objects(scene, {{*group}});
    ASSERT_TRUE(scene.groups.empty());
    REQUIRE_TRUE(freed.items.size() == 2);
    ASSERT_TRUE(validate_scene(scene));
    // Turned by the group's rotation about its origin, the middle of the original bounds.
    const Vec2 origin = (before.min + before.max) * 0.5f;
    const Vec2 from = Vec2{1, 2} - origin;
    const Vec2 expected = origin + Vec2{from.x * std::cos(0.5f) - from.y * std::sin(0.5f),
                                        from.x * std::sin(0.5f) + from.y * std::cos(0.5f)};
    const Circle& circle = std::get<Circle>(*shape_at(scene, a));
    ASSERT_NEAR(circle.center.x, expected.x, 1e-5f);
    ASSERT_NEAR(circle.center.y, expected.y, 1e-5f);
}

TEST(removing_a_group_member_leaves_a_top_level_namesake_alone) {
    Grouped g = grouped_square();
    add_shape(g.scene, circle_at({0, 0}, 1.0f));
    remove_objects(g.scene, {{g.member}});
    ASSERT_TRUE(group_at(g.scene, g.group)->shapes.empty());
    ASSERT_EQ(g.scene.shapes.size(), (size_t)1);
}

TEST(a_ring_keeps_its_two_contours_when_edited) {
    ObjectRef ref;
    Scene scene = scene_with(*tube(regular_polygon(4, 1.0f), 0.2f, {"inside", "outside"}), &ref);
    Shape& shape = *shape_at(scene, ref);
    Path& p = std::get<Path>(shape);
    const int n = (int)p.vertices.size();
    const auto handles = handles_of(scene, {{ref}}, 0.1f);
    REQUIRE_TRUE(!handles.empty());
    const auto check_ring = [&] {
        const Outline outline = trace_outline(shape);
        REQUIRE_TRUE(outline.contours().size() == 2);
        ASSERT_FALSE(contours_contain(outline.flatten(8), {0, 0}));
        for (const auto& contour : outline.contours()) {
            const std::string side = contour.data() == outline.pieces.data() ? "outside" : "inside";
            for (const OutlinePiece& piece : contour) ASSERT_TRUE(piece.surface_from == side && piece.surface_to == side);
        }
    };
    // The first point on the outside also ends it, where the path crosses to the hole.
    const Vec2 moved = p.vertices.front().at + Vec2{0.02f, 0.0f};
    drag_handle(scene, handles.front(), moved);
    ASSERT_TRUE(p.vertices.front().at == moved);
    check_ring();
    ASSERT_EQ((int)handles.size(), n - 2);
    insert_vertex(p, n - 1); // the cut back to the outside
    ASSERT_EQ((int)p.vertices.size(), n);
    insert_vertex(p, 0);
    ASSERT_EQ((int)p.vertices.size(), n + 1);
    check_ring();
    // Rounding includes the first corner of the hole, where the cut arrives.
    for (const Handle& h : handles_of(scene, {{ref}}, 0.1f))
        if (h.kind == Handle::Point) set_corner(p, h.index, 0.03f, false);
    check_ring();
    const Outline rounded = trace_outline(shape);
    const auto hole = rounded.contours().back();
    ASSERT_EQ(std::count_if(hole.begin(), hole.end(), [](const OutlinePiece& piece) { return !piece.straight(); }), 4);
    remove_vertex(p, 0);
    check_ring();
}

TEST(path_vertex_edits_keep_each_corner_with_its_vertex_and_the_path_valid) {
    Path p = regular_polygon(4, 1.0f);
    set_corner(p, 1, 0.3f, false);
    set_corner(p, 3, 0.0f, true);
    p.vertices[1].surface_id = "silver";
    ASSERT_NEAR(p.vertices[1].radius, 0.3f, 1e-9f);
    ASSERT_TRUE(p.vertices[3].smooth && p.vertices[0].sharp());

    insert_vertex(p, 1); // half way from vertex 1 to vertex 2, and sharp
    ASSERT_EQ(p.vertices.size(), (size_t)5);
    ASSERT_NEAR(p.vertices[2].at.x, -0.5f, 1e-6f);
    ASSERT_TRUE(p.vertices[2].sharp());
    ASSERT_NEAR(p.vertices[1].radius, 0.3f, 1e-9f);
    ASSERT_TRUE(p.vertices[4].smooth); // moved along with its vertex
    // Both halves of the edge have its surface, and no other edge has.
    for (int i = 0; i < 5; ++i) ASSERT_EQ(p.vertices[i].surface_id, std::string(i == 1 || i == 2 ? "silver" : ""));

    remove_vertex(p, 0);
    ASSERT_NEAR(p.vertices[0].radius, 0.3f, 1e-9f);
    ASSERT_TRUE(p.vertices[3].smooth);
    ASSERT_TRUE(path_fault(p).empty());

    // Opened, its two ends have no corner; a smooth vertex cannot be given a radius as well.
    p.closed = false;
    settle(p);
    ASSERT_TRUE(p.vertices.front().sharp() && p.vertices.back().sharp());
    set_corner(p, 1, 0.2f, true);
    ASSERT_TRUE(p.vertices[1].smooth && p.vertices[1].radius == 0.0f);
    set_corner(p, 3, 0.2f, false); // an end: left sharp
    ASSERT_TRUE(p.vertices[3].sharp());
    ASSERT_TRUE(path_fault(p).empty());
    insert_vertex(p, 3); // nothing follows the last vertex of an open path
    ASSERT_EQ(p.vertices.size(), (size_t)4);

    remove_vertex(p, 0);
    remove_vertex(p, 0);
    remove_vertex(p, 0);
    ASSERT_EQ(p.vertices.size(), (size_t)2); // an open path keeps two
    p.closed = true;
    settle(p);
    ASSERT_FALSE(p.closed); // and two cannot be closed
}

TEST(solo_leaves_one_light_and_no_shining_surface) {
    Scene scene;
    scene.materials["lamp"] = mat_emissive(3.0f);
    scene.materials["lamp"].fill = 2.0f;
    scene.materials["other"] = mat_emissive(1.0f);
    scene.materials["body"] = mat_diffuse(0.5f);
    scene.materials["body"].fill = 0.1f;
    add_shape(scene, Circle{{}, {0, 0}, 1.0f, "lamp"});
    add_light(scene, PointLight{});
    const ObjectRef second = add_light(scene, PointLight{});
    const ObjectRef hidden = add_shape(scene, Circle{{}, {5, 0}, 1.0f, "lamp"});

    scene.sky.intensity = 0.5f;
    Visibility visibility;
    visibility.toggle(hidden.id);
    Scene shown = visible_scene(scene, visibility);
    ASSERT_NEAR(shown.sky.intensity, 0.5f, 1e-9f); // hiding a thing does not put the sky out
    ASSERT_EQ(shown.shapes.size(), (size_t)1);
    ASSERT_EQ(shown.lights.size(), (size_t)2);
    ASSERT_NEAR(shown.materials.at("lamp").emission, 3.0f, 1e-9f);

    visibility.solo = Source{Source::Lamp, second, {}};
    shown = visible_scene(scene, visibility);
    REQUIRE_TRUE(shown.lights.size() == 1);
    ASSERT_EQ(light_id(shown.lights[0]), second.id);
    ASSERT_NEAR(shown.materials.at("lamp").emission, 0.0f, 1e-9f);
    ASSERT_NEAR(shown.sky.intensity, 0.0f, 1e-9f); // one light alone: nothing else shines
    ASSERT_NEAR(scene.materials.at("lamp").emission, 3.0f, 1e-9f); // the document is untouched

    ASSERT_NEAR(shown.materials.at("lamp").fill, 0.0f, 1e-9f); // nor its painted core
    ASSERT_NEAR(shown.materials.at("body").fill, 0.1f, 1e-9f); // a body that is no lamp is still seen

    visibility.solo = Source{Source::Surface, {}, "lamp"};
    shown = visible_scene(scene, visibility);
    ASSERT_TRUE(shown.lights.empty());
    ASSERT_NEAR(shown.materials.at("lamp").emission, 3.0f, 1e-9f);
    ASSERT_NEAR(shown.materials.at("lamp").fill, 2.0f, 1e-9f);
    ASSERT_NEAR(shown.materials.at("other").emission, 0.0f, 1e-9f);
    ASSERT_NEAR(shown.sky.intensity, 0.0f, 1e-9f);

    visibility.solo = Source{Source::Sky, {}, {}};
    shown = visible_scene(scene, visibility);
    ASSERT_NEAR(shown.sky.intensity, 0.5f, 1e-9f);
    ASSERT_NEAR(shown.materials.at("lamp").emission, 0.0f, 1e-9f);
    visibility.solo = Source{Source::Lamp, second, {}};

    remove_objects(scene, {{second, hidden}});
    visibility.prune(scene);
    ASSERT_FALSE(visibility.filters());
}

// ─── Sources ────────────────────────────────────────────────────────────

TEST(sources_are_the_lights_what_glows_and_the_sky) {
    Scene scene;
    scene.materials["neon"] = mat_emissive(1.0f);
    scene.materials["spare"] = mat_emissive(1.0f); // on no shape: it lights nothing
    scene.materials["wall"] = mat_diffuse(0.8f);
    const ObjectRef tube = add_shape(scene, Circle{{}, {0, 0}, 1.0f, "neon"});
    const ObjectRef wall = add_shape(scene, Circle{{}, {3, 0}, 1.0f, "wall"});
    PointLight off;
    off.intensity = 0.0f; // out, and still there to turn up
    const ObjectRef bulb = add_light(scene, off);
    const ObjectRef grouped = group_objects(scene, {{tube, bulb}}).value();
    const Source lamp{Source::Lamp, {ObjectRef::Light, bulb.id, grouped.id}, {}}, neon{Source::Surface, {}, "neon"};
    ASSERT_TRUE(sources(scene) == (std::vector<Source>{lamp, neon}));
    scene.sky.intensity = 0.2f;
    ASSERT_EQ(sources(scene).size(), (size_t)3);
    ASSERT_TRUE(sources(scene).back().kind == Source::Sky);

    // The group is what stands for both at top level.
    ASSERT_TRUE(selected(scene, {{grouped}}, lamp) && selected(scene, {{grouped}}, neon));
    ASSERT_FALSE(selected(scene, {{wall}}, lamp) || selected(scene, {{wall}}, neon));
    ASSERT_TRUE(objects_of(scene, neon).items == std::vector<ObjectRef>{grouped});
    ASSERT_TRUE(objects_of(scene, lamp).items == std::vector<ObjectRef>{grouped});
}

TEST(a_coating_and_grouped_edges_can_be_selected_and_separated) {
    Scene scene;
    scene.materials["neon"] = mat_emissive(1.0f);
    scene.materials["glass"] = mat_glass(1.5f);
    const ObjectRef disc = add_shape(scene, Circle{{}, {0, 0}, 1.0f, "glass", "neon"});
    Path path = regular_polygon(4, 1.0f);
    path.vertices[1].surface_id = path.vertices[2].surface_id = "neon";
    const ObjectRef member = add_shape(scene, path);
    const ObjectRef group = group_objects(scene, {{member, add_shape(scene, circle_at({3, 0}, 1.0f))}}).value();
    const Source lamp{Source::Surface, {}, "neon"};
    const Selection users = objects_of(scene, lamp);
    ASSERT_TRUE(users.items == (std::vector<ObjectRef>{disc, group}));
    ASSERT_TRUE(selected(scene, {{disc}}, lamp) && selected(scene, {{group}}, lamp));
    ASSERT_EQ(shapes_wearing(scene, {{disc, group}}, "neon"), 2);
    const std::string copy = separate_material(scene, {{group}}, "neon");
    ASSERT_EQ(material_usage_count(scene, "neon"), 1);
    ASSERT_TRUE(objects_of(scene, lamp).items == std::vector<ObjectRef>{disc});
    ASSERT_TRUE(objects_of(scene, {Source::Surface, {}, copy}).items == std::vector<ObjectRef>{group});
    const std::string coating = separate_material(scene, {{disc}}, "neon");
    ASSERT_EQ(coating, *shape_surface_id(*shape_at(scene, disc)));
    ASSERT_EQ(material_usage_count(scene, "neon"), 0);
    ASSERT_EQ(material_usage_count(scene, "glass"), 3);
}

TEST(material_rows_find_only_the_members_that_wear_it) {
    Grouped g = grouped_square();
    Scene& scene = g.scene;
    scene.materials["gold"] = mat_emissive(1.0f);
    Path& p = std::get<Path>(*shape_at(scene, g.member));
    p.vertices[0].surface_id = p.vertices[1].surface_id = "gold";
    const ObjectRef other = add_shape(scene, circle_at({10, 0}, 1), g.group.id);
    const ObjectRef coated = add_shape(scene, Circle{{}, {0, 0}, 1, "glass", "gold"});
    const ObjectRef body = add_shape(scene, Circle{{}, {2, 0}, 1, "gold"});
    const Scene before = scene;
    Selection linked = wearers(scene, "gold");
    ASSERT_EQ(linked.items, (std::vector<ObjectRef>{coated, body, g.member}));
    ASSERT_FALSE(linked.includes(other));
    ASSERT_TRUE(linked.common_group().empty());
    ASSERT_EQ(Selection{{g.member}}.common_group(), g.group.id);
    ASSERT_FALSE(body_materials(scene, linked, "gold").conflict(MaterialKind::Diffuse));
    ASSERT_TRUE(body_materials(scene, linked, "glass").conflict(MaterialKind::Diffuse));
    ASSERT_TRUE(selected(scene, {{g.member}}, {Source::Surface, {}, "gold"}));
    ASSERT_FALSE(selected(scene, {{other}}, {Source::Surface, {}, "gold"}));
    const Vec2 at = world_vertex(g, 0);
    ASSERT_EQ(pick_member(scene, at, 0.01f), g.member);
    ASSERT_EQ(pick(scene, at, 0.01f), g.group);
    ASSERT_EQ(scene, before);
    // Extending this selection to the group must not move a member twice.
    linked.add(g.group);
    ASSERT_FALSE(linked.contains(g.member));
    ASSERT_TRUE(linked.includes(g.member) && linked.includes(other));
}

TEST(material_users_in_the_frame_use_the_actual_world_contours) {
    Scene scene;
    scene.materials["wall"] = mat_diffuse(0.8f);
    add_box_walls(scene, 2.6f, 1.9f, "wall");
    const Bounds frame{{-1.78f, -1.0f}, {1.78f, 1.0f}};
    Visibility visibility;
    const auto seen = [&] { return in_frame(scene, wearers(scene, "wall"), frame, visibility); };
    ASSERT_EQ(seen(), FramePresence::Outside);
    const ObjectRef group = *group_objects(scene, wearers(scene, "wall"));
    group_at(scene, group)->transform.translate.x = 2.6f;
    ASSERT_EQ(seen(), FramePresence::Shown); // both endpoints outside, one wall crosses the frame
    visibility.toggle(group.id);
    ASSERT_EQ(seen(), FramePresence::Hidden);
    group_at(scene, group)->transform.translate.x = 0.0f;
    add_shape(scene, Segment{{}, {0, 4}, {4, 0}, "wall"}); // bounding box overlaps, segment misses
    ASSERT_EQ(seen(), FramePresence::Outside);
    Path ring = *tube(circle_at({}, 4.0f), 0.2f);
    ring.material_id = "wall";
    add_shape(scene, ring); // hole surrounds the frame
    ASSERT_EQ(seen(), FramePresence::Outside);
    const ObjectRef disc = add_shape(scene, Circle{{}, {}, 5, "wall"}); // surrounds the frame
    ASSERT_EQ(seen(), FramePresence::Shown);
    visibility.toggle(disc.id);
    ASSERT_EQ(seen(), FramePresence::Hidden);
}

TEST(one_material_choice_applies_to_every_selected_body_or_none) {
    Grouped g = grouped_square();
    Scene& scene = g.scene;
    scene.materials["silver"] = mat_mirror(0.8f);
    scene.materials["blue"] = mat_glass(1.4f);
    const auto wall = add_shape(scene, Segment{{}, {-1, 0}, {1, 0}, "silver"});
    const auto spare = add_shape(scene, circle_at({}, 0.5f));
    const Selection selection{{wall, g.group}};
    const BodyMaterials mixed = body_materials(scene, selection);
    ASSERT_EQ(mixed.count, 2); // skip the lamp
    ASSERT_TRUE(mixed.common.empty());
    const Scene before = scene;
    ASSERT_FALSE(assign_material(scene, selection, "missing"));
    ASSERT_FALSE(assign_material(scene, selection, "blue"));
    ASSERT_EQ(scene, before);
    ASSERT_TRUE(assign_material(scene, selection, "silver"));
    ASSERT_EQ(body_materials(scene, selection).common, "silver");
    ASSERT_EQ(shape_material_id(*shape_at(scene, spare)), "glass");
    ASSERT_EQ(shapes_wearing(scene, selection, "silver"), 2);

    scene = before;
    std::get<Path>(*shape_at(scene, g.member)).vertices[0].surface_id = "silver";
    const Scene coated = scene;
    ASSERT_FALSE(assign_material(scene, {{spare, g.member}}, "silver"));
    ASSERT_EQ(scene, coated);
    cycle_materials(scene, selection, 1); // a selected group includes its shapes
    ASSERT_EQ(shape_material_id(*shape_at(scene, wall)), "silver"); // the others are glass
    ASSERT_EQ(shape_material_id(*shape_at(scene, g.member)), "blue"); // skip silver to keep the edge
    cycle_materials(scene, selection, -1);
    ASSERT_EQ(scene, coated);
    ASSERT_TRUE(assign_material(scene, {{g.member}}, "blue"));
    ASSERT_EQ(shape_material_id(*shape_at(scene, g.member)), "blue");
    const auto worn = body_materials(scene, {{g.group}}).worn;
    ASSERT_EQ(worn.size(), (size_t)2);
    ASSERT_TRUE(worn.contains("silver") && worn.at("silver"));
    ASSERT_TRUE(worn.contains("blue") && !worn.at("blue"));
    ASSERT_TRUE(scene_fault(scene).empty());
}

TEST(lamps_list_only_surfaces_left_on_the_outline_and_bodies_that_glow) {
    Scene scene;
    scene.materials["glass"] = mat_glass(1.5f);
    scene.materials["neon"] = mat_emissive(1.0f);
    scene.materials["black"] = mat_absorber();
    Path ring = *tube(circle_at({0, 0}, 1.0f), 0.2f, {"black", "black"});
    ring.surface_id = "neon";
    ring.vertices.back().surface_id.clear(); // only the hidden cut inherits the default
    const ObjectRef ref = add_shape(scene, ring);
    ASSERT_EQ(material_usage_count(scene, "neon"), 1);
    ASSERT_TRUE(sources(scene).empty());
    scene.materials["glass"].emission = 0.5f;
    const Source body{Source::Surface, {}, "glass"}, coat{Source::Surface, {}, "neon"};
    ASSERT_TRUE(sources(scene) == std::vector<Source>{body});
    std::get<Path>(*shape_at(scene, ref)).vertices.front().surface_id.clear();
    ASSERT_TRUE(sources(scene) == (std::vector<Source>{body, coat}));
}

TEST(a_lamp_dimmed_keeps_its_colour_and_its_core) {
    Scene scene;
    scene.materials["neon"] = mat_emissive(2.0f);
    scene.materials["neon"].fill = 6.0f;
    add_shape(scene, Circle{{}, {0, 0}, 1.0f, "neon"});
    const Source neon{Source::Surface, {}, "neon"};
    set_brightness(scene, neon, 0.5f);
    ASSERT_NEAR(brightness(scene, neon), 0.5f, 1e-6f);
    ASSERT_NEAR(scene.materials["neon"].fill, 1.5f, 1e-5f);

    // Picking a colour sets hue and strength, however dark a shade was picked, and keeps what the filter let through.
    LightSpectrum& spectrum = *spectrum_of(scene, neon);
    set_color(spectrum, {0.02f, 0.01f, 0.04f});
    ASSERT_TRUE(spectrum.type == LightSpectrumType::Color);
    ASSERT_NEAR(spectrum.color.r, 0.5f, 1e-5f);
    ASSERT_NEAR(spectrum.color.b, 1.0f, 1e-5f);
    spectrum.color = {0.5f, 0.5f, 0.5f};
    set_color(spectrum, {1.0f, 0.2f, 0.0f});
    ASSERT_NEAR(spectrum.color.r, 0.5f, 1e-5f);
    ASSERT_NEAR(spectrum.color.g, 0.1f, 1e-5f);
    set_color(spectrum, {0.0f, 0.0f, 0.0f}); // black has no hue to take
    ASSERT_NEAR(spectrum.color.r, 0.5f, 1e-5f);

    // What a lamp looks like: a flat spectrum is white, a candle is orange, a colour is itself.
    const Vec3 white = shown_color(light_spectrum_range());
    ASSERT_TRUE(std::min({white.r, white.g, white.b}) > 0.97f);
    LightSpectrum candle;
    candle.type = LightSpectrumType::Blackbody;
    candle.temperature = 1900.0f;
    const Vec3 warm = shown_color(candle);
    ASSERT_TRUE(warm.r == 1.0f && warm.g < 0.6f && warm.b < 0.5f * warm.g);
    const Vec3 violet = shown_color(light_spectrum_color({0.5f, 0.1f, 1.0f}));
    ASSERT_NEAR(violet.r, 0.5f, 0.03f);
    ASSERT_NEAR(violet.g, 0.1f, 0.03f);
}

TEST(a_material_made_separate_changes_only_the_selected_shapes) {
    Scene scene;
    scene.materials["wall"] = mat_diffuse(0.8f);
    scene.materials["glass"] = mat_glass(1.5f);
    const ObjectRef a = add_shape(scene, Circle{{}, {0, 0}, 1.0f, "wall"}), b = add_shape(scene, Circle{{}, {3, 0}, 1.0f, "wall"});
    const ObjectRef c = add_shape(scene, Circle{{}, {6, 0}, 1.0f, "wall"}), ball = add_shape(scene, circle_at({9, 0}, 1.0f));
    const ObjectRef group = group_objects(scene, {{b, ball}}).value();
    ASSERT_EQ(shapes_wearing(scene, {{a, group}}, "wall"), 2);
    const std::string copy = separate_material(scene, {{a, group}}, "wall");
    ASSERT_TRUE(copy != "wall" && scene.materials.at(copy) == scene.materials.at("wall"));
    ASSERT_EQ(shape_material_id(*shape_at(scene, a)), copy);
    ASSERT_EQ(shape_material_id(*shape_at(scene, {ObjectRef::Shape, b.id, group.id})), copy);
    ASSERT_EQ(shape_material_id(*shape_at(scene, {ObjectRef::Shape, ball.id, group.id})), std::string("glass"));
    ASSERT_EQ(shape_material_id(*shape_at(scene, c)), std::string("wall"));
}

// ─── The picture's colours ──────────────────────────────────────────────

TEST(the_main_hue_is_where_most_of_the_colour_is) {
    Colors colors;
    colors.chroma = 0.1;
    colors.hues[25] = 0.5, colors.hues[27] = 0.3, colors.hues[5] = 0.2; // 255 and 275 degrees, and some orange
    ASSERT_EQ(std::string(main_hue(colors).name), std::string("blue"));
    ASSERT_NEAR((float)main_hue(colors).share, 0.8f, 1e-6f);
    colors.chroma = 0.001; // nearly grey: its hues are noise
    ASSERT_EQ(std::string(main_hue(colors).name), std::string());
    colors = {};
    colors.chroma = 0.1;
    colors.hues[35] = 0.5, colors.hues[1] = 0.5; // on either side of 0
    ASSERT_EQ(std::string(main_hue(colors).name), std::string("pink"));
    ASSERT_NEAR((float)main_hue(colors).share, 1.0f, 1e-6f);
}

// ─── The eraser's stroke ────────────────────────────────────────────────

TEST(a_stroke_picks_what_it_crosses_and_nothing_it_passes_inside_or_beside) {
    Scene scene;
    scene.materials["glass"] = mat_glass(1.5f);
    const ObjectRef room = add_shape(scene, circle_at({0, 0}, 10.0f));
    const ObjectRef crossed = add_shape(scene, Segment{{}, {1.0f, -1.0f}, {1.0f, 1.0f}, "glass"});
    const ObjectRef beside = add_shape(scene, Segment{{}, {1.0f, 2.0f}, {3.0f, 2.0f}, "glass"});
    PointLight lamp;
    lamp.position = {2.0f, 0.02f};
    const ObjectRef light = add_light(scene, lamp);
    add_shape(scene, circle_at({20, 0}, 0.5f));
    add_shape(scene, circle_at({22, 0}, 0.5f));
    const ObjectRef group = *group_objects(scene, Selection{{{ObjectRef::Shape, "circle_1", {}}, {ObjectRef::Shape, "circle_2", {}}}});

    // Across the segment and past the light, all of it inside the room.
    const std::vector<ObjectRef> hit = pick_along(scene, {0.0f, 0.0f}, {3.0f, 0.0f}, 0.05f);
    ASSERT_EQ(hit.size(), (size_t)2);
    ASSERT_TRUE(std::find(hit.begin(), hit.end(), crossed) != hit.end());
    ASSERT_TRUE(std::find(hit.begin(), hit.end(), light) != hit.end());
    ASSERT_TRUE(std::find(hit.begin(), hit.end(), room) == hit.end());
    ASSERT_TRUE(std::find(hit.begin(), hit.end(), beside) == hit.end());
    // Parallel to a segment and within reach of it: no crossing is needed.
    ASSERT_TRUE(pick_along(scene, {1.5f, 2.03f}, {2.5f, 2.03f}, 0.05f) == std::vector<ObjectRef>{beside});
    ASSERT_TRUE(pick_along(scene, {1.5f, 2.1f}, {2.5f, 2.1f}, 0.05f).empty());
    // A stroke that stops short of the outline does not reach it; one that goes through takes the room.
    ASSERT_TRUE(pick_along(scene, {5.0f, 5.0f}, {6.0f, 6.0f}, 0.05f).empty());
    ASSERT_TRUE(pick_along(scene, {5.0f, 5.0f}, {9.0f, 9.0f}, 0.05f) == std::vector<ObjectRef>{room});
    // Through both members of a group: the group, once. While it is edited: its members, and nothing outside.
    ASSERT_TRUE(pick_along(scene, {19.0f, 0.0f}, {23.0f, 0.0f}, 0.05f) == std::vector<ObjectRef>{group});
    ASSERT_EQ(pick_along(scene, {19.0f, 0.0f}, {23.0f, 0.0f}, 0.05f, group.id).size(), (size_t)2);
    ASSERT_TRUE(pick_along(scene, {0.0f, 0.0f}, {3.0f, 0.0f}, 0.05f, group.id).empty());
    // A click is a stroke that goes nowhere.
    ASSERT_TRUE(pick_along(scene, {1.0f, 0.5f}, {1.0f, 0.5f}, 0.05f) == std::vector<ObjectRef>{crossed});
}

// ─── Look presets ───────────────────────────────────────────────────────

TEST(a_look_preset_is_a_whole_look_and_nothing_else) {
    const Look look{-3.25f, 0.125f, 0.75f, 5.0f, 2.0f, 0.5f, 0.625f, {0.0f, 0.5f, 0.0f}, 0.875f};
    std::string error;
    const auto back = try_parse_look_json(look_to_json(look), &error);
    ASSERT_TRUE(back.has_value());
    ASSERT_TRUE(*back == look);

    std::string json = look_to_json(look);
    const size_t depth = json.find("\"depth\"");
    REQUIRE_TRUE(depth != std::string::npos);
    std::string without = json;
    without.replace(depth, 7, "\"gamma\""); // a field missing and one too many
    ASSERT_FALSE(try_parse_look_json(without, &error).has_value());
    ASSERT_TRUE(error.find("gamma") != std::string::npos);
    ASSERT_FALSE(try_parse_look_json("[1, 2]", &error).has_value());
}

TEST(look_presets_are_files_in_a_directory) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "lpt2d_test_looks";
    std::filesystem::remove_all(dir);
    ASSERT_TRUE(look_presets(dir.string()).empty()); // no directory yet

    Look warm, cold;
    warm.color = 1.5f;
    cold.color = 0.5f;
    cold.style = FilmStyle::AgX;
    std::string error;
    Look none; // a look that means nothing is not written: it could not be read back
    none.white = 0.0f;
    ASSERT_FALSE(save_look_preset(none, "none", &error, dir.string()));
    ASSERT_TRUE(error.find("white must be > 0") != std::string::npos);
    ASSERT_TRUE(save_look_preset(warm, "warm", &error, dir.string()));
    ASSERT_FALSE(save_look_preset(cold, "warm", &error, dir.string(), SaveMode::Create));
    ASSERT_EQ(load_look(dir / "warm.json"), warm);
    ASSERT_TRUE(save_look_preset(cold, "a cold one", &error, dir.string()));
    ASSERT_TRUE(save_look_preset(cold, "warm", &error, dir.string())); // replaces it
    for (const char* bad : {"", "../escape", "a/b", "dot.json", " padded"}) {
        ASSERT_FALSE(save_look_preset(warm, bad, &error, dir.string()));
        ASSERT_FALSE(error.empty());
    }
    std::ofstream(dir / "notes.txt") << "not a preset";
    std::ofstream(dir / "broken.json") << "{}";

    const std::vector<LookPreset> presets = look_presets(dir.string());
    ASSERT_EQ(presets.size(), (size_t)3);
    ASSERT_TRUE(presets[0].name == "a cold one" && presets[1].name == "broken" && presets[2].name == "warm");
    ASSERT_TRUE(load_look(presets[2].path) == std::optional<Look>(cold));
    ASSERT_FALSE(load_look(presets[1].path, &error).has_value());
    ASSERT_FALSE(error.empty());

    std::filesystem::create_symlink("/dev/full", dir / "full.json");
    ASSERT_FALSE(save_look_preset(warm, "full", &error, dir.string()));
    ASSERT_TRUE(!error.empty());
    ASSERT_EQ(std::filesystem::read_symlink(dir / "full.json"), "/dev/full");
    const auto shot = dir / "study.json";
    REQUIRE_TRUE(save_shot_json(Shot{}, shot));
    std::filesystem::create_symlink(shot, dir / "linked.json");
    ASSERT_FALSE(save_look_preset(warm, "linked", &error, dir.string()));
    ASSERT_FALSE(save_look_preset(warm, "study", &error, dir.string()));
    ASSERT_EQ(try_load_shot_json(shot), Shot{});
    std::filesystem::remove_all(dir);
}

// The presets that ship are looks, and one of them is the look a new shot has.
TEST(shipped_look_presets_load) {
    const std::vector<LookPreset> presets = look_presets();
    ASSERT_TRUE(presets.size() >= 3);
    bool neutral = false;
    for (const LookPreset& preset : presets) {
        std::string error;
        const auto look = load_look(preset.path, &error);
        if (!look) std::fprintf(stderr, "    %s: %s\n", preset.path.c_str(), error.c_str());
        ASSERT_TRUE(look.has_value());
        neutral = neutral || (look && *look == Look{});
    }
    ASSERT_TRUE(neutral);
}

TEST(neon_picks_the_stretched_arc_and_moves_by_its_controls) {
    NeonLight lamp{"sign", {{{0, 0}}, {{1, 0}, 0.5f}, {{1, 1}}}};
    Scene scene;
    const Transform2D placed{{3, 4}, 0, {-2, 1}};
    scene.groups.push_back({"shop", placed, {}, {lamp}});
    const ObjectRef ref{ObjectRef::Light, lamp.id, "shop"};
    const float q = 0.5f / std::sqrt(2.0f);
    const Vec2 on = placed.apply({0.5f + q, 0.5f - q});
    ASSERT_EQ(pick(scene, on, 0.005f, "shop"), ref);
    ASSERT_FALSE((bool)pick(scene, placed.apply({1, 0}), 0.01f, "shop"));
    const Bounds box = compute_bounds(scene, 0);
    ASSERT_EQ(box.min, Vec2(1, 4));
    ASSERT_EQ(box.max, Vec2(3, 5));
    const auto handles = handles_of(scene, {{ref}}, 0.05f);
    REQUIRE_TRUE(handles.size() == 3);
    ASSERT_EQ(handles[1].kind, Handle::Control);
    ASSERT_EQ(handles[1].position, placed.apply({1, 0}));
    drag_handle(scene, handles[0], {4, 4});
    ASSERT_EQ(std::get<NeonLight>(*light_at(scene, ref)).vertices[0].at, Vec2(-0.5f, 0));
    Gesture gesture;
    gesture.kind = Gesture::Move;
    gesture.before = scene;
    apply_gesture(scene, gesture, {{ref}}, {.delta = {1, 2}});
    const auto moved = handles_of(scene, {{ref}}, 0.05f);
    ASSERT_EQ(moved[0].position, Vec2(5, 6));
    ASSERT_EQ(moved[2].position, Vec2(2, 7));
}
