// Editor commands with ImGui input and a headless GL context, without a window.
#include "test_harness.h"

#include "app.h"
#include "headless.h"
#include "serialize.h"
#include "widgets.h"

#include <GL/glew.h>

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>

namespace {

namespace fs = std::filesystem;

struct Editor {
    HeadlessGL gl;
    App app;

    explicit Editor(Sampling sampling = Sampling::Standard) : app(sampling) {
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
        handle_shortcuts(app);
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
    const auto escape_menu = [&](ImVec2 at, ImVec2 option) {
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
        panel(option);
        update_preview(app, app.scene());
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
        panel(option);
        panel(at);
        update_preview(app, app.scene());
        ASSERT_FALSE(styles->Active);
        ASSERT_EQ(app.preview.pixels(), warm);
        ASSERT_EQ(app.doc.shot, edited);
        panel(at, true);
        panel(at);
        panel(at);
    };
    escape_menu(style, agx);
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
    escape_menu(combo, neutral);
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
    update_preview(app, app.scene());
    REQUIRE_TRUE(app.preview.texture() && app.preview.measures().tone);
    app.scene().materials["glass"] = mat_glass(1.5f);
    for (int i = 0; i < 1025; ++i)
        app.scene().shapes.push_back(Circle{std::to_string(i), {(float)i, 0}, 0.2f, "glass"});
    const Shot edited = app.doc.shot;
    update_preview(app, app.scene());
    ASSERT_TRUE(app.message_is_error && app.message.contains("1024"));
    ASSERT_FALSE(app.preview.texture());
    ASSERT_FALSE(app.preview.measures().tone);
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
    ASSERT_TRUE(app.preview.texture());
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

    // The name was approved, but the file at that name has since been replaced.
    ask(app, Prompt::Export, path);
    ASSERT_FALSE(accept_file(app));
    REQUIRE_TRUE(accept_file(app));
    REQUIRE_TRUE(app.preview.rendering_final());
    const auto modified = fs::last_write_time(path);
    fs::rename(path, path.string() + ".old");
    std::ofstream(path) << "new export";
    fs::last_write_time(path, modified);
    while (app.preview.rendering_final()) update_preview(app, app.scene());
    ASSERT_TRUE(app.message_is_error);
    std::getline(std::ifstream(path), content);
    ASSERT_EQ(content, "new export");
    fs::remove(path.string() + ".old");
    fs::remove(path);
}

TEST(replacement_consent_does_not_follow_another_file_or_a_png_link_to_a_shot) {
    Editor editor;
    App& app = editor.app;
    const auto dir = fs::temp_directory_path() / "lpt2d_replacement";
    REQUIRE_TRUE(fs::create_directory(dir));
    const auto path = dir / "shot.json";
    REQUIRE_TRUE(app.doc.save(path));
    const Shot original = app.doc.shot;
    app.doc.shot.name = "in memory";
    ASSERT_FALSE(save_shot(app, SaveMode::Create));
    REQUIRE_TRUE(app.prompt.replace == path);
    Shot external = original;
    external.name = "on disk";
    REQUIRE_TRUE(save_shot_json(external, path));
    ASSERT_FALSE(accept_file(app));
    ASSERT_EQ(try_load_shot_json(path), external);
    ASSERT_TRUE(app.doc.modified());
    ASSERT_TRUE(!app.prompt.error.empty());

    const auto png = dir / "shot.png";
    fs::create_symlink(path, png);
    ask(app, Prompt::Export, png);
    ASSERT_FALSE(accept_file(app));
    ASSERT_FALSE(accept_file(app));
    update_preview(app, app.scene());
    ASSERT_EQ(try_load_shot_json(path), external);
    fs::remove_all(dir);
}

TEST(open_after_the_unsaved_question_reads_the_file_that_is_still_there) {
    Editor editor;
    App& app = editor.app;
    const auto dir = fs::temp_directory_path() / "lpt2d_delayed_open";
    REQUIRE_TRUE(fs::create_directory(dir));
    const auto path = dir / "other.json";
    Shot other = app.doc.shot;
    REQUIRE_TRUE(save_shot_json(other, path));
    app.doc.shot.name = "editing";
    const auto discard = [&] {
        auto then = std::move(app.prompt.then);
        app.prompt = {};
        then();
    };
    REQUIRE_TRUE(open_shot(app, path));
    fs::remove(path);
    discard();
    ASSERT_TRUE(app.doc.modified() && app.doc.path.empty());
    ASSERT_EQ(app.doc.shot.name, "editing");
    ASSERT_TRUE(app.message_is_error);
    app.doc.shot.name = "another edit";
    REQUIRE_TRUE(save_shot_json(other, path));
    REQUIRE_TRUE(open_shot(app, path));
    other.name = "updated";
    REQUIRE_TRUE(save_shot_json(other, path));
    discard();
    ASSERT_EQ(app.doc.last_saved(), other);
    ASSERT_EQ(app.doc.shot, other);
    fs::remove_all(dir);
}

TEST(switching_versions_only_continues_after_a_successful_save_or_discard) {
    Editor editor;
    App& app = editor.app;
    const auto folder = fs::temp_directory_path() / "lpt2d_switch";
    REQUIRE_TRUE(fs::create_directory(folder));
    const auto base = folder / "shot.json";
    const auto first = folder / "shot_v001.json";
    const auto second = folder / "shot_v002.json";
    REQUIRE_TRUE(app.doc.save(base));
    const Shot original = app.doc.shot;
    app.doc.shot.name = "first";
    REQUIRE_TRUE(app.doc.save_version());
    const Shot saved = app.doc.shot;
    app.doc.shot.name = "edits";
    const Shot edited = app.doc.shot;
    const auto prompt_frame = [&](ImGuiKey key, bool down) {
        ImGui::GetIO().AddKeyEvent(key, down);
        ImGui::NewFrame();
        draw_prompt(app);
        ImGui::Render();
    };
    REQUIRE_TRUE(open_shot(app, base));
    ASSERT_EQ(app.prompt.kind, Prompt::Unsaved);
    prompt_frame(ImGuiKey_Escape, true);
    prompt_frame(ImGuiKey_Escape, false);
    ASSERT_EQ(app.prompt.kind, Prompt::None);
    ASSERT_EQ(app.doc.shot, edited);
    ASSERT_EQ(app.doc.path, first);

    // A failed write stays in this question, with its continuation still pending.
    app.doc.shot.scene.shapes.push_back(Circle{"disc", {}, 1, "missing"});
    REQUIRE_TRUE(open_shot(app, base));
    prompt_frame(ImGuiKey_Enter, true);
    prompt_frame(ImGuiKey_Enter, false);
    ASSERT_EQ(app.prompt.kind, Prompt::Unsaved);
    ASSERT_FALSE(app.prompt.error.empty());
    ASSERT_EQ(app.doc.path, first);
    ASSERT_FALSE(fs::exists(second));
    prompt_frame(ImGuiKey_Escape, true);
    prompt_frame(ImGuiKey_Escape, false);
    app.doc.shot = edited;

    REQUIRE_TRUE(open_shot(app, base));
    prompt_frame(ImGuiKey_Enter, true);
    prompt_frame(ImGuiKey_Enter, false);
    ASSERT_EQ(app.prompt.kind, Prompt::None);
    ASSERT_EQ(app.doc.path, base);
    ASSERT_EQ(app.doc.shot, original);
    ASSERT_EQ(try_load_shot_json(first), saved);
    ASSERT_EQ(try_load_shot_json(second), edited);
    ASSERT_EQ(shot_versions(base).size(), (size_t)3);

    // A different version can take the same name and modification time while
    // the rename question is open. It must stay where the other writer put it.
    ask(app, Prompt::Rename, "renamed");
    app.prompt.version_file = first;
    app.prompt.confirmed = file_stamp(first);
    REQUIRE_TRUE(app.prompt.confirmed.has_value());
    // Let the modal appear, take focus and activate its text field.
    for (int i = 0; i < 3; ++i) prompt_frame(ImGuiKey_Enter, false);
    REQUIRE_TRUE(ImGui::IsAnyItemActive());
    const auto modified = fs::last_write_time(first);
    REQUIRE_TRUE(save_shot_json(original, first));
    fs::last_write_time(first, modified);
    prompt_frame(ImGuiKey_Enter, true);
    ASSERT_TRUE(app.prompt.error.contains("changed on disk"));
    ASSERT_EQ(try_load_shot_json(first), original);
    ASSERT_FALSE(fs::exists(folder / "renamed.json"));
    fs::remove_all(folder);
}

TEST(comparing_last_saved_uses_the_document_snapshot_and_never_opens_a_file) {
    Editor editor(Sampling::Weighted);
    App& app = editor.app;
    app.scene().lights.push_back(PointLight{"lamp", {-0.9f, 0}});
    app.scene().materials["paper"] = mat_diffuse(0.5f);
    app.scene().materials["paper"].fill = 1;
    app.scene().shapes.push_back(Circle{"disc", {}, 0.8f, "paper"});
    const auto path = fs::temp_directory_path() / "lpt2d_compare.json";
    REQUIRE_TRUE(app.doc.save(path));
    fs::remove(path); // last saved belongs to this session, regardless of later changes on disk
    update_preview(app, app.scene());
    const auto pixels = [](unsigned texture) {
        std::vector<uint8_t> rgb(64 * 64 * 3);
        glBindTexture(GL_TEXTURE_2D, texture);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());
        return rgb;
    };
    const auto saved = pixels(app.preview.texture());
    // The test shot must distinguish a weighted comparison from one
    // that accidentally falls back to the default sampler.
    {
        Preview standard(Sampling::Standard);
        standard.update(app.doc.shot, app.scene(), app.frame);
        REQUIRE_TRUE(standard.complete() && app.preview.complete());
        REQUIRE_TRUE(pixels(standard.texture()) != saved);
    }
    app.doc.shot.look.warmth = 1;
    update_preview(app, app.scene());
    const auto edited = pixels(app.preview.texture());
    REQUIRE_TRUE(saved != edited);
    compare_last_saved(app);
    REQUIRE_TRUE(app.comparison.active());
    app.reference.step(app.doc.shot.canvas, app.frame);
    REQUIRE_TRUE(app.reference.complete());
    ASSERT_EQ(pixels(app.reference.texture()), saved);
    ASSERT_EQ(pixels(app.preview.texture()), edited);
    // Another Shot shows the picture on disk, even when its path is the open one.
    REQUIRE_TRUE(save_shot_json(app.doc.shot, path));
    ask(app, Prompt::Compare, path);
    REQUIRE_TRUE(accept_file(app));
    app.prompt = {};
    app.reference.step(app.doc.shot.canvas, app.frame);
    ASSERT_EQ(pixels(app.reference.texture()), edited);
    fs::remove(path);
    std::string error;
    ASSERT_FALSE(compare_with(app, path.string() + ".missing", &error));
    ASSERT_FALSE(error.empty());
    ASSERT_TRUE(app.comparison.active());
    ASSERT_TRUE(app.doc.modified());
    ASSERT_EQ(app.prompt.kind, Prompt::None);

