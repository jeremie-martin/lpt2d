// The tools, the side panel (the scene's objects, its lamps, the look, the
// shot's settings), the status bar, the statistics window and the questions the editor asks.

#include "app.h"

#include "finish.h"
#include "picture.h"
#include "widgets.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <utility>
#include <variant>

namespace {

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
    case Tool::NeonLight: // a bent line and its halo
        dl->PathLineTo(at(-7, -4));
        dl->PathBezierCubicCurveTo(at(-3, 9), at(3, -9), at(7, 4));
        dl->PathStroke((col & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 80), ImDrawFlags_None, 6.0f * s);
        dl->PathLineTo(at(-7, -4));
        dl->PathBezierCubicCurveTo(at(-3, 9), at(3, -9), at(7, 4));
        dl->PathStroke(col, ImDrawFlags_None, t);
        break;
    case Tool::ProjectorLight:
        dl->AddCircleFilled(at(-7, 0), 3.0f * s, col);
        dl->AddLine(at(-4, -1.5f), at(8, -6.5f), col, t);
        dl->AddLine(at(-4, 1.5f), at(8, 6.5f), col, t);
        break;
    }
}

// ─── Scene tab ──────────────────────────────────────────────────────────

// Clicking a row in a different group starts a new selection there.
void edit_in(App& app, const std::string& group) {
    if (group == app.editing_group) return;
    app.editing_group = group;
    app.selection.clear();
}

// The two lists stay in place as the fields beneath them change.
bool scene_row(const std::string& name, const std::string& detail, bool current, bool linked, const Material* swatch_of = nullptr) {
    const float height = ImGui::GetFontSize();
    const float width = ImGui::GetContentRegionAvail().x;
    ImVec2 pos = ImGui::GetCursorScreenPos();
    if (!swatch_of) pos.y += ImGui::GetStyle().FramePadding.y;
    ImGuiSelectableFlags flags = linked ? ImGuiSelectableFlags_Highlight : ImGuiSelectableFlags_None;
    if (!swatch_of) flags |= ImGuiSelectableFlags_AllowDoubleClick;
    const bool clicked = ImGui::Selectable("##row", current, flags, {0, height});
    if (!ImGui::IsItemVisible()) return clicked;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    float x = pos.x;
    if (swatch_of) {
        const ImVec2 end{x + height, pos.y + height};
        draw->AddRectFilled(pos, end, ImGui::GetColorU32(material_swatch(*swatch_of)), 2);
        draw->AddRect(pos, end, ImGui::GetColorU32(ImGuiCol_Border), 2);
        x += height + ImGui::GetStyle().ItemSpacing.x;
    }
    const std::string right = file_caption(detail, width * 0.43f);
    const float at = pos.x + width - ImGui::CalcTextSize(right.c_str()).x;
    const std::string left = file_caption(name, at - x - ImGui::GetStyle().ItemSpacing.x);
    draw->AddText({x, pos.y}, ImGui::GetColorU32(ImGuiCol_Text), left.c_str());
    draw->AddText({at, pos.y}, linked ? color::hovered : ImGui::GetColorU32(ImGuiCol_TextDisabled), right.c_str());
    if ((name != left || detail != right) && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("%s   %s", name.c_str(), detail.c_str());
    return clicked;
}

// A click in the picture brings a clipped row into view. Hover never moves a list.
void reveal_row() {
    const float top = ImGui::GetWindowPos().y;
    if (ImGui::GetItemRectMin().y < top || ImGui::GetItemRectMax().y > top + ImGui::GetWindowHeight()) ImGui::SetScrollHereY();
}

void object_row(App& app, const ObjectRef& ref, const std::string& kind, const Shape* shape = nullptr) {
    ImGui::PushID(ref.id.c_str());
    bool shown = app.visibility.shows(ref.id);
    if (ImGui::Checkbox("##shown", &shown)) app.visibility.toggle(ref.id);
    const bool over_check = ImGui::IsItemHovered();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("Shown in the preview. Hidden objects are still saved and exported.");
    ImGui::SameLine();
    const ObjectRef& hot = app.pointer.hovered;
    const bool linked = hot == ref || (ref.kind == ObjectRef::Group && ref.id == hot.group) ||
                        (shape && app.selection.empty() && !app.inspected_material.empty() && shape_uses_material(*shape, app.inspected_material));
    const std::string name = shape ? ref.id + "  (" + kind + ")" : ref.id;
    if (scene_row(name, shape ? shape_material_id(*shape) : kind, app.selection.contains(ref), linked)) {
        const ImGuiIO& io = ImGui::GetIO();
        app.inspected_material.clear();
        edit_in(app, ref.group);
        app.selection.click(ref, io.KeyShift || io.KeyCtrl);
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) fit_selection(app);
    }
    if (over_check || ImGui::IsItemHovered()) app.linked.set(ref);
    if (app.pointer.reveal == ref) reveal_row();
    ImGui::PopID();
}

