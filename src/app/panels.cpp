// The tools, the side panel (the scene's objects, the shot's settings, the
// look), the status bar, the statistics window and the questions the editor asks.

#include "app.h"

#include "widgets.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <system_error>
#include <utility>
#include <variant>

namespace {

// ─── Scene tab ──────────────────────────────────────────────────────────

// ─── Tools ──────────────────────────────────────────────────────────────

// A tool's picture, about 18 pixels across around `c`.
void tool_icon(ImDrawList* dl, Tool tool, ImVec2 c, float s, ImU32 col) {
    const float t = 1.5f * s;
    const auto at = [&](float x, float y) { return ImVec2(c.x + x * s, c.y + y * s); };
    const auto dot = [&](float x, float y) { dl->AddCircleFilled(at(x, y), 2.0f * s, col); };
    switch (tool) {
    case Tool::Select: {
        const ImVec2 arrow[] = {at(-5, -8), at(-5, 6), at(-1.5f, 2.5f), at(1.5f, 8.5f), at(3.8f, 7.4f), at(1, 1.8f), at(5.5f, 1.8f)};
        dl->AddPolyline(arrow, 7, col, ImDrawFlags_Closed, t);
        break;
    }
    case Tool::Erase:
        dl->AddLine(at(-6, -6), at(6, 6), col, 2.0f * s);
        dl->AddLine(at(-6, 6), at(6, -6), col, 2.0f * s);
        break;
    case Tool::Measure:
        dl->AddLine(at(-8, 5), at(8, -5), col, t);
        dl->AddLine(at(-9.5f, 2), at(-6.5f, 8), col, t);
        dl->AddLine(at(6.5f, -8), at(9.5f, -2), col, t);
        break;
    case Tool::Circle: dl->AddCircle(c, 7.5f * s, col, 0, t); break;
    case Tool::Ellipse: dl->AddEllipse(c, {8.5f * s, 5.0f * s}, col, 0.0f, 0, t); break;
    case Tool::Polygon: dl->AddNgon(at(0, 0.5f), 8.0f * s, col, 5, t); break;
    case Tool::Segment:
        dl->AddLine(at(-7, 6), at(7, -6), col, t);
        dot(-7, 6);
        dot(7, -6);
        break;
    case Tool::Arc:
        dl->PathArcTo(at(0, 4), 8.0f * s, PI, TWO_PI);
        dl->PathStroke(col, ImDrawFlags_None, t);
        break;
    case Tool::Bezier:
        dl->AddBezierQuadratic(at(-8, 6), at(0, -12), at(8, 6), col, t);
        dot(-8, 6);
        dot(8, 6);
        break;
    case Tool::Path: dl->AddBezierCubic(at(-8, 5), at(-2, -14), at(2, 14), at(8, -5), col, t); break;
    case Tool::PointLight:
        dl->AddCircleFilled(c, 3.0f * s, col);
        for (int i = 0; i < 8; ++i) {
            const float a = TWO_PI * (float)i / 8.0f;
            dl->AddLine(at(5.5f * std::cos(a), 5.5f * std::sin(a)), at(8.5f * std::cos(a), 8.5f * std::sin(a)), col, t);
        }
        break;
    case Tool::SegmentLight:
        dl->AddLine(at(-7, 0), at(7, 0), col, 2.5f * s);
        for (float x : {-5.0f, 0.0f, 5.0f}) {
            dl->AddLine(at(x, -3.5f), at(x, -7.5f), col, t);
            dl->AddLine(at(x, 3.5f), at(x, 7.5f), col, t);
        }
        break;
    case Tool::ProjectorLight:
        dl->AddCircleFilled(at(-7, 0), 3.0f * s, col);
        dl->AddLine(at(-4, -1.5f), at(8, -6.5f), col, t);
        dl->AddLine(at(-4, 1.5f), at(8, 6.5f), col, t);
        break;
    }
}

void object_row(App& app, const ObjectRef& ref, const char* kind, bool is_light) {
    ImGui::PushID(ref.id.c_str());
    bool shown = app.visibility.shows(ref.id);
    if (ImGui::Checkbox("##shown", &shown)) app.visibility.toggle(ref.id);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("Shown in the preview. Hidden objects are still saved and exported.");
    ImGui::SameLine();
    if (is_light) {
        const bool solo = app.visibility.solo && *app.visibility.solo == ref;
        if (solo) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_SliderGrab));
        if (ImGui::SmallButton("S")) app.visibility.solo = solo ? std::nullopt : std::optional<ObjectRef>(ref);
        if (solo) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("Solo: preview this light alone");
        ImGui::SameLine();
    }
    const bool selected = app.selection.contains(ref);
    const std::string label = ref.id + "  (" + kind + ")";
    // A light's share of the frame's light, once measured: a bar behind its row, and the figure.
    const auto share = std::find_if(app.shares.begin(), app.shares.end(), [&](const LightShare& s) { return s.light == ref; });
    if (is_light && share != app.shares.end()) {
        const ImVec2 from = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        ImGui::GetWindowDrawList()->AddRectFilled(from, {from.x + width * share->share, from.y + ImGui::GetTextLineHeight()}, IM_COL32(255, 210, 60, 45));
        char text[16];
        std::snprintf(text, sizeof text, "%.0f %%", 100.0f * share->share);
        ImGui::GetWindowDrawList()->AddText({from.x + width - ImGui::CalcTextSize(text).x - 4 * app.dpi, from.y}, IM_COL32(255, 220, 120, 255), text);
    }
    if (ImGui::Selectable(label.c_str(), selected, ImGuiSelectableFlags_AllowDoubleClick)) {
        const ImGuiIO& io = ImGui::GetIO();
        // Members and top-level objects are not selected together: a selection lives in one group, or in none.
        const std::string& group = ref.kind == ObjectRef::Group ? std::string() : ref.group;
        if (group != app.editing_group) {
            app.editing_group = group;
            app.selection.clear();
        }
        app.selection.click(ref, io.KeyShift || io.KeyCtrl);
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) fit_selection(app);
    }
    ImGui::PopID();
}