    const auto key = [&](ImGuiKey which, bool down) {
        ImGui::GetIO().AddKeyEvent(which, down);
        ImGui::NewFrame();
        handle_shortcuts(app);
        if (app.comparison.active()) update_comparison(app);
        const bool alone = reference_only();
        ImGui::Render();
        return alone;
    };
    // With the reference filling both panes, zoom at its centre must keep it centred.
    app.view.size = {800, 600};
    app.frame_area = {720, 540};
    app.comparison.view.paired = true;
    ImGui::GetIO().AddMousePosEvent(400, 300);
    ASSERT_TRUE(key(ImGuiKey_GraveAccent, true));
    ImGui::GetIO().AddMouseWheelEvent(0, 1);
    ASSERT_TRUE(key(ImGuiKey_GraveAccent, true));
    ASSERT_TRUE(app.comparison.view.zoom > 1);
    ASSERT_EQ(app.comparison.view.pan, Vec2{});
    ASSERT_FALSE(key(ImGuiKey_GraveAccent, false));
    ASSERT_TRUE(app.comparison.view.paired);
    ASSERT_TRUE(app.comparison.active());
    app.comparison.view.split = 0.1f;
    key(ImGuiKey_0, true);
    key(ImGuiKey_0, false);
    ASSERT_EQ(app.comparison.view.split, 0.5f);
    ASSERT_EQ(app.comparison.view.zoom, 1.0f);
    key(ImGuiKey_Escape, true);
    ASSERT_FALSE(app.comparison.active());
    ASSERT_TRUE(app.doc.modified());
    ASSERT_EQ(pixels(app.preview.texture()), edited);
}

TEST(escape_from_compare_menu_keeps_the_selection) {
    Editor editor;
    App& app = editor.app;
    const auto lamp = add_light(app.scene(), PointLight{});
    app.selection.set(lamp);
    const auto frame = [&](bool open, bool escape) {
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, escape);
        ImGui::NewFrame();
        if (open) ImGui::OpenPopup("compare");
        draw_compare_menu(app);
        handle_shortcuts(app);
        const bool shown = ImGui::IsPopupOpen("compare");
        ImGui::Render();
        return shown;
    };
    REQUIRE_TRUE(frame(true, false));
    frame(false, true);
    ASSERT_FALSE(frame(false, false));
    ASSERT_TRUE(app.selection.contains(lamp));
}

