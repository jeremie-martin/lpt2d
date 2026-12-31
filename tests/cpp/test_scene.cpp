// What makes a scene valid, and that nothing invalid is written to disk.

#include "test_harness.h"
#include "scene.h"
#include "scenes.h"
#include "serialize.h"

#include <filesystem>
#include <functional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

Scene valid_scene() {
    Scene scene;
    scene.materials["mat"] = Material{};
    scene.shapes.push_back(Circle{.id = "disc", .center = {0, 0}, .radius = 1.0f, .material_id = "mat"});
    scene.shapes.push_back(Path{.id = "triangle", .vertices = {{{0, 0}}, {{1, 0}}, {{0, 1}}}, .material_id = "mat", .closed = true});
    scene.lights.push_back(PointLight{.id = "lamp", .position = {0, 0}});
    scene.groups.push_back(Group{.id = "group", .transform = {}, .shapes = {}, .lights = {}});
    scene.groups[0].shapes.push_back(Circle{.id = "member", .center = {0, 0}, .radius = 1.0f, .material_id = "mat"});
    return scene;
}

std::string temp_path(const char* name) {
    const std::string path = (std::filesystem::temp_directory_path() / name).string();
    std::filesystem::remove(path);
    return path;
}

} // namespace

TEST(missing_builtin_is_never_an_empty_shot) {
    const auto missing = temp_path("lpt2d_missing_builtin.json");
    try {
        load_builtin_scene({"gone", missing});
        test::fail("missing built-in loaded successfully");
    } catch (const std::runtime_error& error) {
        ASSERT_TRUE(std::string(error.what()).find(missing) != std::string::npos);
    }
}

TEST(validate_scene_says_what_is_wrong) {
    ASSERT_TRUE(validate_scene(Scene{}));
    ASSERT_TRUE(validate_scene(valid_scene()));

    Path& (*triangle)(Scene&) = [](Scene& s) -> Path& { return std::get<Path>(s.shapes[1]); };
    const std::vector<std::pair<std::function<void(Scene&)>, const char*>> damage = {
        {[](Scene& s) { shape_id(s.shapes[0]).clear(); }, "shape ids must be non-empty"},
        {[](Scene& s) { shape_id(s.groups[0].shapes[0]).clear(); }, "shape ids must be non-empty"},
        {[](Scene& s) { light_id(s.lights[0]).clear(); }, "light ids must be non-empty"},
        {[](Scene& s) { s.groups[0].id.clear(); }, "group ids must be non-empty"},
        {[](Scene& s) { shape_id(s.shapes[1]) = "disc"; }, "duplicate entity id: disc"},
        {[](Scene& s) { shape_id(s.groups[0].shapes[0]) = "disc"; }, "duplicate entity id: disc"},
        {[](Scene& s) { light_id(s.lights[0]) = "disc"; }, "duplicate entity id: disc"},
        {[](Scene& s) { s.groups[0].id = "lamp"; }, "duplicate entity id: lamp"},
        {[](Scene& s) { shape_material_id(s.shapes[0]).clear(); }, "material_id must be non-empty"},
        {[](Scene& s) { shape_material_id(s.shapes[0]) = "gone"; }, "unknown material_id: gone"},
        {[=](Scene& s) { triangle(s).surface_id = "gone"; }, "unknown surface_id: gone"},
        {[=](Scene& s) { triangle(s).vertices[2].surface_id = "gone"; }, "unknown surface_id: gone"},
        {[=](Scene& s) { triangle(s).surface_id = "mat"; }, "only a closed shape of glass"}, // which it is not
        {[=](Scene& s) {
             s.materials["glass"] = mat_glass(1.0f); // of the index of empty space, and glass all the same
             triangle(s).material_id = "glass";
             triangle(s).closed = false;
         }, "glass fills a closed shape"},
        {[](Scene& s) { s.materials[""] = Material{}; }, "material ids must be non-empty"},
        {[=](Scene& s) { triangle(s).vertices.resize(2); }, "a closed path needs at least 3 vertices"},
        {[=](Scene& s) { triangle(s).vertices[1].radius = -0.1f; }, "vertices[1] radius must be >= 0"},
        {[=](Scene& s) { triangle(s).vertices[1] = {{1, 0}, 0.1f, true}; }, "either smooth or rounded"},
        {[=](Scene& s) { triangle(s).closed = false; triangle(s).vertices[2].smooth = true; }, "end of an open path"},
        {[](Scene& s) { std::get<Circle>(s.shapes[0]).radius = 0.0f; }, "shape disc: radius must be > 0"},
    };
    for (const auto& [apply, message] : damage) {
        Scene scene = valid_scene();
        apply(scene);
        std::string error = "left over from an earlier call";
        ASSERT_FALSE(validate_scene(scene, &error));
        if (error.find(message) == std::string::npos) test::fail(message);
        // The answer is the same for a caller that does not ask why.
        if (validate_scene(scene)) test::fail(message);
    }
    std::string error = "left over from an earlier call";
    ASSERT_TRUE(validate_scene(valid_scene(), &error));
    ASSERT_TRUE(error.empty());
}