void object_list(App& app) {
    const Scene& scene = app.scene();
    if (scene.shapes.empty() && scene.lights.empty() && scene.groups.empty()) {
        ImGui::TextDisabled("The scene is empty. Add a shape or a light.");
        return;
    }
    const auto rows = [&](const auto& objects, const std::string& group) {
        for (const Light& l : objects.lights) object_row(app, {ObjectRef::Light, light_id(l), group}, light_type_name(l));
        for (const Shape& s : objects.shapes) object_row(app, {ObjectRef::Shape, shape_id(s), group}, shape_type_name(s), &s);
    };
    rows(scene, {});
    for (const Group& g : scene.groups) {
        object_row(app, {ObjectRef::Group, g.id, {}}, "group");
        ImGui::Indent();
        rows(g, g.id);
        ImGui::Unindent();
    }
}

void inspect_material(App& app, const std::string& id) {
    app.selection.clear();
    app.material = app.inspected_material = id;
}

void material_list(App& app, const std::string& current) {
    const Scene& scene = app.scene();
    const Shape* reveal = shape_at(scene, app.pointer.reveal);
    const Selection hot = app.pointer.hovered ? Selection{{app.pointer.hovered}} : app.linked;
    if (app.selection.empty() && hot.empty() && !current.empty() && !ImGui::GetDragDropPayload())
        app.linked = wearers(scene, current);
    for (const auto& [id, material] : scene.materials) {
        ImGui::PushID(id.c_str());
        const int count = material_usage_count(scene, id);
        const bool linked = shapes_wearing(scene, hot, id) > 0;
        if (scene_row(id, count == 0 ? "Unused" : std::to_string(count) + (count == 1 ? " shape" : " shapes"),
                      id == current, linked, &material))
            inspect_material(app, id);
        if (ImGui::IsItemHovered()) {
            app.linked = wearers(scene, id);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
                ImGui::SetTooltip("%s   (%s)\nClick to inspect. Drag onto a shape to apply.", id.c_str(), material_kind_to_string(material.kind));
        }
        if (reveal && shape_material_id(*reveal) == id) reveal_row();
        if (app.pointer.action == Pointer::Idle && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoPreviewTooltip)) {
            ImGui::SetDragDropPayload(kMaterialPayload, id.c_str(), id.size() + 1);
            ImGui::EndDragDropSource();
        }
        ImGui::PopID();
    }
}

void scene_tab(App& app) {
    Scene& scene = app.scene();
    const BodyMaterials bodies = body_materials(scene, app.selection);
    if (!find_material(scene, app.inspected_material) ||
        (!app.selection.empty() && !bodies.worn.contains(app.inspected_material)))
        app.inspected_material.clear();
    const ObjectRef previous = app.selection.empty() ? ObjectRef{} : *app.selection.active();
    const auto inspected = app.inspected_material;
    const float available = ImGui::GetContentRegionAvail().y;
    const float height = std::clamp(available * 0.2f, 72 * app.dpi, 170 * app.dpi);
    const auto start_list = [&](const char* name, float size) {
        ImGui::SetNextWindowSizeConstraints({0, 60 * app.dpi}, {FLT_MAX, std::max(60 * app.dpi, available * 0.32f)});
        ImGui::BeginChild(name, {0, size}, ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY);
    };
    // Keep the names in sight even when the rows are far down the list.
    const ObjectRef& hot = app.pointer.hovered;
    const Shape* shape = shape_at(scene, hot);
    const float space = ImGui::GetContentRegionAvail().x - 155 * app.dpi;
    section(hot ? ("Objects    " + file_caption(hot.id, space)).c_str() : "Objects");
    start_list("objects", height);
    object_list(app);
    ImGui::EndChild();

    section(shape ? ("Materials    " + file_caption(shape_material_id(*shape), space)).c_str() : "Materials");
    ImGui::SameLine(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize("New").x - 2 * ImGui::GetStyle().FramePadding.x);
    if (ImGui::SmallButton("New")) {
        const auto id = next_scene_material_id(scene, "material");
        scene.materials[id] = mat_glass(1.56f, 0.038f, 0.3f);
        inspect_material(app, id);
    }
    if (!scene.materials.empty()) {
        const float rows = (float)scene.materials.size() * ImGui::GetTextLineHeightWithSpacing();
        start_list("materials", std::min(height, rows + 2 * ImGui::GetStyle().WindowPadding.y));
        material_list(app, app.inspected_material.empty() ? bodies.common : app.inspected_material);
        ImGui::EndChild();
    }
    if (app.pointer.reveal || inspected != app.inspected_material || (app.selection.active() && *app.selection.active() != previous))
        ImGui::SetNextWindowScroll({-1, 0});
    ImGui::BeginChild("properties");
    ImGui::PushItemWidth(-140 * app.dpi);
    draw_properties(app);
    ImGui::PopItemWidth();
    ImGui::EndChild();
}