TEST(strip_appears_on_the_second_file_and_clicks_go_through_the_unsaved_question) {
    Editor editor;
    App& app = editor.app;
    const auto dir = fs::temp_directory_path() / "lpt2d_strip_click";
    REQUIRE_TRUE(fs::create_directory(dir));
    const auto base = dir / "blue.json";
    REQUIRE_TRUE(app.doc.save(base));
    app.strip.enabled = true;
    const auto strip_frame = [&](ImVec2 mouse = {}, bool down = false) {
        ImGui::GetIO().AddMousePosEvent(mouse.x, mouse.y);
        ImGui::GetIO().AddMouseButtonEvent(0, down);
        ImGui::NewFrame();
        app.view.size = {1000, 800};
        draw_strip(app);
        ImGui::Render();
    };
    strip_frame();
    ASSERT_EQ(app.view.size.y, 800);
    app.doc.shot.name = "first version";
    REQUIRE_TRUE(save_shot(app, SaveMode::Version));
    strip_frame();
    strip_frame();
    REQUIRE_TRUE(app.strip.live.has_value());
    ASSERT_TRUE(app.view.size.y < 800 && app.view.size.y > 720);

    // The plus tile ends the row. It writes edits and switches to the new file.
    const auto* window = ImGui::FindWindowByName("versions");
    REQUIRE_TRUE(window && window->Active);
    const ImVec2 plus{window->DC.CursorMaxPos.x - 15, window->DC.CursorMaxPos.y - 15};
    app.doc.shot.name = "second version";
    strip_frame(plus);
    strip_frame(plus, true);
    strip_frame(plus);
    const auto second = dir / "blue_v002.json";
    REQUIRE_TRUE(app.doc.path == second);
    ASSERT_EQ(try_load_shot_json(second), app.doc.shot);
    app.doc.shot.name = "still editing";
    strip_frame();
    REQUIRE_TRUE(app.strip.live.has_value());
    const ImVec2 previous{app.strip.live->min.x - 35, app.strip.live->min.y + 10};
    strip_frame(previous);
    strip_frame(previous, true);
    strip_frame(previous);
    ASSERT_EQ(app.doc.path, second);
    ASSERT_EQ(app.doc.shot.name, "still editing");
    ASSERT_EQ(app.prompt.kind, Prompt::Unsaved);
    ASSERT_TRUE(app.prompt.text.contains("blue_v001.json"));
    fs::remove_all(dir);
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
        handle_shortcuts(app);
        update_viewport(app, scene);
        app.doc.settle(ImGui::GetTime(), app.editing());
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
    frame(row, true);
    frame(centre, true);
    frame(centre, true);
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
    frame(centre, true);
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
    frame(centre);
    ASSERT_FALSE(app.doc.modified());
    ASSERT_TRUE(app.selection.contains(last) && app.selection.contains(other));
    frame(row);
    app.doc.shot.look.exposure += 1; // still settling when the drag starts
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
    const Shot dropped = app.doc.shot;
    app.doc.shot.look.exposure += 1;
    ASSERT_TRUE(app.doc.undo());
    ASSERT_EQ(app.doc.shot, dropped);
    REQUIRE_TRUE(app.doc.undo());
    ASSERT_EQ(app.doc.shot, before);
}

