// The tools, the side panel (the scene's objects, the shot's settings, the
// look), the status bar, the statistics window and the questions the editor asks.

#include "app.h"

#include "finish.h"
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
    case Tool::Segment:
        dl->AddLine(at(-7, 6), at(7, -6), col, t);
        dot(-7, 6);
        dot(7, -6);
        break;
    case Tool::Arc:
        dl->PathArcTo(at(0, 4), 8.0f * s, PI, TWO_PI);
        dl->PathStroke(col, ImDrawFlags_None, t);
        break;
    case Tool::Path: // a corner, then a curve
        dl->AddLine(at(-8, 7), at(-3, -7), col, t);
        dl->AddBezierQuadratic(at(-3, -7), at(9, -6), at(7, 7), col, t);
        dot(-8, 7);
        dot(-3, -7);
        dot(7, 7);
        break;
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
    const bool has_light = !app.scene().lights.empty() || app.scene().sky.intensity > 0.0f || std::any_of(app.scene().groups.begin(), app.scene().groups.end(),
                                                                      [](const Group& g) { return !g.lights.empty(); });
    ImGui::BeginDisabled(!has_light);
    if (ImGui::Button(app.shares.empty() ? "Measure light shares" : "Measure again")) measure_light_shares(app);
    ImGui::EndDisabled();
    hint("How much of the light in the frame each light gives, measured on the light itself, before the look, with a "
         "short render of each light alone. Shown on the lights' rows until the shot changes.");
    if (const auto surfaces = std::find_if(app.shares.begin(), app.shares.end(), [](const LightShare& s) { return !s.light; });
        surfaces != app.shares.end()) {
        ImGui::SameLine();
        ImGui::TextDisabled("Sky and shining surfaces: %.0f %%", 100.0f * surfaces->share);
    }
    draw_properties(app);
    draw_materials(app);
    draw_sky(app);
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

// Keep the reset through the second press, even when it lasts several frames.
bool resetting() {
    return ImGui::IsItemActive() && ImGui::IsMouseDown(0) && ImGui::GetIO().MouseClickedLastCount[0] == 2;
}

void curve_editor(Look& look, float scale) {
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float pad = 8 * scale, w = std::max(1.0f, ImGui::GetContentRegionAvail().x - 2 * pad), h = 112 * scale;
    const auto at = [&](float x, float y) { return ImVec2{origin.x + pad + x * w, origin.y + pad + (1 - y) * h}; };
    ImGui::InvisibleButton("##curve", {w + 2 * pad, h + 2 * pad});
    const bool active = ImGui::IsItemActive();
    const ImGuiIO& io = ImGui::GetIO();
    if (!active && !ImGui::IsItemVisible()) return;
    const float x = std::clamp(((active ? io.MouseClickedPos[0] : io.MousePos).x - origin.x - pad) / w, 0.0f, 1.0f);
    const int i = std::clamp((int)std::round(4 * x) - 1, 0, 2);
    if (resetting()) {
        look.curve = Look{}.curve;
    } else if (active && !ImGui::IsItemActivated()) {
        // Lock to the handle that was picked up, and keep adjacent levels distinct.
        float& y = look.curve[i];
        const float lower = i == 0 ? 0 : look.curve[i - 1], upper = i == 2 ? 1 : look.curve[i + 1];
        const float step = std::min(0.01f, (upper - lower) / 3);
        const float next = y - io.MouseDelta.y / h * (io.KeyShift ? 0.2f : 1.0f);
        if (next != y && lower + step > lower && upper - step < upper) y = std::clamp(next, lower + step, upper - step);
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, ImGui::GetItemRectMax(), ImGui::GetColorU32(ImGuiCol_FrameBg), 3 * scale);
    for (int k = 0; k <= 4; ++k) {
        const float t = k / 4.0f;
        dl->AddLine(at(t, 0), at(t, 1), color::faded);
        dl->AddLine(at(0, t), at(1, t), color::faded);
    }
    dl->AddLine(at(0, 0), at(1, 1), ImGui::GetColorU32(ImGuiCol_TextDisabled));
    const auto segments = curve_segments(look);
    for (int k = 0; k < 4; ++k) {
        const auto point = [&](int n) { return at((3 * k + n) / 12.0f, segments[4 * k + n]); };
        dl->AddBezierCubic(point(0), point(1), point(2), point(3), color::active, 2 * scale);
    }
    const bool over = active || ImGui::IsItemHovered();
    for (int k = 0; k < 3; ++k) {
        const ImVec2 p = at((k + 1) / 4.0f, look.curve[k]);
        dl->AddCircleFilled(p, 6 * scale, color::backdrop);
        dl->AddCircleFilled(p, 4 * scale, over && k == i ? color::frame : IM_COL32_WHITE);
    }
    if (over) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        ImGui::SetTooltip("%d%% to %.1f%%   Drag up or down\nShift for fine control. Double-click to straighten.",
                          25 * (i + 1), 100 * look.curve[i]);
    }
}