// ─── Lamps tab ──────────────────────────────────────────────────────────

// The colour of a lamp: a swatch that opens a picker, and under it what else its spectrum can be.
void lamp_color(LightSpectrum& spectrum) {
    static float picked[3]; // as the picker holds it, so that it keeps its hue at white and its place when it is dark
    const auto read = [&] {
        const ImVec4 now = swatch(shown_color(spectrum));
        picked[0] = now.x, picked[1] = now.y, picked[2] = now.z;
    };
    if (ImGui::ColorButton("##colour", swatch(shown_color(spectrum)), ImGuiColorEditFlags_NoTooltip, {1.6f * ImGui::GetFrameHeight(), ImGui::GetFrameHeight()})) {
        read();
        ImGui::OpenPopup("colour");
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("Its colour. Click to change it");
    if (!ImGui::BeginPopup("colour")) return;
    ImGui::PushItemWidth(15 * ImGui::GetFontSize());
    if (ImGui::ColorPicker3("##picker", picked, ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_NoInputs)) set_color(spectrum, unswatch(picked));
    ImGui::TextDisabled("Hue and strength: brightness has its slider.");
    ImGui::Separator();
    const LightSpectrum before = spectrum;
    draw_spectrum(spectrum);
    if (!(spectrum == before)) read();
    ImGui::PopItemWidth();
    ImGui::EndPopup();
}

void lamps_tab(App& app) {
    Scene& scene = app.scene();
    const std::vector<Source> all = sources(scene);
    section("Lamps");
    if (all.empty()) ImGui::TextWrapped("Nothing shines in this scene. Add a light from the left, or turn up Emission under More in the Scene tab.");
    const float button = ImGui::GetFrameHeight();
    const Selection hot{{app.pointer.hovered}}, clicked{{app.pointer.reveal}};
    bool revealed = false;
    if (!all.empty() && ImGui::BeginTable("lamps", 4, ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("solo");
        ImGui::TableSetupColumn("colour");
        ImGui::TableSetupColumn("brightness", ImGuiTableColumnFlags_WidthFixed, 165 * app.dpi);
        ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch);
        for (const Source& source : all) {
            const std::string name = source.name();
            ImGui::PushID((int)source.kind);
            ImGui::PushID(source.light.group.c_str());
            ImGui::PushID(name.c_str());
            ImGui::TableNextRow();

            ImGui::TableNextColumn();
            const ImVec2 start = ImGui::GetCursorScreenPos();
            const bool solo = app.visibility.solo == source;
            if (solo) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_SliderGrab));
            if (ImGui::Button("S", {button, button})) app.visibility.solo = solo ? std::nullopt : std::optional<Source>(source);
            if (solo) ImGui::PopStyleColor();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("Solo: see its light alone. The shot does not change");

            ImGui::TableNextColumn();
            if (LightSpectrum* spectrum = spectrum_of(scene, source)) lamp_color(*spectrum);

            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            float value = brightness(scene, source);
            if (slider_stops("##brightness", value)) set_brightness(scene, source, value);

            ImGui::TableNextColumn();
            const auto share = std::find_if(app.shares.begin(), app.shares.end(), [&](const LightShare& s) { return s.source == source; });
            std::string label;
            if (share != app.shares.end()) {
                char text[16];
                std::snprintf(text, sizeof text, "%.0f %%  ", 100.0f * share->share);
                label = text;
                const ImVec2 from = ImGui::GetCursorScreenPos();
                ImGui::GetWindowDrawList()->AddRectFilled(from, {from.x + ImGui::GetContentRegionAvail().x * share->share, from.y + button}, IM_COL32(255, 210, 60, 45));
            }
            ImGui::AlignTextToFramePadding();
            label += file_caption(name, ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(label.c_str()).x);
            if (ImGui::Selectable(label.c_str(), selected(scene, app.selection, source)) && source.kind != Source::Sky) {
                edit_in(app, {});
                app.inspected_material.clear();
                app.selection = objects_of(scene, source);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
                ImGui::SetTooltip("%s\n%s", name.c_str(), source.kind == Source::Lamp ? "A light. Click to select it"
                                  : source.kind == Source::Surface ? "A material that glows. Click to select shapes that use it on their body, coating or edges"
                                                                   : "Light the same from every side");
            const ImVec2 end{ImGui::GetItemRectMax().x, start.y + button};
            const bool over = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(start, end, false);
            if (over || selected(scene, hot, source))
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(ImGuiCol_HeaderHovered));
            if (over) {
                if (source.kind == Source::Lamp) app.linked.set(source.light);
                if (source.kind == Source::Surface) app.linked = wearers(scene, source.material);
            }
            if (!revealed && app.pointer.reveal && selected(scene, clicked, source)) {
                reveal_row();
                revealed = true;
            }
            ImGui::PopID();
            ImGui::PopID();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::Spacing();
    ImGui::BeginDisabled(all.empty());
    if (ImGui::Button(app.shares.empty() ? "Who lights the frame?" : "Measure again")) measure_light_shares(app);
    ImGui::EndDisabled();
    hint("Each source's share of traced light in the frame, measured before the look with a short render of each "
         "source alone. Body glow and fill are excluded, even when visible in Solo.");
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
    if (app.doc.path.empty()) ImGui::TextDisabled("Not saved to a file yet");
    else {
        ImGui::TextDisabled("%s", file_caption(app.doc.path, ImGui::GetContentRegionAvail().x).c_str());
        ImGui::SetItemTooltip("%s", app.doc.path.c_str());
    }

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
    drag_count("Rays", shot.trace.rays, 1, kMostRays);
    hint("Rays traced for the frame. The preview traces them a step at a time and stops when it has them all.");
    ImGui::DragInt("Depth", &shot.trace.depth, 0.2f, 1, 10'000, "%d", ImGuiSliderFlags_AlwaysClamp);
    hint("How many surfaces a ray may meet.");
    drag_intensity("Intensity", shot.trace.intensity);
    ImGui::Checkbox("Denoise", &shot.trace.denoise);
    hint("Show what about ten times as many rays would give.");
    if (ImGui::TreeNode("More")) {
        ImGui::DragInt("Batch", &shot.trace.batch, 1000.0f, 1000, 4'000'000, "%d", ImGuiSliderFlags_AlwaysClamp);
        hint("Rays per GPU dispatch in a final render (CLI, Python, Export). The preview sizes its own steps to stay responsive.");
        const char* const seeds[] = {"Deterministic", "Decorrelated"};
        combo_enum("Seed", shot.trace.seed_mode, seeds, 2);
        hint("Deterministic uses the same random numbers for every frame. Decorrelated gives each frame its own.");
        ImGui::InputInt("Frame number", &app.frame);
        app.frame = std::max(app.frame, 0);
        hint("Seeds a decorrelated trace. Exports use it too. The frame number is not saved.");
        ImGui::TreePop();
    }

    section("Preview (not saved)");
    const char* const scales[] = {"Full size", "1/2", "1/4"};
    int scale = app.options.preview.divisor == 4 ? 2 : app.options.preview.divisor == 2 ? 1 : 0;
    if (ImGui::Combo("Preview size", &scale, scales, 3)) app.options.preview.divisor = 1 << scale;
    ImGui::Checkbox("Coarser while the shot is changing", &app.options.preview.coarse_while_changing);
    hint("While something is dragged the frame starts again at every step, and the image is rendered with about half "
         "a million pixels so that it keeps up. When the changes stop it is rendered at its size.");
    ImGui::Checkbox("Pause", &app.options.preview.paused);
}

// ─── Look tab ───────────────────────────────────────────────────────────

// Both menus try a whole look. Only a click goes into the document and undo history.
void look_option(App& app, const char* name, const Look& trial, float height = 0) {
    if (ImGui::Selectable(name, trial == app.doc.shot.look, 0, {0, height}))
        apply_look(app, trial, name);
    else if (ImGui::IsItemHovered())
        app.options.preview.tried_look = trial;
}

void style_picker(App& app) {
    struct Option {
        FilmStyle style;
        const char* name;
        const char* description;
    };
    static constexpr Option options[] = {
        {FilmStyle::Film, "Film", "Bright orange turns yellow on its way to white."},
        {FilmStyle::AgX, "AgX", "Bright colours soften to pastels."},
        {FilmStyle::ACES2, "ACES 2", "Rich colours fade gently towards white."},
        {FilmStyle::Neutral, "PBR Neutral", "Colours stay strong in bright light."},
    };
    const Look& look = app.doc.shot.look;
    float width = ImGui::GetContentRegionAvail().x;
    const char* current = "";
    for (const auto& option : options) {
        width = std::max(width, ImGui::CalcTextSize(option.description).x + 2 * ImGui::GetStyle().WindowPadding.x);
        if (option.style == look.style) current = option.name;
    }
    ImGui::SetNextWindowSizeConstraints({width, 0}, {FLT_MAX, FLT_MAX});
    if (!ImGui::BeginCombo("Film style", current)) return;
    for (const auto& option : options) {
        Look trial = look;
        trial.style = option.style;
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const float line = ImGui::GetTextLineHeight();
        look_option(app, option.name, trial, 2 * line);
        ImGui::GetWindowDrawList()->AddText({pos.x, pos.y + line}, ImGui::GetColorU32(ImGuiCol_Text, 0.78f),
                                           option.description);
    }
    ImGui::EndCombo();
}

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
    const Look& look = app.doc.shot.look;
    if (app.presets.empty()) read_presets(app);
    const auto current = std::find_if(app.presets.begin(), app.presets.end(), [&](const App::Preset& p) { return p.look == look; });
    if (!ImGui::BeginCombo("Preset", current != app.presets.end() ? current->name.c_str() : "Custom", ImGuiComboFlags_HeightLarge))
        return;
    if (ImGui::IsWindowAppearing()) read_presets(app);
    for (const App::Preset& preset : app.presets) {
        if (!preset.look) {
            ImGui::TextColored(color::error, "%s: not a look", preset.name.c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", preset.error.c_str());
            continue;
        }
        look_option(app, preset.name.c_str(), *preset.look);
    }
    if (app.presets.empty()) ImGui::TextDisabled("No presets in %s", looks_directory().c_str());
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
    style_picker(app);
    hint("Hover to try a style with the current settings. Choose one to keep it.");
    preset_picker(app);
    hint("Hover to preview a preset. Only choosing one changes the shot's look. Undo restores your previous look.");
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
        try_render(app, "Exposure suggestion", [&] {
            if (const auto exposure = app.preview.suggested_exposure()) look.exposure = *exposure;
            else say(app, "There is too little light in the image to go by");
        });
    }
    hint("Set exposure once from the current light. The brightest 1% starts at 1.5 times white before styling.");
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
    hint("How soon dim light sinks towards black.");
    if (look.style == FilmStyle::Film) {
        slider("White", &Look::white, 0.5f, 50, "%.2f", log);
        hint("How many times the display's white the light must be to be shown white.");
        slider("Softness", &Look::white_softness, 0.5f, 10, "%.1f stops");
        hint("Over how many stops light gets there.");
    }

    section("Brightness curve");
    curve_editor(look, app.dpi);

    section("Colour");
    slider("Saturation", &Look::color, 0, 2, "%.2f");
    hint("0 is grey, 1 the style's colour, more is stronger. The wheels colour the result.");
    const float width = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) / 2;
    tone_wheel("Shadows", look.shadow_tone, width, app.dpi);
    ImGui::SameLine();
    tone_wheel("Highlights", look.highlight_tone, width, app.dpi);

    section("Output");
    ImGui::ColorEdit3("Background", look.background.data(), ImGuiColorEditFlags_Float);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) look.background = {};
    hint("Linear RGB, shown where no light arrives.");
    slider("Opacity", &Look::opacity, 0, 1, "%.2f");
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