TEST(a_material_chosen_among_those_of_a_mixed_selection_stays_chosen) {
    Editor editor;
    App& app = editor.app;
    Scene& scene = app.scene();
    for (const char* id : {"body", "shell", "other"}) {
        scene.materials[id] = mat_diffuse(0.5f);
        app.selection.add(add_shape(scene, Circle{{}, {}, 0.3f, id}));
    }
    app.selection.items.pop_back();
    const auto shown_after = [&](const std::string& chosen) {
        app.inspected_material = chosen;
        for (int i = 0; i < 2; ++i) {
            ImGui::NewFrame();
            draw_side_panel(app, 0, 800, 400);
            ImGui::Render();
        }
        return app.material;
    };
    ASSERT_EQ(shown_after("shell"), "shell");
    ASSERT_EQ(shown_after("body"), "body");
    ASSERT_EQ(shown_after("other"), "body"); // nothing selected wears it
}

TEST(undo_during_a_drag_cannot_put_an_intermediate_position_in_history) {
    Editor editor;
    App& app = editor.app;
    app.view.size = {600, 800};
    app.view.fit(frame_bounds(app.doc.shot));
    app.scene().materials["paint"] = mat_diffuse(1);
    add_shape(app.scene(), Circle{{}, {}, 0.3f, "paint"});
    const Shot original = app.doc.shot;
    app.doc.open(original, {});
    const auto frame = [&](float x, bool down, bool undo_key = false) {
        ImGuiIO& io = ImGui::GetIO();
        io.AddMousePosEvent(x, 400);
        io.AddMouseButtonEvent(0, down);
        io.AddKeyEvent(ImGuiMod_Ctrl, undo_key);
        io.AddKeyEvent(ImGuiKey_Z, undo_key);
        ImGui::NewFrame();
        handle_shortcuts(app);
        update_viewport(app, app.scene());
        app.doc.settle(ImGui::GetTime(), app.editing());
        ImGui::Render();
    };
    frame(300, false);
    frame(300, true);
    frame(330, true);
    frame(350, true);
    REQUIRE_TRUE(app.doc.modified());
    frame(350, true, true);
    frame(370, true);
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
    frame(370, true);
    frame(370, false);
    ASSERT_EQ(app.doc.shot, original);
    ASSERT_FALSE(app.doc.redo());
    ASSERT_EQ(app.doc.shot, original);
}