void object_list(App& app) {
    const Scene& scene = app.scene();
    if (scene.shapes.empty() && scene.lights.empty() && scene.groups.empty()) {
        ImGui::TextDisabled("The scene is empty. Add a shape or a light.");
        return;
    }
    // Rows are collected first: clicking one may change the selection, never the scene.
    for (const Light& l : scene.lights) object_row(app, {ObjectRef::Light, light_id(l), {}}, light_type_name(l).c_str(), true);
    for (const Shape& s : scene.shapes) object_row(app, {ObjectRef::Shape, shape_id(s), {}}, shape_type_name(s).c_str(), false);
    for (const Group& g : scene.groups) {
        object_row(app, {ObjectRef::Group, g.id, {}}, "group", false);
        ImGui::Indent();
        for (const Light& l : g.lights) object_row(app, {ObjectRef::Light, light_id(l), g.id}, light_type_name(l).c_str(), true);
        for (const Shape& s : g.shapes) object_row(app, {ObjectRef::Shape, shape_id(s), g.id}, shape_type_name(s).c_str(), false);
        ImGui::Unindent();
    }
}

void scene_tab(App& app) {
    section("Objects");
    ImGui::BeginChild("objects", {0, 240 * app.dpi}, ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY);
    object_list(app);
    ImGui::EndChild();
    const bool has_light = !app.scene().lights.empty() || std::any_of(app.scene().groups.begin(), app.scene().groups.end(),
                                                                      [](const Group& g) { return !g.lights.empty(); });
    ImGui::BeginDisabled(!has_light);
    if (ImGui::Button(app.shares.empty() ? "Measure light shares" : "Measure again")) measure_light_shares(app);
    ImGui::EndDisabled();
    hint("How much of the light in the frame each light gives, measured on the light itself, before the look, with a "
         "short render of each light alone. Shown on the lights' rows until the shot changes.");
    if (const auto surfaces = std::find_if(app.shares.begin(), app.shares.end(), [](const LightShare& s) { return !s.light; });
        surfaces != app.shares.end()) {
        ImGui::SameLine();
        ImGui::TextDisabled("Shining surfaces: %.0f %%", 100.0f * surfaces->share);
    }
    draw_properties(app);
    draw_materials(app);
}

// ─── Shot tab ───────────────────────────────────────────────────────────

enum class CameraMode { Auto, Bounds, CenterWidth };

CameraMode camera_mode(const Camera2D& camera) {
    return camera.bounds ? CameraMode::Bounds : camera.width ? CameraMode::CenterWidth : CameraMode::Auto;
}

// Author the camera in `mode`, showing `frame`.
void set_camera(Camera2D& camera, CameraMode mode, const Bounds& frame) {
    camera = {};
    if (mode == CameraMode::Bounds) camera.bounds = frame;
    if (mode == CameraMode::CenterWidth) {
        camera.center = (frame.min + frame.max) * 0.5f;
        camera.width = frame.max.x - frame.min.x;
    }
}