// ─── The picture ────────────────────────────────────────────────────────

ImU32 gray(float lightness) { // of an L*
    const float f = (lightness + 16.0f) / 116.0f, y = lightness > 8.0f ? f * f * f : lightness / 903.3f;
    return ImGui::ColorConvertFloat4ToU32(swatch({y, y, y}));
}

ImU32 hue_color(float degrees) { // an Oklab hue, as strong as every hue can be shown
    const float a = 0.12f * std::cos(degrees * PI / 180.0f), b = 0.12f * std::sin(degrees * PI / 180.0f), light = 0.72f;
    const auto cube = [](float x) { return x * x * x; };
    const float l = cube(light + 0.3963378f * a + 0.2158038f * b), m = cube(light - 0.1055613f * a - 0.0638542f * b),
                s = cube(light - 0.0894842f * a - 1.2914855f * b);
    return ImGui::ColorConvertFloat4ToU32(swatch({4.0767417f * l - 3.3077116f * m + 0.2309699f * s, -1.2684380f * l + 2.6097574f * m - 0.3413194f * s,
                                                  -0.0041961f * l - 0.7034186f * m + 1.7076147f * s}));
}

// Bars side by side over the width there is, on a strip of the colour each stands for. `heights` are 0 to 1.
template <class Color>
void bars(const float* heights, int count, float height, float dpi, Color&& color) {
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x, strip = 4 * dpi, step = width / (float)count;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(at, {at.x + width, at.y + height}, ImGui::GetColorU32(ImGuiCol_FrameBg));
    for (int i = 0; i < count; ++i) {
        const float x0 = at.x + (float)i * step, x1 = at.x + (float)(i + 1) * step, foot = at.y + height - strip;
        dl->AddRectFilled({x0, foot}, {x1, at.y + height}, color(i));
        dl->AddRectFilled({x0, foot - std::min(heights[i], 1.0f) * (height - strip - 2 * dpi)}, {x1, foot}, color(i));
    }
    ImGui::Dummy({width, height});
}