TEST(browser_lists_the_typed_directory_and_keeps_the_filter_when_it_changes) {
    Editor editor;
    App& app = editor.app;
    const auto dir = fs::temp_directory_path() / "lpt2d_browse";
    REQUIRE_TRUE(fs::create_directories(dir / "actual/sub"));
    fs::create_directory_symlink(dir / "actual/sub", dir / "link");
    const auto picture = dir / "actual" / "shot.json";
    REQUIRE_TRUE(save_shot_json(app.doc.shot, picture));
    ask(app, Prompt::Open, dir / "link/../shot.json");
    const auto list = [&] {
        ImGui::NewFrame();
        draw_prompt(app);
        ImGui::Render();
    };
    list();
    ASSERT_EQ(app.prompt.files, std::vector<std::string>{"shot.json"});
    app.prompt.filter = "shot";
    const auto previous = fs::last_write_time(picture.parent_path());
    fs::rename(picture, dir / "actual/shot_v001.json");
    fs::last_write_time(picture.parent_path(), previous + std::chrono::seconds(1));
    list();
    ASSERT_EQ(app.prompt.files, std::vector<std::string>{"shot_v001.json"});
    ASSERT_EQ(app.prompt.filter, "shot");
    fs::remove_all(dir);
}

TEST(escape_closes_a_list_and_leaves_the_selection) {
    Editor editor;
    App& app = editor.app;
    app.scene().materials["glass"] = mat_glass(1.5f);
    const ObjectRef disc = add_shape(app.scene(), Circle{"disc", {}, 0.3f, "glass"});
    app.selection.set(disc);
    app.tab = PanelTab::Look;
    app.switch_tab = true;
    const auto frame = [&](ImVec2 at, bool down, bool escape = false) {
        ImGui::GetIO().AddMousePosEvent(at.x, at.y);
        ImGui::GetIO().AddMouseButtonEvent(0, down);
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, escape);
        ImGui::NewFrame();
        draw_side_panel(app, 0, 800, 400);
        handle_shortcuts(app);
        const bool open = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        ImGui::Render();
        return open;
    };
    frame({}, false);
    frame({}, false);
    const auto& children = ImGui::FindWindowByName("panel")->DC.ChildWindows;
    REQUIRE_TRUE(!children.empty());
    const ImVec2 style{children[0]->DC.CursorStartPos.x + 24, children[0]->DC.CursorStartPos.y + 12};
    frame(style, false);
    frame(style, true);
    frame(style, false);
    REQUIRE_TRUE(frame(style, false));
    ASSERT_FALSE(frame(style, false, true));
    ASSERT_TRUE(app.selection.contains(disc));
    frame(style, false);
    frame(style, false, true); // with nothing open it is the selection's
    ASSERT_TRUE(app.selection.empty());
}