void tone_wheel(const char* label, Vec2& tone, float width, float scale) {
    const float r = std::clamp(width / 2 - 8 * scale, 1.0f, 53 * scale);
    const ImVec2 top = ImGui::GetCursorScreenPos();
    const Vec2 centre{top.x + width / 2, top.y + r + 6 * scale};
    const auto at = [&](Vec2 p) { return im(centre + Vec2{p.x, -p.y} * r); };
    ImGui::PushID(label);
    ImGui::InvisibleButton("wheel", {width, 2 * r + 12 * scale + ImGui::GetTextLineHeight()});
    ImGui::PopID();
    const ImGuiIO& io = ImGui::GetIO();
    if (!ImGui::IsItemActive() && !ImGui::IsItemVisible()) return;
    if (ImGui::IsItemActive() && (vec(io.MouseClickedPos[0]) - centre).length() <= r + 6 * scale) {
        const Vec2 mouse = (vec(io.MousePos) - centre) / r;
        Vec2 next = {mouse.x, -mouse.y};
        if (io.KeyShift) {
            next = tone;
            if (!ImGui::IsItemActivated()) next = next + Vec2{io.MouseDelta.x, -io.MouseDelta.y} * (0.2f / r);
        }
        // Leave room for rounding when the point is read back and validated.
        if (next.length_sq() > 1) next = next.normalized() * 0.999999f;
        tone = resetting() ? Vec2{} : next;
    }

    // Interpolate from grey out to the same hues the shader uses.
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto vertex = [&](Vec2 p) {
        const Vec3 c = wheel_color(p) * 0.44f;
        dl->PrimVtx(at(p), ImGui::GetFontTexUvWhitePixel(),
                    ImGui::GetColorU32({0.5f + c.r, 0.5f + c.g, 0.5f + c.b, 1}));
    };
    constexpr int count = 64;
    dl->PrimReserve(3 * count, 3 * count);
    Vec2 prev{1, 0};
    for (int k = 1; k <= count; ++k) {
        const float angle = TWO_PI * k / count;
        vertex({});
        vertex(prev);
        prev = {std::cos(angle), std::sin(angle)};
        vertex(prev);
    }
    dl->AddCircle(im(centre), r, color::backdrop);
    dl->AddCircleFilled(im(centre), 1.5f * scale, IM_COL32_WHITE);
    dl->AddCircle(at(tone), 5 * scale, IM_COL32_BLACK, 0, 4 * scale);
    dl->AddCircle(at(tone), 5 * scale, IM_COL32_WHITE, 0, 2 * scale);
    char text[64];
    std::snprintf(text, sizeof text, "%s  %.0f%%", label, tone.length() * 100);
    dl->AddText({centre.x - ImGui::CalcTextSize(text).x / 2, centre.y + r + 6 * scale},
                ImGui::GetColorU32(ImGuiCol_Text), text);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        ImGui::SetTooltip("Drag towards a colour. Shift for fine control.\nDouble-click for neutral.");
}