TEST(a_material_is_known_by_its_new_name_wherever_it_was_used) {
    Scene scene;
    scene.materials["glass"] = mat_glass(1.5f);
    scene.materials["silver"] = mat_mirror(1.0f);
    scene.shapes.push_back(Circle{.id = "ball", .center = {0, 0}, .radius = 1.0f, .material_id = "glass", .surface_id = "silver"});
    scene.shapes.push_back(Path{.id = "block", .vertices = {{{0, 0}, 0.0f, false, "silver"}, {{1, 0}}, {{0, 1}, 0.0f, false, "silver"}},
                                .material_id = "glass", .closed = true});
    scene.shapes.push_back(Circle{.id = "plain", .center = {0, 0}, .radius = 1.0f, .material_id = "glass"});
    ASSERT_TRUE(validate_scene(scene));
    ASSERT_EQ(material_usage_count(scene, "silver"), 2); // shapes, not places
    ASSERT_EQ(material_usage_count(scene, "glass"), 3);
    ASSERT_TRUE(rename_material(scene, "silver", "chrome"));
    ASSERT_TRUE(validate_scene(scene));
    ASSERT_EQ(material_usage_count(scene, "silver"), 0);
    ASSERT_EQ(material_usage_count(scene, "chrome"), 2);

    // The old name may be a string of the scene itself, one that the renaming changes.
    ASSERT_TRUE(rename_material(scene, shape_material_id(scene.shapes.front()), "first"));
    ASSERT_TRUE(rename_material(scene, *shape_surface_id(scene.shapes.front()), "silver again"));
    ASSERT_TRUE(validate_scene(scene));
}

TEST(a_range_spectrum_that_ends_before_it_starts_is_refused) {
    PointLight lamp{.id = "backwards", .position = {}, .spectrum = light_spectrum_range(700.0f, 550.0f)};
    ASSERT_FALSE(light_fault(lamp).empty());
    lamp.spectrum = light_spectrum_range(550.0f, 700.0f);
    ASSERT_TRUE(light_fault(lamp).empty());
}

TEST(a_frame_has_no_more_rays_than_there_are_different_ones) {
    ASSERT_TRUE(trace_fault({}, kMostRays).empty());
    ASSERT_FALSE(trace_fault({}, kMostRays + 1).empty());
}