TEST(what_is_no_finite_number_does_not_reach_the_shot) {
    Editor editor;
    App& app = editor.app;
    app.scene().materials["glass"] = mat_glass(1.5f);
    app.scene().shapes.push_back(Circle{"disc", {0.5f, 0}, 0.3f, "glass"});
    app.doc.open(app.doc.shot, {});
    const auto typed = [&](const char* text) {
        for (int i = 0; i < 6; ++i) {
            if (i == 3) ImGui::GetIO().AddInputCharactersUTF8(text);
            if (i >= 4) ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, i == 4);
            ImGui::NewFrame();
            if (i == 0) ImGui::SetKeyboardFocusHere();
            drag_vec2("Centre", std::get<Circle>(app.scene().shapes[0]).center);
            app.doc.settle(i, false);
            ImGui::Render();
        }
        return std::get<Circle>(app.scene().shapes[0]).center.x;
    };
    ASSERT_EQ(typed("0.25"), 0.25f);
    ASSERT_EQ(typed("inf"), 1e6f);
    ASSERT_EQ(typed("nan"), 1e6f); // as it was
    ASSERT_TRUE(validate_scene(app.scene()));
}

TEST(another_size_of_the_picture_compiles_nothing) {
    Editor editor;
    App& app = editor.app;
    app.scene().lights.push_back(PointLight{"lamp", {}});
    update_preview(app, app.scene());
    static int compiled;
    static PFNGLCOMPILESHADERPROC compile;
    compiled = 0;
    compile = glCompileShader;
    glCompileShader = [](GLuint shader) {
        ++compiled;
        compile(shader);
    };
    app.doc.shot.canvas = {128, 32};
    update_preview(app, app.scene());
    glCompileShader = compile;
    ASSERT_EQ(app.preview.width(), 128);
    ASSERT_EQ(compiled, 0);
}

TEST(a_second_renderer_compiles_nothing) {
    Editor editor;
    editor.app.scene().lights.push_back(PointLight{"lamp", {}});
    update_preview(editor.app, editor.app.scene());
    static int compiled;
    static PFNGLCOMPILESHADERPROC compile;
    compiled = 0;
    compile = glCompileShader;
    glCompileShader = [](GLuint shader) {
        ++compiled;
        compile(shader);
    };
    Renderer second;
    const bool ready = second.init();
    second.upload_scene(editor.app.scene(), frame_bounds(editor.app.doc.shot)); // chooses the tracer
    glCompileShader = compile;
    ASSERT_TRUE(ready);
    ASSERT_EQ(compiled, 0);
}

TEST(the_first_shape_of_a_new_shot_is_not_made_of_its_walls) {
    Editor editor;
    App& app = editor.app;
    new_shot(app);
    ASSERT_FALSE(app.doc.modified());
    ASSERT_TRUE(app.scene().materials.at(current_material(app)).kind == MaterialKind::Glass);
    ASSERT_TRUE(wearers(app.scene(), current_material(app)).empty());
    ASSERT_EQ(material_for(app, Circle{}), current_material(app));
    // A line cannot be of glass, and is not of the walls either.
    const std::string line = material_for(app, Segment{});
    ASSERT_TRUE(wearers(app.scene(), line).empty());
    add_shape(app.scene(), Segment{"", {}, {0.5f, 0}, line});
    ASSERT_TRUE(validate_scene(app.scene()));
    ASSERT_EQ(material_for(app, Segment{}), line);
}

