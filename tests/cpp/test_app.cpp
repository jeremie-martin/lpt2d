// Editor commands with ImGui input and a headless GL context, without a window.
#include "test_harness.h"

#include "app.h"
#include "headless.h"
#include "serialize.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace {

namespace fs = std::filesystem;

struct Editor {
    HeadlessGL gl;
    App app;

    Editor() {
        REQUIRE_TRUE(gl.init());
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = {1000, 800};
        io.Fonts->Build();
        Shot shot;
        shot.canvas = {64, 64};
        shot.trace.rays = 2000;
        shot.camera.bounds = Bounds{{-1, -1}, {1, 1}};
        app.doc.open(shot, {});
    }

    ~Editor() { ImGui::DestroyContext(); }
};

} // namespace

TEST(hovering_the_saved_look_keeps_the_unsaved_shot) {
    Editor editor;
    App& app = editor.app;
    app.scene().materials["paper"] = mat_absorber();
    app.scene().materials["paper"].fill = 1;
    app.scene().shapes.push_back(Circle{"disc", {}, 0.8f, "paper"});
    app.doc.open(app.doc.shot, {});
    update_preview(app, app.scene());
    const auto saved = app.preview.pixels();
    app.doc.shot.look.warmth = 1;
    const Shot edited = app.doc.shot;
    update_preview(app, app.scene());
    const auto warm = app.preview.pixels();
    REQUIRE_TRUE(warm != saved);

    // Open the first control in the Look tab, then move to the saved preset.
    app.tab = PanelTab::Look;
    app.switch_tab = true;
    const auto panel = [&](ImVec2 at, bool down = false) {
        ImGui::GetIO().AddMousePosEvent(at.x, at.y);
        ImGui::GetIO().AddMouseButtonEvent(0, down);
        ImGui::NewFrame();
        draw_side_panel(app, 0, 800, 400);
        ImGui::Render();
    };
    panel({});
    panel({});
    const auto& children = ImGui::FindWindowByName("panel")->DC.ChildWindows;
    REQUIRE_TRUE(!children.empty());
    const ImVec2 top = children[0]->DC.CursorStartPos;
    const ImVec2 combo{top.x + 24, top.y + 12};
    panel(combo);
    panel(combo, true);
    panel(combo);
    panel(combo);
    const ImGuiWindow* popup = ImGui::FindWindowByName("##Combo_00");
    REQUIRE_TRUE(popup && popup->Active);
    const auto preset = std::find_if(app.presets.begin(), app.presets.end(), [](const App::Preset& p) { return p.look == Look{}; });
    REQUIRE_TRUE(preset != app.presets.end());
    const ImVec2 first = popup->DC.CursorStartPos;
    const ImVec2 neutral{first.x + 15, first.y + 5 + (float)(preset - app.presets.begin()) * ImGui::GetTextLineHeightWithSpacing()};
    panel(neutral);
    update_preview(app, app.scene());
    ASSERT_EQ(app.preview.pixels(), saved);
    ASSERT_EQ(app.doc.shot, edited);
    ASSERT_TRUE(app.doc.modified());
    unless_modified(app, "quitting", [&] { app.quit = true; });
    ASSERT_FALSE(app.quit);
    ASSERT_EQ(app.prompt.kind, Prompt::Unsaved);
    app.prompt = {};

    panel(combo); // leave the item without selecting
    update_preview(app, app.scene());
    ASSERT_EQ(app.preview.pixels(), warm);
    panel(neutral);
    panel(neutral, true);
    panel(neutral);
    ASSERT_FALSE(app.doc.modified());
    REQUIRE_TRUE(app.doc.undo());
    ASSERT_EQ(app.doc.shot, edited);
}