TEST(ids_are_given_to_what_has_none_and_to_nothing_else) {
    Scene scene = valid_scene();
    // One before a shape that already has the name it would be given, and one after.
    scene.shapes.insert(scene.shapes.begin(), Circle{.id = "", .center = {0, 0}, .radius = 1.0f, .material_id = "mat"});
    scene.shapes.push_back(Circle{.id = "circle_0", .center = {0, 0}, .radius = 1.0f, .material_id = "mat"});
    scene.shapes.push_back(Circle{.id = "", .center = {0, 0}, .radius = 1.0f, .material_id = "mat"});
    scene.groups[0].lights.push_back(PointLight{.id = "", .position = {0, 0}});
    scene.groups.push_back(Group{});
    const Scene before = scene;
    ASSERT_FALSE(validate_scene(scene));
    ensure_scene_entity_ids(scene);
    ASSERT_TRUE(validate_scene(scene));
    ASSERT_EQ(shape_id(scene.shapes[0]), std::string("circle_1"));
    ASSERT_EQ(shape_id(scene.shapes[4]), std::string("circle_2"));
    // Nothing but the four empty ids changed.
    shape_id(scene.shapes[0]).clear();
    shape_id(scene.shapes[4]).clear();
    light_id(scene.groups[0].lights[0]).clear();
    scene.groups[1].id.clear();
    ASSERT_TRUE(scene == before);
    // An id made for a new object is one nothing has.
    ASSERT_EQ(next_scene_entity_id(before, "disc"), std::string("disc_0"));
    ASSERT_EQ(next_scene_entity_id(before, "circle"), std::string("circle_1"));

    // Two things of one name are not renamed behind the author's back: the scene is not valid.
    Scene twice = valid_scene();
    light_id(twice.lights[0]) = "disc";
    const Scene as_authored = twice;
    ensure_scene_entity_ids(twice);
    ASSERT_TRUE(twice == as_authored);
    std::string error;
    ASSERT_FALSE(normalize_scene(twice, &error));
    ASSERT_EQ(error, std::string("duplicate entity id: disc"));
}

// The walls the GUI gives a new shot: a scene that can be saved and opened again as it is.
TEST(box_walls_are_a_valid_closed_room) {
    Scene scene;
    scene.materials["wall"] = mat_mirror(0.95f);
    add_box_walls(scene, 2.0f, 1.0f, "wall");
    REQUIRE_TRUE(scene.shapes.size() == 4);
    std::string error;
    ASSERT_TRUE(validate_scene(scene, &error));
    ASSERT_EQ(error, std::string());
    for (const char* id : {"wall_floor", "wall_ceiling", "wall_left", "wall_right"})
        ASSERT_TRUE(find_shape(scene, id) != nullptr);
    // Each corner of the box is the end of exactly two walls.
    std::multiset<std::pair<float, float>> ends;
    for (const Shape& shape : scene.shapes) {
        const Segment& wall = std::get<Segment>(shape);
        ASSERT_EQ(wall.material_id, std::string("wall"));
        ends.insert({wall.a.x, wall.a.y});
        ends.insert({wall.b.x, wall.b.y});
    }
    for (const float x : {-2.0f, 2.0f})
        for (const float y : {-1.0f, 1.0f})
            ASSERT_EQ(ends.count({x, y}), 2u);

    // A second room in the same scene, and a scene that uses one of the names for something else.
    scene.lights.push_back(PointLight{.id = "wall_left_0", .position = {0, 0}});
    add_box_walls(scene, 4.0f, 3.0f, "wall");
    ASSERT_TRUE(validate_scene(scene, &error));
    ASSERT_EQ(error, std::string());

    Shot shot;
    shot.scene = scene;
    const std::string path = temp_path("lpt2d_test_box_walls.json");
    REQUIRE_TRUE(save_shot_json(shot, path, &error));
    const auto loaded = try_load_shot_json(path, &error);
    std::filesystem::remove(path);
    REQUIRE_TRUE(loaded.has_value());
    ASSERT_TRUE(loaded->scene == scene);
}

TEST(a_scene_the_loader_would_refuse_is_not_written) {
    Shot shot;
    shot.scene = valid_scene();
    shape_id(shot.scene.shapes[0]).clear();
    const std::string path = temp_path("lpt2d_test_invalid_scene.json");
    std::string error;
    ASSERT_FALSE(save_shot_json(shot, path, &error));
    ASSERT_TRUE(error.find("shape ids must be non-empty") != std::string::npos);
    ASSERT_FALSE(std::filesystem::exists(path));

    ensure_scene_entity_ids(shot.scene);
    ASSERT_TRUE(save_shot_json(shot, path, &error));
    ASSERT_TRUE(error.empty());
    ASSERT_TRUE(try_load_shot_json(path, &error).has_value());
    std::filesystem::remove(path);

    ASSERT_FALSE(save_shot_json(shot, "/nonexistent-directory/shot.json", &error));
    ASSERT_TRUE(error.find("/nonexistent-directory/shot.json") != std::string::npos);
}