void look_tab(App& app) {
    Look& look = app.doc.shot.look;

    ImGui::Spacing();
    preset_picker(app);
    hint("A preset is a whole look, kept as a file. Pass over the list to try them on the image; choosing one "
         "replaces the shot's look, and can be undone.");
    if (ImGui::Button("Save as preset...")) {
        const auto current = std::find_if(app.presets.begin(), app.presets.end(),
                                          [&](const App::Preset& p) { return p.look && *p.look == look; });
        ask(app, Prompt::SavePreset, current != app.presets.end() ? current->name : std::string());
    }
    ImGui::SameLine();
    if (ImGui::Button("Reset")) apply_look(app, Look{}, "reset");

    hint("Double-click a control to restore its default. Ctrl-click a slider to type a value.");

    const auto slider = [&](const char* label, float Look::*field, float low, float high, const char* format,
                            ImGuiSliderFlags flags = ImGuiSliderFlags_AlwaysClamp) {
        ImGui::SliderFloat(label, &(look.*field), low, high, format, flags);
        if (resetting() || (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0))) look.*field = Look{}.*field;
    };
    constexpr auto log = ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic;
    const auto balance = [&](const char* label, float Look::*field, ImU32 left, ImU32 right) {
        const float width = ImGui::CalcItemWidth();
        slider(label, field, -1, 1, "%.2f");
        const ImVec2 p = ImGui::GetItemRectMin();
        const float y = ImGui::GetItemRectMax().y - app.dpi;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImU32 middle = ImGui::GetColorU32(ImGuiCol_FrameBg);
        dl->AddRectFilledMultiColor({p.x, y - app.dpi}, {p.x + width / 2, y + app.dpi}, left, middle, middle, left);
        dl->AddRectFilledMultiColor({p.x + width / 2, y - app.dpi}, {p.x + width, y + app.dpi}, middle, right, right,
                                    middle);
    };

    section("Light");
    slider("Exposure", &Look::exposure, -8, 8, "%.2f stops", ImGuiSliderFlags_None);
    if (ImGui::Button("Suggest")) {
        if (const auto exposure = app.preview.suggested_exposure()) look.exposure = *exposure;
        else say(app, "There is too little light in the image to go by");
    }
    hint("Set exposure once from the light now. What is brighter than 99% of it comes out nearly white before further "
         "adjustments.");
    balance("Warmth", &Look::warmth, IM_COL32(89, 157, 243, 175), IM_COL32(245, 168, 72, 175));
    hint("Blue to amber. Balances the light and fill before glow, keeping a neutral grey as bright.");
    balance("Tint", &Look::tint, IM_COL32(90, 209, 136, 175), IM_COL32(225, 105, 209, 175));
    hint("Green to magenta. Use with Warmth to neutralise a colour cast.");
    slider("Glow", &Look::glow, 0, 1, "%.3f");
    hint("What is brighter than white spreads around it. Where nothing is, there is no glow.");
    ImGui::BeginDisabled(look.glow == 0.0f);
    slider("Spread", &Look::glow_spread, 0, 1, "%.2f");
    hint("From close about the light (0) to wide (1). It is measured by the height of the frame.");
    ImGui::EndDisabled();

    section("Tone");
    slider("Shadows", &Look::shadows, -2, 2, "%.2f stops");
    hint("Lift or deepen dim light without changing bright beams. Black stays black.");
    slider("Highlights", &Look::highlights, -3, 3, "%.2f stops");
    hint("Pull left to bring back detail in bright lamps and beams before they turn white.");
    slider("Depth", &Look::depth, 0, 0.5f, "%.3f", log);
    hint("How soon dim light sinks towards black. It never gets all the way.");
    slider("White", &Look::white, 0.5f, 50, "%.2f", log);
    hint("How many times the display's white the light must be to be shown white.");
    slider("Softness", &Look::white_softness, 0.5f, 10, "%.1f stops");
    hint("Over how many stops light gets there.");

    section("Brightness curve");
    curve_editor(look, app.dpi);

    section("Colour");
    slider("Saturation", &Look::color, 0, 2, "%.2f");
    hint("0 is grey, 1 the light's own colour, more is stronger. The wheels colour the result.");
    const float width = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) / 2;
    tone_wheel("Shadows", look.shadow_tone, width, app.dpi);
    ImGui::SameLine();
    tone_wheel("Highlights", look.highlight_tone, width, app.dpi);

    section("Output");
    ImGui::ColorEdit3("Background", look.background.data(), ImGuiColorEditFlags_Float);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) look.background = {};
    hint("Linear RGB, shown where no light arrives.");
    slider("Opacity", &Look::opacity, 0, 1, "%.2f");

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