void shot_tab(App& app) {
    Shot& shot = app.doc.shot;

    section("Shot");
    input_text("Name", shot.name);
    ImGui::TextDisabled("%s", app.doc.path.empty() ? "Not saved to a file yet" : app.doc.path.c_str());

    section("Canvas");
    int size[2] = {shot.canvas.width, shot.canvas.height};
    if (ImGui::InputInt2("Size", size)) {
        shot.canvas.width = std::clamp(size[0], 16, 16384);
        shot.canvas.height = std::clamp(size[1], 16, 16384);
    }
    struct { const char* name; int w, h; } const sizes[] = {{"1280 x 720", 1280, 720}, {"1920 x 1080", 1920, 1080}, {"3840 x 2160", 3840, 2160},
                                                              {"1080 x 1080", 1080, 1080}, {"1080 x 1920", 1080, 1920}};
    if (ImGui::BeginCombo("Standard sizes", "Choose...")) {
        for (const auto& s : sizes)
            if (ImGui::Selectable(s.name)) shot.canvas = {s.w, s.h};
        ImGui::EndCombo();
    }

    section("Camera");
    CameraMode mode = camera_mode(shot.camera);
    const char* const modes[] = {"Automatic (fits the scene)", "Bounds", "Centre and width"};
    if (combo_enum("Framing", mode, modes, 3)) set_camera(shot.camera, mode, frame_bounds(shot));
    if (mode == CameraMode::Bounds) {
        Bounds& b = *shot.camera.bounds;
        drag_vec2("Min", b.min);
        drag_vec2("Max", b.max);
        b.max = {std::max(b.max.x, b.min.x + 1e-3f), std::max(b.max.y, b.min.y + 1e-3f)};
        const float aspect = (b.max.x - b.min.x) / (b.max.y - b.min.y);
        if (std::abs(aspect / shot.canvas.aspect() - 1.0f) > 1e-3f) {
            ImGui::TextWrapped("These bounds are not the canvas's shape: the frame shows them whole, with more of the scene beside them.");
            if (ImGui::Button("Make them the frame")) shot.camera.bounds = frame_bounds(shot);
        }
    } else if (mode == CameraMode::CenterWidth) {
        Vec2 center = shot.camera.center.value_or(Vec2{0, 0});
        if (drag_vec2("Centre", center)) shot.camera.center = center;
        float width = *shot.camera.width;
        if (ImGui::DragFloat("Width", &width, 0.005f, 1e-3f, 1e6f, "%.4f", ImGuiSliderFlags_AlwaysClamp)) shot.camera.width = width;
    } else {
        const Bounds b = camera_bounds(shot);
        ImGui::TextDisabled("Now [%.3f, %.3f] to [%.3f, %.3f]", b.min.x, b.min.y, b.max.x, b.max.y);
    }
    ImGui::BeginDisabled(!app.free_view);
    if (ImGui::Button("Frame what the viewport shows")) {
        // The largest rectangle of the canvas's shape inside the viewport.
        const Bounds seen = app.view.visible();
        const Vec2 mid = (seen.min + seen.max) * 0.5f;
        const float width = std::min(seen.max.x - seen.min.x, (seen.max.y - seen.min.y) * shot.canvas.aspect());
        const Vec2 half{0.5f * width, 0.5f * width / shot.canvas.aspect()};
        set_camera(shot.camera, mode == CameraMode::Auto ? CameraMode::Bounds : mode, {mid - half, mid + half});
        show_frame(app);
    }
    ImGui::EndDisabled();
    hint("Look around in a free view (wheel, right drag), then make what it shows the shot's frame. "
         "The frame can also be dragged by its corners and by its label.");

    section("Trace");
    drag_count("Rays", shot.trace.rays, 1, 1'000'000'000'000);
    hint("Rays traced for the frame. The preview traces them a step at a time and stops when it has them all.");
    ImGui::DragInt("Batch", &shot.trace.batch, 1000.0f, 1000, 4'000'000, "%d", ImGuiSliderFlags_AlwaysClamp);
    hint("Rays per GPU dispatch in a final render (CLI, Python, Export). It does not change which rays are traced. "
         "The preview sizes its own steps to stay responsive.");
    ImGui::SliderInt("Depth", &shot.trace.depth, 1, 64, "%d", ImGuiSliderFlags_AlwaysClamp);
    hint("How many surfaces a ray may meet.");
    ImGui::DragFloat("Intensity", &shot.trace.intensity, 0.01f, 0.0f, 1000.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
    const char* const seeds[] = {"Deterministic", "Decorrelated"};
    combo_enum("Seed", shot.trace.seed_mode, seeds, 2);
    hint("Deterministic: every frame uses the same random numbers. Decorrelated: each frame number has its own.");

    section("Preview (not saved)");
    ImGui::InputInt("Frame number", &app.frame);
    app.frame = std::max(app.frame, 0);
    hint("The frame the shot is rendered as: it seeds a decorrelated trace. Exports use it too.");
    const char* const scales[] = {"Full size", "1/2", "1/4"};
    int scale = app.options.preview.divisor == 4 ? 2 : app.options.preview.divisor == 2 ? 1 : 0;
    if (ImGui::Combo("Preview size", &scale, scales, 3)) app.options.preview.divisor = 1 << scale;
    ImGui::Checkbox("Coarser while the shot is changing", &app.options.preview.coarse_while_changing);
    hint("While something is dragged the frame starts again at every step, and the image is rendered with about half "
         "a million pixels so that it keeps up. When the changes stop it is rendered at its size.");
    ImGui::Checkbox("Pause", &app.options.preview.paused);
}

// ─── Look tab ───────────────────────────────────────────────────────────

// The presets as their files are now.
void read_presets(App& app) {
    app.presets.clear();
    for (const LookPreset& preset : look_presets()) {
        std::string error;
        std::optional<Look> look = load_look(preset.path, &error);
        app.presets.push_back({preset.name, std::move(look), std::move(error)});
    }
}

// Pick a preset from a list that tries each on as the pointer passes over it.
void preset_picker(App& app) {
    Look& look = app.doc.shot.look;
    static bool read = false; // once, to name the look the shot arrives with
    if (!std::exchange(read, true)) read_presets(app);
    const Look& mine = app.look_before ? *app.look_before : look;
    const auto current = std::find_if(app.presets.begin(), app.presets.end(), [&](const App::Preset& p) { return p.look && *p.look == mine; });
    if (!ImGui::BeginCombo("Preset", current != app.presets.end() ? current->name.c_str() : "Custom", ImGuiComboFlags_HeightLarge)) {
        if (app.look_before) look = *std::exchange(app.look_before, std::nullopt); // the list was left without choosing
        return;
    }
    if (ImGui::IsWindowAppearing()) {
        read_presets(app);
        app.look_before = look;
    }
    const App::Preset* tried = nullptr;
    const App::Preset* chosen = nullptr;
    for (const App::Preset& preset : app.presets) {
        if (!preset.look) {
            ImGui::TextColored(color::error, "%s: not a look", preset.name.c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", preset.error.c_str());
            continue;
        }
        if (ImGui::Selectable(preset.name.c_str(), app.look_before && *preset.look == *app.look_before)) chosen = &preset;
        if (ImGui::IsItemHovered()) tried = &preset;
    }
    if (app.presets.empty()) ImGui::TextDisabled("No presets in %s", looks_directory().c_str());
    if (chosen) {
        app.look_before.reset();
        apply_look(app, *chosen->look, chosen->name);
    } else if (app.look_before) {
        look = tried ? *tried->look : *app.look_before;
    }
    ImGui::EndCombo();
}

void look_tab(App& app) {
    Look& look = app.doc.shot.look;

    ImGui::Spacing();
    preset_picker(app);
    hint("A preset is a whole look, kept as a file. Pass over the list to try them on the image; choosing one "
         "replaces the shot's look, and can be undone.");
    if (ImGui::Button("Save as preset...")) {
        const auto current = std::find_if(app.presets.begin(), app.presets.end(), [&](const App::Preset& p) { return p.look && *p.look == look; });
        ask(app, Prompt::SavePreset, current != app.presets.end() ? current->name : std::string());
    }
    ImGui::SameLine();
    if (ImGui::Button("Reset")) apply_look(app, Look{}, "reset");

    section("Brightness");
    const char* const normalizes[] = {"Brightest pixel", "Rays traced", "Fixed reference", "None"};
    combo_enum("Normalise by", look.normalize, normalizes, 4);
    if (look.normalize == NormalizeMode::Max) {
        ImGui::SliderFloat("Percentile", &look.normalize_pct, 0.9f, 1.0f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
        hint("1 divides by the brightest pixel; 0.99 by the pixel brighter than 99% of them. The image's brightness then "
             "depends on its content: use a fixed reference to keep it steady across the frames of an animation.");
        ImGui::BeginDisabled(app.free_view);
        if (ImGui::Button("Fix at the current value")) {
            if (const float reference = app.preview.fixed_reference(); reference > 0.0f) {
                look.normalize = NormalizeMode::Fixed;
                look.normalize_ref = reference;
            } else {
                say(app, "Nothing has been traced yet");
            }
        }
        ImGui::EndDisabled();
        hint("Switches to a fixed reference that shows this frame, finished, as it is shown now with percentile 1. "
             "It is measured on the frame: in a free view, press 0 first.");
    } else if (look.normalize == NormalizeMode::Fixed) {
        ImGui::DragFloat("Reference", &look.normalize_ref, std::max(look.normalize_ref * 0.01f, 1e-3f), 0.0f, 1e12f, "%.4g", ImGuiSliderFlags_AlwaysClamp);
        hint("The light is divided by this. Light is per ray and per world unit, so the reference holds at any ray count and image size.");
        ImGui::BeginDisabled(app.free_view);
        if (ImGui::Button("Capture from this frame")) {
            if (const float reference = app.preview.fixed_reference(); reference > 0.0f) look.normalize_ref = reference;
            else say(app, "Nothing has been traced yet");
        }
        ImGui::EndDisabled();
        hint("Sets the reference from the brightest pixel of the frame in the preview, as normalising by it would. "
             "It is measured on the frame: in a free view, press 0 first.");
    }
    ImGui::SliderFloat("Exposure", &look.exposure, -15.0f, 15.0f, "%.2f stops");
    ImGui::SliderFloat("Ambient", &look.ambient, 0.0f, 1.0f, "%.3f");

    section("Tone");
    const char* const tonemaps[] = {"None", "Reinhard", "Reinhard extended", "ACES", "Logarithmic"};
    combo_enum("Tone map", look.tonemap, tonemaps, 5);
    ImGui::SliderFloat("White point", &look.white_point, 0.01f, 10.0f, "%.3f", ImGuiSliderFlags_Logarithmic);
    ImGui::SliderFloat("Contrast", &look.contrast, 0.1f, 3.0f, "%.2f");
    ImGui::SliderFloat("Gamma", &look.gamma, 0.2f, 4.0f, "%.2f");
    ImGui::SliderFloat("Highlights", &look.highlights, -1.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Shadows", &look.shadows, -1.0f, 1.0f, "%.2f");

    section("Colour");
    ImGui::SliderFloat("Saturation", &look.saturation, 0.0f, 3.0f, "%.2f");
    ImGui::SliderFloat("Temperature", &look.temperature, -1.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Hue shift", &look.hue_shift, -180.0f, 180.0f, "%.0f deg");
    ImGui::ColorEdit3("Background", look.background, ImGuiColorEditFlags_Float);
    hint("Linear RGB, shown where no light arrives.");

    section("Finish");
    ImGui::SliderFloat("Opacity", &look.opacity, 0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Vignette", &look.vignette, 0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Vignette radius", &look.vignette_radius, 0.1f, 1.5f, "%.2f");
    ImGui::SliderFloat("Chromatic aberration", &look.chromatic_aberration, 0.0f, 0.02f, "%.4f");
    ImGui::SliderFloat("Grain", &look.grain, 0.0f, 1.0f, "%.3f");
    ImGui::InputInt("Grain seed", &look.grain_seed);

    section("Compare");
    if (ImGui::Button("Hold this image")) app.preview.hold();
    ImGui::SameLine();
    ImGui::BeginDisabled(app.preview.held_texture() == 0);
    ImGui::Checkbox("Show the held image", &app.options.show_held);
    ImGui::EndDisabled();
}

// The directory the typed path is in, to pick from: its directories, and its files of the kind wanted.
// A click fills the path in; a double click on a file accepts it, which is what this returns.
bool browse(App& app, Prompt& prompt, const char* extension) {
    namespace fs = std::filesystem;
    std::error_code failed;
    const fs::path typed(prompt.text);
    fs::path directory = prompt.text.empty() || prompt.text.back() == '/' || fs::is_directory(typed, failed) ? typed : typed.parent_path();
    if (directory.empty()) directory = ".";
    if (prompt.listed != directory.string() || ImGui::IsWindowAppearing()) {
        prompt.listed = directory.string();
        prompt.directories.clear();
        prompt.files.clear();
        for (fs::directory_iterator it(directory, failed), end; !failed && it != end; it.increment(failed)) {
            const std::string name = it->path().filename().string();
            if (name.starts_with('.')) continue;
            if (it->is_directory(failed)) prompt.directories.push_back(name);
            else if (it->path().extension() == extension) prompt.files.push_back(name);
        }
        std::sort(prompt.directories.begin(), prompt.directories.end());
        std::sort(prompt.files.begin(), prompt.files.end());
    }
    bool accepted = false;
    ImGui::BeginChild("files", {560 * app.dpi, 230 * app.dpi}, ImGuiChildFlags_Borders);
    std::string go;
    if (ImGui::Selectable("../", false, ImGuiSelectableFlags_NoAutoClosePopups)) go = (fs::absolute(directory, failed) / "..").lexically_normal().string() + "/";
    for (const std::string& name : prompt.directories)
        if (ImGui::Selectable((name + "/").c_str(), false, ImGuiSelectableFlags_NoAutoClosePopups)) go = (directory / name).string() + "/";
    for (const std::string& name : prompt.files) {
        const std::string path = (directory / name).string();
        if (ImGui::Selectable(name.c_str(), path == prompt.text, ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_NoAutoClosePopups)) {
            go = path;
            accepted = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
        }
    }
    if (prompt.directories.empty() && prompt.files.empty()) ImGui::TextDisabled("No %s files here", extension);
    ImGui::EndChild();
    if (!go.empty()) prompt.text = go;
    return accepted;
}

std::string lower(std::string text) {
    for (char& c : text) c = (char)std::tolower((unsigned char)c);
    return text;
}

void stat(const char* name, const char* format, float value) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(name);
    ImGui::TableNextColumn();
    ImGui::Text(format, value);
}

} // namespace

void draw_tool_bar(App& app, float top, float bottom, float width) {
    const float pad = std::floor(5 * app.dpi), side = width - 2 * pad;
    ImGui::SetNextWindowPos({0, top});
    ImGui::SetNextWindowSize({width, bottom - top});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {pad, pad});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, 3 * app.dpi});
    ImGui::Begin("tools", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    for (int i = 0; i < kToolCount; ++i) {
        const Tool tool = (Tool)i;
        if (tool == Tool::Circle || tool == Tool::PointLight) { // the tools that add shapes, then lights
            ImGui::Dummy({side, 3 * app.dpi});
            ImGui::Separator();
            ImGui::Dummy({side, 3 * app.dpi});
        }
        ImGui::PushID(i);
        const bool on = app.tool == tool;
        ImGui::PushStyleColor(ImGuiCol_Button, on ? ImGui::GetStyleColorVec4(ImGuiCol_SliderGrab) : ImVec4(0, 0, 0, 0));
        if (ImGui::Button("##tool", {side, side})) set_tool(app, tool);
        ImGui::PopStyleColor();
        const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
        const bool is_light = tool >= Tool::PointLight;
        tool_icon(ImGui::GetWindowDrawList(), tool, {0.5f * (min.x + max.x), 0.5f * (min.y + max.y)}, app.dpi,
                  on ? IM_COL32(255, 255, 255, 255) : is_light ? IM_COL32(255, 215, 100, 235) : IM_COL32(205, 210, 222, 235));
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::BeginTooltip();
            if (*tool_keys(tool)) ImGui::Text("%s  (%s)", tool_name(tool), tool_keys(tool));
            else ImGui::Text(adds_object(tool) ? "Add a %s" : "%s", adds_object(tool) ? lower(tool_name(tool)).c_str() : tool_name(tool));
            ImGui::TextDisabled("%s", tool_hint(tool));
            ImGui::EndTooltip();
        }
        ImGui::PopID();
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

void draw_side_panel(App& app, float top, float bottom, float width) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({display.x - width, top});
    ImGui::SetNextWindowSize({width, bottom - top});
    ImGui::Begin("panel", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar |
                                   ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PushItemWidth(-130 * app.dpi);
    if (ImGui::BeginTabBar("tabs")) {
        const auto tab = [&](const char* name, PanelTab which, void (*draw)(App&)) {
            const ImGuiTabItemFlags flags = app.switch_tab && app.tab == which ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
            if (ImGui::BeginTabItem(name, nullptr, flags)) {
                if (!app.switch_tab) app.tab = which;
                ImGui::BeginChild("content");
                ImGui::PushItemWidth(-130 * app.dpi);
                draw(app);
                ImGui::PopItemWidth();
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
        };
        tab("Scene", PanelTab::Scene, scene_tab);
        tab("Shot", PanelTab::Shot, shot_tab);
        tab("Look", PanelTab::Look, look_tab);
        app.switch_tab = false;
        ImGui::EndTabBar();
    }
    ImGui::PopItemWidth();
    ImGui::End();
}

void draw_status_bar(App& app, float height) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({0, display.y - height});
    ImGui::SetNextWindowSize({display.x, height});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {10 * app.dpi, 3 * app.dpi});
    ImGui::Begin("status", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    const Preview& preview = app.preview;
    const int64_t rays = preview.rays(), of = preview.rays_of_frame();
    const float fraction = of > 0 ? std::min(1.0f, (float)((double)rays / (double)of)) : 1.0f;

    // What the image is, how far it has got, what it cost.
    if (preview.rendering_final()) ImGui::TextColored(color::warning, "Exporting");
    else if (app.free_view) ImGui::TextColored(color::guide_text, "Free view");
    else ImGui::TextUnformatted("Frame");
    ImGui::SameLine();
    ImGui::TextDisabled("%d x %d%s", preview.width(), preview.height(), preview.reduced() ? " (reduced)" : "");
    ImGui::SameLine(0, 14 * app.dpi);
    char text[96];
    std::snprintf(text, sizeof text, "%s / %s rays", short_count(rays).c_str(), short_count(of).c_str());
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, fraction < 1.0f ? ImVec4(0.31f, 0.53f, 0.86f, 0.75f) : ImVec4(0.25f, 0.42f, 0.36f, 0.8f));
    ImGui::ProgressBar(preview.rendering_final() ? preview.final_progress() : fraction, {230 * app.dpi, ImGui::GetTextLineHeight() + 2 * app.dpi}, text);
    ImGui::PopStyleColor();
    ImGui::SameLine(0, 14 * app.dpi);
    if (app.options.preview.paused && !preview.complete()) ImGui::TextColored(color::warning, "paused");
    else if (preview.complete()) ImGui::TextDisabled("done in %.1f s", preview.trace_seconds());
    else if (preview.trace_seconds() > 0.0) ImGui::TextDisabled("%.1f M rays/s", (double)rays * 1e-6 / preview.trace_seconds());
    if (!preview.uses_line_space() && preview.width() > 0) {
        ImGui::SameLine(0, 14 * app.dpi);
        ImGui::TextColored(color::warning, "quads");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("This GPU cannot hold line space at this size: rays are drawn as blended quads, slower and slightly softer.");
    }

    // On the right: where the pointer is in the world, or what the editor has to say.
    std::string right;
    const bool speaking = !app.message.empty() && ImGui::GetTime() - app.message_at < 6.0;
    if (speaking) {
        right = app.message;
    } else if (const Vec2 mouse = vec(ImGui::GetMousePos()); app.view.contains(mouse)) {
        const Vec2 world = app.view.to_world(mouse);
        std::snprintf(text, sizeof text, "x %.3f   y %.3f     %.0f px per unit", world.x, world.y, app.view.camera.zoom);
        right = text;
    }
    if (!right.empty()) {
        const float width = ImGui::CalcTextSize(right.c_str()).x;
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), display.x - width - 14 * app.dpi));
        if (speaking && app.message_is_error) ImGui::TextColored(color::error, "%s", right.c_str());
        else if (speaking) ImGui::TextUnformatted(right.c_str());
        else ImGui::TextDisabled("%s", right.c_str());
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

