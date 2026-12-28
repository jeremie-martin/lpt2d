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

    // Try a style first, then a whole preset.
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
    const ImVec2 style{top.x + 24, top.y + 12};
    panel(style);
    panel(style, true);
    panel(style);
    panel(style);
    const ImGuiWindow* styles = ImGui::FindWindowByName("##Combo_00");
    REQUIRE_TRUE(styles && styles->Active);
    const ImVec2 start = styles->DC.CursorStartPos;
    const ImVec2 agx{start.x + 15, start.y + 5 + ImGui::GetTextLineHeight() + ImGui::GetTextLineHeightWithSpacing()};
    panel(agx);
    update_preview(app, app.scene());
    const auto soft = app.preview.pixels();
    ASSERT_TRUE(soft != warm && soft != saved);
    ASSERT_EQ(app.doc.shot, edited);
    panel(style);
    update_preview(app, app.scene());
    ASSERT_EQ(app.preview.pixels(), warm);
    panel(agx);
    panel(agx, true);
    panel(agx);
    update_preview(app, app.scene());
    ASSERT_EQ(app.preview.pixels(), soft);
    Shot styled = edited;
    styled.look.style = FilmStyle::AgX;
    ASSERT_EQ(app.doc.shot, styled);
    REQUIRE_TRUE(app.doc.undo());
    ASSERT_EQ(app.doc.shot, edited);

    const ImVec2 combo{style.x, style.y + ImGui::GetFrameHeightWithSpacing()};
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