const Measures& picture_measures(App& app) {
    static const Measures empty;
    const Measures* result = &empty;
    try_render(app, "Picture measurement", [&] { result = &app.preview.measures(app.options.stats); });
    return *result;
}

// How light the picture is and what colours it holds, under whichever tab is open.
void draw_picture(App& app) {
    const char* title = app.comparison.active() ? "Picture (current shot)###picture" : "Picture###picture";
    // Closed, nothing is measured. A low window opens with it closed: the fields need the room.
    const bool room = ImGui::GetIO().DisplaySize.y >= 760 * app.dpi;
    if (!ImGui::CollapsingHeader(title, room ? ImGuiTreeNodeFlags_DefaultOpen : 0)) return;
    const Measures& m = picture_measures(app);
    if (!m.tone) return;
    const Tone& tone = *m.tone;
    const Colors& colors = *m.color;

    std::array<float, 100> lightness;
    // The ends hold the black and the burnt pixels, which the figures below tell; between them is the picture.
    const float most = std::max(1.0f, (float)*std::max_element(tone.histogram.begin() + 1, tone.histogram.end() - 1));
    for (size_t i = 0; i < lightness.size(); ++i) lightness[i] = (float)tone.histogram[i] / most;
    bars(lightness.data(), (int)lightness.size(), 52 * app.dpi, app.dpi, [](int i) { return gray((float)i + 0.5f); });
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("Pixels by lightness, from black to white");
    char text[96];
    ImGui::Text("Near black %.1f %%", 100.0 * tone.dark);
    std::snprintf(text, sizeof text, "Burnt to white %.1f %%", 100.0 * burnt(tone));
    const float right = ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize(text).x;
    ImGui::SameLine();
    if (ImGui::GetCursorPosX() <= right) ImGui::SetCursorPosX(right);
    else ImGui::NewLine();
    ImGui::TextUnformatted(text);

    const MainHue main = main_hue(colors);
    std::array<float, 36> hues{};
    const double widest = *std::max_element(colors.hues.begin(), colors.hues.end());
    if (*main.name)
        for (size_t i = 0; i < hues.size(); ++i) hues[i] = (float)(colors.hues[i] / widest);
    bars(hues.data(), (int)hues.size(), 52 * app.dpi, app.dpi, [](int i) { return hue_color(10.0f * (float)i + 5.0f); });
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("The picture's colour by hue: strong colours count for more than pale ones");
    if (*main.name) ImGui::Text("%.0f %% of the colour is around %s", 100.0 * main.share, main.name);
    else ImGui::TextUnformatted("Hardly any colour");
    if (app.free_view) {
        ImGui::SameLine();
        ImGui::TextColored(color::guide_text, "(of the free view)");
    }
}

} // namespace