TEST(saving_over_a_file_someone_else_changed_says_so) {
    Editor editor;
    App& app = editor.app;
    const auto path = fs::temp_directory_path() / "lpt2d_changed.json";
    REQUIRE_TRUE(app.doc.save(path, nullptr, SaveMode::Replace));
    app.doc.shot.look.warmth = 1;
    ASSERT_FALSE(save_shot(app, SaveMode::Create));
    ASSERT_EQ(app.prompt.replace, path.string());
    ASSERT_FALSE(app.prompt.changed_on_disk);
    Shot theirs = app.doc.last_saved();
    theirs.look.glow = 0.5f;
    REQUIRE_TRUE(save_shot_json(theirs, path));
    ASSERT_FALSE(save_shot(app, SaveMode::Create));
    ASSERT_TRUE(app.prompt.changed_on_disk);
    unless_modified(app, "leaving", [] {});
    ASSERT_TRUE(app.prompt.changed_on_disk);
    ASSERT_EQ(try_load_shot_json(path), theirs);
    fs::remove(path);
}

// What a material keeps for the other kinds is in memory only: a file without it is not another's work.
TEST(a_file_that_says_the_same_has_not_changed_on_disk) {
    Editor editor;
    App& app = editor.app;
    app.scene().materials["was glass"] = mat_glass(1.7f, 0.0f, 0.5f);
    app.scene().materials["was glass"].kind = MaterialKind::Diffuse;
    const auto path = fs::temp_directory_path() / "lpt2d_same.json";
    REQUIRE_TRUE(app.doc.save(path, nullptr, SaveMode::Replace));
    app.doc.shot.look.warmth = 1;
    ASSERT_FALSE(save_shot(app, SaveMode::Create));
    ASSERT_EQ(app.prompt.replace, path.string());
    ASSERT_FALSE(app.prompt.changed_on_disk);
    fs::remove(path);
}

TEST(a_copy_is_one_step_with_its_move_and_none_when_it_is_given_up) {
    Editor editor;
    App& app = editor.app;
    app.view.size = {600, 800};
    app.view.fit(frame_bounds(app.doc.shot));
    app.scene().materials["paint"] = mat_diffuse(1);
    app.selection.set(add_shape(app.scene(), Circle{{}, {}, 0.3f, "paint"}));
    const Shot one = app.doc.shot;
    app.doc.open(one, {});
    const auto frame = [&](float x, ImGuiKey key = ImGuiKey_None) {
        ImGuiIO& io = ImGui::GetIO();
        io.AddMousePosEvent(x, 400);
        if (key != ImGuiKey_None) io.AddKeyEvent(key, true);
        ImGui::NewFrame();
        update_viewport(app, app.scene());
        app.doc.settle(ImGui::GetTime(), app.editing());
        ImGui::Render();
        if (key != ImGuiKey_None) io.AddKeyEvent(key, false);
    };
    app.doc.shot.name = "undone"; // a step that can be redone, before and after
    app.doc.commit();
    app.doc.undo();
    frame(300);
    duplicate_selection(app);
    ASSERT_EQ(app.scene().shapes.size(), (size_t)2);
    frame(330);
    frame(330, ImGuiKey_Escape);
    ASSERT_EQ(app.doc.shot, one);
    ASSERT_FALSE(app.doc.can_undo());
    ASSERT_TRUE(app.doc.can_redo());

    app.selection.set(ObjectRef{ObjectRef::Shape, shape_id(app.scene().shapes[0]), {}});
    frame(300);
    duplicate_selection(app);
    frame(340);
    frame(340, ImGuiKey_Enter);
    REQUIRE_TRUE(app.scene().shapes.size() == 2 && app.pointer.action == Pointer::Idle);
    app.doc.commit();
    REQUIRE_TRUE(app.doc.undo());
    ASSERT_EQ(app.doc.shot, one);
    ASSERT_FALSE(app.doc.can_undo());
}

TEST(light_shares_hold_for_the_rays_they_were_measured_with) {
    Editor editor;
    App& app = editor.app;
    app.shares_of = app.doc.shot;
    app.frame = 1;
    ASSERT_TRUE(shares_hold(app)); // every frame has the same rays
    app.doc.shot.trace.seed_mode = SeedMode::Decorrelated;
    ASSERT_FALSE(shares_hold(app));
    app.shares_of = app.doc.shot;
    ASSERT_FALSE(shares_hold(app));
    app.shares_frame = 1;
    ASSERT_TRUE(shares_hold(app));
    app.doc.shot.look.warmth = 1; // seen, not traced
    ASSERT_TRUE(shares_hold(app));
    app.doc.shot.trace.denoise = true; // measured without it
    ASSERT_TRUE(shares_hold(app));
}