void draw_stats_window(App& app) {
    if (!app.options.stats) return;
    ImGui::SetNextWindowSize({380 * app.dpi, 520 * app.dpi}, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos({app.view.origin.x + 16 * app.dpi, app.view.origin.y + 60 * app.dpi}, ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Statistics", &app.options.stats)) {
        const FrameAnalysis& a = app.preview.analysis();
        if (app.free_view) ImGui::TextColored(color::warning, "Of the free view as shown, 8-bit, after the look. 0: the frame's.");
        else ImGui::TextDisabled("Of the frame as shown, 8-bit, after the look.");
        std::array<float, kLumaBins> histogram;
        float most = 1.0f;
        // The ends hold the black background and the clipped pixels, and would flatten everything between.
        for (int i = 0; i < kLumaBins; ++i) {
            histogram[i] = (float)a.debug.luma_histogram[i];
            if (i > 0 && i < kLumaBins - 1) most = std::max(most, histogram[i]);
        }
        ImGui::PlotHistogram("##luma", histogram.data(), kLumaBins, 0, "luminance", 0.0f, most, {-1, 90 * app.dpi});
        if (ImGui::BeginTable("stats", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            stat("Mean luminance", "%.3f", a.image.mean_luma);
            stat("Median", "%.3f", a.image.median_luma);
            stat("5th percentile", "%.3f", a.image.p05_luma);
            stat("95th percentile", "%.3f", a.image.p95_luma);
            stat("Near black", "%.1f %%", 100.0f * a.image.near_black_fraction);
            stat("Near white", "%.1f %%", 100.0f * a.image.near_white_fraction);
            stat("A channel clipped", "%.2f %%", 100.0f * a.image.clipped_channel_fraction);
            stat("RMS contrast", "%.3f", a.image.rms_contrast);
            stat("Local contrast", "%.3f", a.image.local_contrast);
            stat("Mean saturation", "%.3f", a.image.mean_saturation);
            stat("Colourfulness", "%.3f", a.image.colorfulness);
            ImGui::EndTable();
        }
        if (!a.lights.empty()) {
            section("Point lights as they appear");
            if (ImGui::BeginTable("lights", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("Light");
                ImGui::TableSetupColumn("Radius / short side");
                ImGui::TableSetupColumn("Peak");
                ImGui::TableSetupColumn("Confidence");
                ImGui::TableHeadersRow();
                for (const PointLightAppearance& l : a.lights) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(l.id.c_str());
                    ImGui::TableNextColumn();
                    if (l.visible) ImGui::Text("%.4f", l.radius_ratio);
                    else ImGui::TextDisabled("out of frame");
                    ImGui::TableNextColumn();
                    ImGui::Text("%.3f", l.peak_luminance);
                    ImGui::TableNextColumn();
                    ImGui::Text("%.2f", l.confidence);
                }
                ImGui::EndTable();
            }
        }
    }
    ImGui::End();
}

void draw_prompt(App& app) {
    Prompt& prompt = app.prompt;
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();

    // A final render under way: nothing else can be done until it is written or given up.
    if (app.preview.rendering_final()) {
        ImGui::OpenPopup("Exporting");
        ImGui::SetNextWindowPos(center, ImGuiCond_Always, {0.5f, 0.5f});
        if (ImGui::BeginPopupModal("Exporting", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
            ImGui::Text("Rendering %s", app.export_path.c_str());
            ImGui::ProgressBar(app.preview.final_progress(), {360 * app.dpi, 0});
            if (ImGui::Button("Cancel")) {
                app.preview.cancel_final();
                app.export_path.clear();
                say(app, "Export cancelled");
            }
            ImGui::EndPopup();
        }
        return;
    }

    if (prompt.kind == Prompt::None) return;
    const char* title = prompt.kind == Prompt::Open ? "Open" : prompt.kind == Prompt::SaveAs ? "Save As" : prompt.kind == Prompt::Export ? "Export PNG"
                        : prompt.kind == Prompt::SavePreset ? "Save Look as Preset" : "Unsaved changes";
    if (!prompt.opened) {
        ImGui::OpenPopup(title);
        prompt.opened = true;
    }
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, {0.5f, 0.5f});
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        prompt = {}; // closed from outside
        return;
    }
    bool close = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    if (prompt.kind == Prompt::Discard) {
        ImGui::TextUnformatted("The shot has changes that are not saved.");
        ImGui::Spacing();
        if (ImGui::Button("Discard them")) {
            const std::function<void()> then = std::move(prompt.then);
            prompt = {};
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            then();
            return;
        }
        ImGui::SameLine();
        close |= ImGui::Button("Keep editing");
    } else {
        const bool preset = prompt.kind == Prompt::SavePreset;
        if (preset) ImGui::Text("Name of the preset (a file in %s):", looks_directory().c_str());
        else ImGui::TextUnformatted(prompt.kind == Prompt::Open ? "Shot file (JSON), or the name of a built-in shot:" : "File:");
        ImGui::SetNextItemWidth(560 * app.dpi);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        bool accept = input_text("##path", prompt.text, ImGuiInputTextFlags_EnterReturnsTrue);
        if (preset) {
            if (std::any_of(app.presets.begin(), app.presets.end(), [&](const App::Preset& p) { return p.name == prompt.text; }))
                ImGui::TextColored(color::warning, "Replaces the preset of that name.");
        } else {
            accept |= browse(app, prompt, prompt.kind == Prompt::Export ? ".png" : ".json");
        }
        if (!prompt.error.empty()) ImGui::TextColored(color::error, "%s", prompt.error.c_str());
        accept |= ImGui::Button(preset ? "Save" : title);
        ImGui::SameLine();
        close |= ImGui::Button("Cancel");
        if (accept && !prompt.text.empty()) {
            const std::string path = prompt.text;
            bool ok = true;
            if (prompt.kind == Prompt::Open) {
                ok = open_shot(app, path, &prompt.error);
            } else if (prompt.kind == Prompt::SaveAs) {
                ok = save_shot_as(app, path, &prompt.error);
            } else if (preset) {
                ok = save_look_preset(app.doc.shot.look, path, &prompt.error);
                if (ok) {
                    read_presets(app);
                    say(app, "Saved the look as the preset " + path);
                }
            } else if (std::error_code failed; std::filesystem::is_directory(path, failed)) {
                ok = false;
                prompt.error = "That is a directory: give the file a name";
            } else {
                export_frame(app, path);
            }
            close |= ok;
        }
    }
    if (close) {
        prompt = {};
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}