TEST(renderer_limits_leave_the_document_editable_and_savable) {
    Editor editor;
    App& app = editor.app;
    app.scene().lights.push_back(PointLight{"lamp", {}});
    app.scene().materials["glass"] = mat_glass(1.5f);
    for (int i = 0; i < 1025; ++i)
        app.scene().shapes.push_back(Circle{std::to_string(i), {(float)i, 0}, 0.2f, "glass"});
    const Shot edited = app.doc.shot;
    update_preview(app, app.scene());
    ASSERT_TRUE(app.message_is_error && app.message.contains("1024"));
    measure_light_shares(app);
    ASSERT_TRUE(app.message_is_error && app.message.contains("measurement") && app.message.contains("1024"));
    export_frame(app, "too_many.png", SaveMode::Create);
    ASSERT_TRUE(app.message_is_error && app.message.contains("Export") && app.message.contains("1024"));
    ASSERT_FALSE(app.preview.rendering_final());
    ASSERT_EQ(app.doc.shot, edited);
    ASSERT_TRUE(app.doc.modified());
    ASSERT_FALSE(app.quit);
    const auto path = fs::temp_directory_path() / "lpt2d_limit.json";
    REQUIRE_TRUE(app.doc.save(path, nullptr, SaveMode::Replace));
    ASSERT_EQ(try_load_shot_json(path), edited);
    fs::remove(path);

    app.scene().shapes.clear();
    update_preview(app, app.scene());
    measure_light_shares(app);
    REQUIRE_TRUE(app.shares.size() == 1);
    ASSERT_NEAR(app.shares.front().share, 1, 1e-6f);
    REQUIRE_TRUE(app.doc.undo());
    ASSERT_EQ(app.doc.shot, edited);
}

TEST(light_shares_explain_a_glowing_body_with_no_traced_light) {
    Editor editor;
    App& app = editor.app;
    app.scene().materials["glass"] = mat_emissive(1, mat_glass(1.5f));
    app.scene().materials["stop"] = mat_absorber();
    app.scene().shapes.push_back(Circle{"disc", {}, 0.8f, "glass", "stop"});
    update_preview(app, app.scene());
    measure_light_shares(app);
    ASSERT_TRUE(app.shares.empty());
    ASSERT_TRUE(app.message.contains("traced light") && app.message.contains("Body glow") && app.message.contains("fill"));
}

TEST(export_honors_the_replacement_decision_made_before_rendering) {
    Editor editor;
    App& app = editor.app;
    app.scene().lights.push_back(PointLight{"lamp", {}});
    const auto path = fs::temp_directory_path() / "lpt2d_test_export.png";
    REQUIRE_TRUE(!fs::exists(path));
    ask(app, Prompt::Export, path);
    REQUIRE_TRUE(accept_file(app));
    REQUIRE_TRUE(app.preview.rendering_final());
    std::ofstream(path) << "another writer";
    while (app.preview.rendering_final()) update_preview(app, app.scene());
    ASSERT_TRUE(app.message_is_error);
    std::string content;
    std::getline(std::ifstream(path), content);
    ASSERT_EQ(content, "another writer");

    ask(app, Prompt::Export, path);
    ASSERT_FALSE(accept_file(app));
    REQUIRE_TRUE(accept_file(app)); // confirm replacement
    while (app.preview.rendering_final()) update_preview(app, app.scene());
    ASSERT_FALSE(app.message_is_error);
    std::getline(std::ifstream(path), content);
    ASSERT_TRUE(content.starts_with("\x89PNG"));
    fs::remove(path);
}