void stat(const char* name, const char* format, double value) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(name);
    ImGui::TableNextColumn();
    ImGui::Text(format, value);
}

bool stat_table(const char* id) {
    return ImGui::BeginTable(id, 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp);
}

// What an image `height` pixels high holds, in plain words (docs/FRAME_ANALYSIS.md).
void stats_of(const Tone& tone, const Colors& color, const Detail& detail, const Edges& edges, int height, float dpi) {
    std::array<float, 100> histogram;
    float most = 1.0f;
    // The ends hold the black background and the clipped pixels, and would flatten everything between.
    for (size_t i = 0; i < histogram.size(); ++i) {
        histogram[i] = (float)tone.histogram[i];
        if (i > 0 && i + 1 < histogram.size()) most = std::max(most, histogram[i]);
    }
    ImGui::PlotHistogram("##lightness", histogram.data(), (int)histogram.size(), 0, "lightness: black to white", 0.0f, most, {-1, 90 * dpi});
    ImGui::TextDisabled("Lightness goes from 0, black, to 100, white.");
    if (stat_table("tone")) {
        stat("Average lightness", "%.1f", tone.mean);
        stat("Spread of lightness", "%.1f", tone.deviation);
        stat("Darkest 1 % is under", "%.1f", tone.p1);
        stat("Darkest 5 % is under", "%.1f", tone.p5);
        stat("Half is under", "%.1f", tone.p50);
        stat("Brightest 5 % is over", "%.1f", tone.p95);
        stat("Brightest 1 % is over", "%.1f", tone.p99);
        stat("Nearly black", "%.1f %%", 100.0 * tone.dark);
        stat("A channel at its maximum", "%.2f %%", 100.0 * tone.clipped);
        ImGui::EndTable();
    }
    section("Colour");
    if (stat_table("color")) {
        stat("Average strength (pure red: 0.26)", "%.3f", color.chroma);
        stat("Strongest 5 % is over", "%.3f", color.chroma_p95);
        stat("Colourfulness (109: extremely)", "%.0f", color.colorfulness);
        ImGui::EndTable();
    }
    section("Edges");
    if (stat_table("edges")) {
        stat("Part of the image with a clear edge", "%.0f %%", 100.0 * edges.share);
        if (!std::isnan(edges.p50)) {
            stat("Sharpest tenth, wide at most", "%.1f px", edges.p10 * height);
            stat("Half, wide at most", "%.1f px", edges.p50 * height);
            stat("Softest tenth, wide at least", "%.1f px", edges.p90 * height);
        }
        ImGui::EndTable();
    }
    section("Contrast by size");
    ImGui::TextDisabled("Of light and dark, from crest to crest.");
    if (stat_table("detail")) {
        for (size_t i = 0; i < detail.size.size(); ++i) {
            char name[64];
            if (i == 0) std::snprintf(name, sizeof name, "The image's height");
            else std::snprintf(name, sizeof name, "1/%.0f of it (%.0f px)", 1.0 / detail.size[i], detail.size[i] * height);
            stat(name, "%.1f", detail.lightness[i]);
        }
        ImGui::EndTable();
    }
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
        if (app.free_view) ImGui::TextColored(color::warning, "Of the free view as shown, 8-bit, after the look. 0: the frame's.");
        else ImGui::TextDisabled("Of the frame as shown, 8-bit, after the look.");
        const Measures& m = app.preview.measures();
        if (m.tone) stats_of(*m.tone, *m.color, *m.detail, *m.edges, m.height, app.dpi);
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