// Choose a material of the library. With `none`, what no material at all is called, that can be
// chosen too: an empty id.
bool material_combo(App& app, const char* label, std::string& material_id, const char* none, const BodyMaterials* bodies) {
    const MaterialMap& library = app.scene().materials;
    const char* shown = material_id.empty() ? (none ? none : "Mixed materials") : material_id.c_str();
    if (!ImGui::BeginCombo(label, shown, ImGuiComboFlags_HeightLarge)) return false;
    bool changed = false;
    if (none && ImGui::Selectable(none, material_id.empty())) {
        material_id.clear();
        changed = true;
    }
    for (const auto& [id, material] : library) {
        ImGui::PushID(id.c_str());
        const char* conflict = bodies ? bodies->conflict(material.kind) : nullptr;
        ImGui::BeginDisabled(conflict != nullptr);
        if (scene_row(id, {}, id == material_id, false, &material)) {
            material_id = id;
            changed = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            app.linked = wearers(app.scene(), id);
            if (conflict) ImGui::SetTooltip("%s", conflict);
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    ImGui::EndCombo();
    return changed;
}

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
    app.linked.clear();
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
                ImGui::BeginChild("content", {0, -app.picture_height});
                ImGui::PushItemWidth(-130 * app.dpi);
                draw(app);
                ImGui::PopItemWidth();
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
        };
        tab("Scene", PanelTab::Scene, scene_tab);
        tab("Lamps", PanelTab::Lamps, lamps_tab);
        tab("Look", PanelTab::Look, look_tab);
        tab("Shot", PanelTab::Shot, shot_tab);
        app.switch_tab = false;
        ImGui::EndTabBar();
    }
    // What the picture takes is known once it is drawn; the tab has the rest of the panel from the next frame on.
    const float from = ImGui::GetCursorPosY();
    draw_picture(app);
    app.picture_height = ImGui::GetCursorPosY() - from;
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
    if (app.render_failed) ImGui::TextColored(color::error, "Render failed");
    else if (app.options.preview.paused && !preview.complete()) ImGui::TextColored(color::warning, "paused");
    else if (preview.complete()) ImGui::TextDisabled("done in %.1f s", preview.trace_seconds());
    else if (preview.trace_seconds() > 0.0) ImGui::TextDisabled("%.1f M rays/s", (double)rays * 1e-6 / preview.trace_seconds());

    // On the right: where the pointer is in the world, or what the editor has to say.
    std::string right;
    const bool speaking = !app.message.empty() && ImGui::GetTime() - app.message_at < 6.0;
    if (speaking) {
        right = app.message;
    } else if (app.comparison.active()) {
        right = "Wheel to zoom     Drag to pan     0 to reset     Esc to end comparison";
    } else if (const Vec2 mouse = vec(ImGui::GetMousePos()); app.view.contains(mouse)) {
        const Vec2 world = app.view.to_world(mouse);
        std::snprintf(text, sizeof text, "x %.3f   y %.3f     %.0f px per unit", world.x, world.y, app.view.camera.zoom);
        right = text;
    }
    if (!right.empty()) {
        ImGui::SameLine(0, 14 * app.dpi);
        const float space = ImGui::GetContentRegionAvail().x;
        const std::string caption = file_caption(right, space);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, space - ImGui::CalcTextSize(caption.c_str()).x));
        if (speaking && app.message_is_error) ImGui::TextColored(color::error, "%s", caption.c_str());
        else if (speaking) ImGui::TextUnformatted(caption.c_str());
        else ImGui::TextDisabled("%s", caption.c_str());
        if (caption != right) ImGui::SetItemTooltip("%s", right.c_str());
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
        const Measures& m = picture_measures(app);
        if (m.edges) stats_of(*m.tone, *m.color, *m.detail, *m.edges, m.height, app.dpi);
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
            ImGui::Text("Rendering %s", app.pending_export.path.c_str());
            ImGui::ProgressBar(app.preview.final_progress(), {360 * app.dpi, 0});
            if (ImGui::Button("Cancel")) {
                app.preview.cancel_final();
                app.pending_export = {};
                say(app, "Export cancelled");
            }
            ImGui::EndPopup();
        }
        return;
    }

    const char* title = nullptr;
    switch (prompt.kind) {
    case Prompt::None: return;
    case Prompt::Open: title = "Open"; break;
    case Prompt::Compare: title = "Compare with"; break;
    case Prompt::Rename: title = "Rename version"; break;
    case Prompt::Trash: title = "Move version to trash?"; break;
    case Prompt::SaveAs: title = "Save As"; break;
    case Prompt::Version: title = "Save New Version"; break;
    case Prompt::Export: title = "Export PNG"; break;
    case Prompt::SavePreset: title = "Save Look as Preset"; break;
    case Prompt::Unsaved: title = "Unsaved changes"; break;
    }
    if (!prompt.opened) {
        ImGui::OpenPopup(title);
        prompt.opened = true;
    }
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, {0.5f, 0.5f});
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        prompt = {}; // closed from outside
        return;
    }
    bool cancel = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    bool done = false;
    if (prompt.kind == Prompt::Unsaved) {
        ImGui::PushTextWrapPos(520 * app.dpi);
        ImGui::Text("Save changes to %s before %s?", shot_name(app).c_str(), prompt.text.c_str());
        const bool own_file = !app.doc.path.empty() && !built_in_shot(app.doc.path);
        if (own_file) {
            ImGui::TextDisabled("Save replaces the current file.");
            ImGui::SetItemTooltip("%s", app.doc.path.c_str());
            if (prompt.changed_on_disk) ImGui::TextColored(color::error, "It has changed on disk since it was opened: Save would lose those changes.");
        } else ImGui::TextDisabled("Save will ask for a new file name.");
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.36f, 0.61f, 1.0f));
        const bool version = ImGui::Button("Save New Version  [Enter]") || ImGui::IsKeyPressed(ImGuiKey_Enter, false);
        ImGui::PopStyleColor();
        ImGui::SameLine();
        const bool save = ImGui::Button("Save");
        ImGui::SameLine();
        const bool discard = ImGui::Button("Discard");
        ImGui::SameLine();
        cancel |= ImGui::Button("Cancel");
        if (!cancel) {
            if (version) done = save_shot(app, SaveMode::Version);
            else if (save) done = save_shot(app, SaveMode::Replace);
            else done = discard;
        }
    } else if (prompt.kind == Prompt::Rename || prompt.kind == Prompt::Trash) {
        done = version_prompt(app, cancel);
    } else {
        const bool preset = prompt.kind == Prompt::SavePreset;
        const bool opening = prompt.browsing_shots();
        const bool version = prompt.kind == Prompt::Version;
        if (version) ImGui::TextUnformatted("Choose a base name. The next available _vNNN.json will be added.");
        else if (preset) ImGui::Text("Name of the preset (a file in %s):", looks_directory().c_str());
        else ImGui::TextUnformatted(opening ? "Folder, shot file or built-in name" : "File");
        const float width = std::min((opening ? 1110 : 640) * app.dpi, ImGui::GetIO().DisplaySize.x * 0.9f);
        ImGui::SetNextItemWidth(width);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        bool accept = input_text("##path", prompt.text, ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::IsItemEdited()) prompt.error.clear();
        if (!preset) accept |= browse(app, width);
        if (!prompt.replace.empty() && prompt.text != prompt.replace) {
            prompt.replace.clear();
            prompt.changed_on_disk = false;
            prompt.error.clear();
        }
        const bool replacing = !prompt.replace.empty();
        if (replacing) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
            ImGui::TextColored(color::warning, "Replace the existing %s %s?", preset ? "preset" : "file", prompt.replace.c_str());
            if (prompt.changed_on_disk) ImGui::TextColored(color::error, "It has changed on disk since it was opened: those changes would be lost.");
            ImGui::PopTextWrapPos();
        }
        const char* action = preset || prompt.kind == Prompt::SaveAs ? "Save" : title;
        accept |= ImGui::Button(replacing ? "Replace" : action);
        ImGui::SameLine();
        cancel |= ImGui::Button("Cancel");
        if (accept && !cancel && !prompt.text.empty()) {
            done = accept_file(app);
            if (preset && done) {
                read_presets(app);
                say(app, "Saved the look as the preset " + prompt.text);
            }
        }
    }
    if (!prompt.error.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 550 * app.dpi);
        ImGui::TextColored(color::error, "%s", prompt.error.c_str());
        ImGui::PopTextWrapPos();
    }
    // Opening a modified shot or saving an untitled one can lead to another question.
    std::function<void()> then;
    if (!prompt.opened || cancel || done) {
        if (prompt.opened) {
            if (done && !cancel) then = std::move(prompt.then);
            prompt = {};
        }
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    if (then) then();
}