TEST(hover_links_the_picture_and_the_lists_without_scrolling_or_tracing_again) {
    Editor editor;
    App& app = editor.app;
    app.options.outlines = false;
    app.view.size = {600, 800};
    app.view.fit(frame_bounds(app.doc.shot));
    Scene& scene = app.scene();
    scene.lights.push_back(PointLight{"lamp", {-0.75f, 0}});
    for (int i = 0; i < 24; ++i) {
        const std::string id = "paint" + std::to_string(i);
        scene.materials[id] = mat_diffuse(0.5f);
        scene.shapes.push_back(Circle{"disc" + std::to_string(i), {3.0f + i, 0}, 0.1f, id});
    }
    scene.materials["silver"] = mat_mirror(1);
    const ObjectRef last = add_shape(scene, Circle{{}, {}, 0.3f, "silver"});
    app.doc.open(app.doc.shot, {});
    update_preview(app, scene);
    REQUIRE_TRUE(app.preview.complete());
    const double traced = app.preview.trace_seconds();

    const auto frame = [&](ImVec2 mouse, bool down = false) {
        ImGui::GetIO().AddMousePosEvent(mouse.x, mouse.y);
        ImGui::GetIO().AddMouseButtonEvent(0, down);
        ImGui::NewFrame();
        draw_side_panel(app, 0, 800, 400);
        update_viewport(app, scene);
        update_preview(app, scene);
        draw_viewport(app, scene);
        ImGui::Render();
    };
    frame({});
    frame({});
    const auto& children = ImGui::FindWindowByName("panel")->DC.ChildWindows;
    REQUIRE_TRUE(!children.empty() && children[0]->DC.ChildWindows.Size >= 2);
    ImGuiWindow* objects = children[0]->DC.ChildWindows[0];
    ImGuiWindow* materials = children[0]->DC.ChildWindows[1];
    REQUIRE_TRUE(objects->ScrollMax.y > 0 && materials->ScrollMax.y > 0);
    const auto first = [](const ImGuiWindow& list) {
        return ImVec2{list.DC.CursorStartPos.x + 52, list.DC.CursorStartPos.y + 6};
    };
    frame(first(*objects));
    ASSERT_TRUE(app.linked.contains({ObjectRef::Light, "lamp", {}}));
    const ImVec2 paint = first(*materials);
    frame(paint);
    ASSERT_TRUE(app.linked.contains({ObjectRef::Shape, "disc0", {}}));
    const ImVec2 centre{300, 400};
    for (int i = 0; i < 3; ++i) frame(centre);
    ASSERT_EQ(app.pointer.hovered, last);
    ASSERT_TRUE(app.selection.empty() && app.linked.empty());
    ASSERT_EQ(objects->Scroll.y, 0);
    ASSERT_EQ(materials->Scroll.y, 0);
    frame(centre, true);
    frame(centre);
    frame(centre);
    ASSERT_TRUE(app.selection.contains(last));
    ASSERT_TRUE(objects->Scroll.y > 0 && materials->Scroll.y > 0);
    ASSERT_FALSE(app.doc.modified());
    ASSERT_EQ(app.preview.trace_seconds(), traced);

    // The first visible row is now near the bottom. Dragging it previews a target,
    // with no change until release and no change to a second selected shape.
    const ImVec2 row{materials->Pos.x + 50, materials->Pos.y + 30};
    frame(row);
    REQUIRE_TRUE(app.linked.items.size() == 1);
    const ObjectRef from = *app.linked.active();
    REQUIRE_TRUE(from != last);
    const ObjectRef other{ObjectRef::Shape, "disc0", {}};
    REQUIRE_TRUE(other != from);
    app.selection.add(other);
    const auto paint_id = shape_material_id(*shape_at(scene, from));
    const Shot before = app.doc.shot;
    frame(row, true);
    frame(centre, true);
    REQUIRE_TRUE(ImGui::GetDragDropPayload());
    ASSERT_EQ(app.pointer.hovered, last);
    ASSERT_EQ(app.doc.shot, before);
    frame(centre);
    ASSERT_EQ(shape_material_id(*shape_at(scene, last)), paint_id);
    ASSERT_EQ(material_usage_count(scene, paint_id), 2);
    ASSERT_EQ(shape_material_id(*shape_at(scene, other)), "paint0");
    REQUIRE_TRUE(app.doc.undo());
    ASSERT_EQ(app.doc.shot, before);
}
