// The fields of the active object and of the material library.

#include "app.h"

#include "glass.h"
#include "lamp.h"
#include "widgets.h"

#include <imgui.h>

#include <algorithm>
#include <utility>
#include <variant>

namespace {

bool id_is_free(const Scene& scene, const std::string& id) {
    return !id.empty() && !find_shape(scene, id) && !find_light(scene, id) && !find_group(scene, id);
}

// Ids are how the view refers to objects: a renamed object keeps its selection and its visibility.
void rename_object(App& app, const ObjectRef& ref, const std::string& id) {
    Scene& scene = app.scene();
    if (Shape* shape = shape_at(scene, ref)) shape_id(*shape) = id;
    else if (Light* light = light_at(scene, ref)) light_id(*light) = id;
    else if (Group* group = group_at(scene, ref)) group->id = id;
    else return;

    const auto renamed = [&](ObjectRef& r) {
        if (r == ref) r.id = id;
        else if (ref.kind == ObjectRef::Group && r.group == ref.id) r.group = id;
    };
    for (ObjectRef& r : app.selection.items) renamed(r);
    if (app.visibility.solo) renamed(app.visibility.solo->light);
    if (app.visibility.hidden.erase(ref.id)) app.visibility.hidden.insert(id);
    if (ref.kind == ObjectRef::Group && app.editing_group == ref.id) app.editing_group = id;
}

// A field that renames as it is typed in, whenever what is typed can be a name.
template <class IsFree, class Rename>
void name_field(const char* label, const std::string& current, IsFree&& is_free, Rename&& rename) {
    ImGuiStorage* remembered = ImGui::GetStateStorage();
    const ImGuiID refused = ImGui::GetID(label);
    std::string typed = current;
    if (input_text(label, typed)) {
        const bool usable = typed == current || is_free(typed);
        remembered->SetBool(refused, !usable);
        if (usable && typed != current) rename(typed);
    }
    if (!ImGui::IsItemActive()) remembered->SetBool(refused, false);
    if (remembered->GetBool(refused)) ImGui::TextColored(color::error, "That name is empty or taken; the old one is kept.");
}

void edit_spectrum(LightSpectrum& spectrum) {
    // A real lamp: its spectrum takes the place of this one.
    if (ImGui::BeginCombo("Lamp", "Choose...")) {
        for (const Lamp& lamp : lamps()) {
            if (ImGui::Selectable(lamp.name)) spectrum = lamp.spectrum;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", lamp.what);
        }
        ImGui::EndCombo();
    }
    const char* const types[] = {"Wavelength range", "Colour", "Black body", "Lines"};
    // Each kind keeps its own numbers, so going from one to another and back loses nothing.
    combo_enum("Spectrum", spectrum.type, types, 4);
    switch (spectrum.type) {
        case LightSpectrumType::Range:
            ImGui::DragFloatRange2("Wavelengths", &spectrum.wavelength_min, &spectrum.wavelength_max, 1.0f, 380.0f, 780.0f,
                                   "%.0f nm", "%.0f nm", ImGuiSliderFlags_AlwaysClamp);
            hint("Evenly between the two; the same wavelength twice is a laser.");
            break;
        case LightSpectrumType::Color:
            edit_color("Colour", &spectrum.color.r);
            hint("White light through a filter of this colour: a darker colour is a dimmer light.");
            break;
        case LightSpectrumType::Blackbody:
            ImGui::SliderFloat("Temperature", &spectrum.temperature, 1000.0f, 12000.0f, "%.0f K",
                               ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
            hint("What a body this hot radiates: a candle is 1900 K, a filament 2800 K, the sun 5800 K.");
            break;
        case LightSpectrumType::Lines: {
            ImGui::TextDisabled("Wavelength, width at half height, share");
            int remove = -1;
            for (size_t i = 0; i < spectrum.lines.size(); ++i) {
                SpectralLine& line = spectrum.lines[i];
                ImGui::PushID(static_cast<int>(i));
                ImGui::SetNextItemWidth(ImGui::CalcItemWidth() - ImGui::GetFrameHeight() - ImGui::GetStyle().ItemInnerSpacing.x);
                float numbers[3] = {line.wavelength, line.width, line.weight};
                if (ImGui::DragFloat3("##line", numbers, 0.5f, 0.0f, 780.0f, "%.1f")) {
                    line.wavelength = std::clamp(numbers[0], 380.0f, 780.0f);
                    line.width = std::clamp(numbers[1], 0.0f, 400.0f);
                    line.weight = std::max(numbers[2], 0.0f);
                }
                ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
                ImGui::BeginDisabled(spectrum.lines.size() == 1);
                if (ImGui::Button("x", {ImGui::GetFrameHeight(), 0.0f})) remove = static_cast<int>(i);
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            if (remove >= 0) spectrum.lines.erase(spectrum.lines.begin() + remove);
            ImGui::BeginDisabled(spectrum.lines.size() >= kMostSpectralLines);
            if (ImGui::Button("Add a line")) spectrum.lines.push_back(spectrum.lines.back());
            ImGui::EndDisabled();
            hint("Light about a few wavelengths, as a gas discharge, a laser or a diode emits. A width of 0 is a sharp line.");
            break;
        }
    }
}

// Choose a material of the library. With `none`, what no material at all is called, that can be
// chosen too: an empty id.
void material_combo(App& app, const char* label, std::string& material_id, const char* none = nullptr) {
    const MaterialMap& library = app.scene().materials;
    const std::string shown = none && material_id.empty()     ? none
                              : library.contains(material_id) ? material_id
                                                              : material_id + " (missing)";
    if (ImGui::BeginCombo(label, shown.c_str())) {
        if (none && ImGui::Selectable(none, material_id.empty())) material_id.clear();
        for (const auto& [id, material] : library) {
            ImGui::ColorButton("##swatch", material_swatch(material), ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoPicker,
                               {ImGui::GetFontSize(), ImGui::GetFontSize()});
            ImGui::SameLine();
            if (ImGui::Selectable(id.c_str(), id == material_id)) material_id = id;
        }
        ImGui::EndCombo();
    }
}

void edit_material_binding(App& app, std::string& material_id) {
    material_combo(app, "Material", material_id);
    if (!app.scene().materials.contains(material_id)) ImGui::TextColored(color::error, "No such material in the library; the shot cannot be saved.");
    else if (app.material != material_id) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Edit")) app.material = material_id;
    }
}

// `edges`: whether its edges can have surfaces of their own.
void edit_path(App& app, Path& p, bool edges) {
    PathContours boundary(p);
    if (boundary.contours.size() > 1) {
        ImGui::TextDisabled("Closed path with holes");
        hint("Move or round each point on its own contour. The points joining contours cannot be deleted.");
    } else {
        if (ImGui::Checkbox("Closed", &p.closed)) {
            settle(p);
            boundary = PathContours(p);
        }
        hint("A closed path with three vertices or more has an inside: glass fills it.");
    }
    // One radius for every corner at once.
    float all = 0.0f;
    int count = 0;
    for (const auto& contour : boundary.contours) {
        count += (int)contour.size();
        for (int i : contour) all = std::max(all, p.vertices[i].radius);
    }
    if (ImGui::DragFloat("Round every corner", &all, 0.002f, 0.0f, 1e6f, "%.4f", ImGuiSliderFlags_AlwaysClamp))
        for (const auto& contour : boundary.contours)
            for (int i : contour)
                if (!p.vertices[i].smooth) set_corner(p, i, all, false);
    hint("Cuts every corner that is not smooth by a circle of this radius, as far as its edges allow. A vertex can have its own below.");

    if (!ImGui::TreeNode("vertices", "Vertices (%d)", count)) return;
    const char* const corners[] = {"Sharp", "Round", "Smooth"};
    const int n = (int)p.vertices.size();
    int insert_after = -1, remove = -1;
    const auto edit_vertex = [&](int i, size_t contour_size) {
        PathVertex& v = p.vertices[i];
        const bool end = !p.closed && (i == 0 || i == n - 1);
        ImGui::PushID(i);
        ImGui::SetNextItemWidth(150 * ImGui::GetFontSize() / 15.0f);
        Vec2 point = v.at;
        if (ImGui::DragFloat2("##at", &point.x, 0.005f, 0.0f, 0.0f, "%.4f")) move_vertex(p, i, point);
        ImGui::BeginDisabled(end); // an end has no corner
        ImGui::SameLine();
        ImGui::SetNextItemWidth(72 * ImGui::GetFontSize() / 15.0f);
        int kind = v.smooth ? 2 : v.radius > 0.0f ? 1 : 0;
        if (ImGui::Combo("##corner", &kind, corners, 3))
            set_corner(p, i, kind == 1 ? std::max(v.radius, 0.02f) : 0.0f, kind == 2);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(60 * ImGui::GetFontSize() / 15.0f);
        ImGui::BeginDisabled(v.smooth);
        float radius = v.radius;
        if (ImGui::DragFloat("##radius", &radius, 0.002f, 0.0f, 1e6f, "r %.3f", ImGuiSliderFlags_AlwaysClamp)) set_corner(p, i, radius, false);
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!p.closed && i == n - 1);
        if (ImGui::SmallButton("+")) insert_after = i;
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("Add a vertex half way to the next");
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!can_remove_vertex(p, boundary, i, contour_size));
        if (ImGui::SmallButton("x")) remove = i;
        ImGui::EndDisabled();
        if (edges || !v.surface_id.empty()) {
            ImGui::Indent();
            ImGui::SetNextItemWidth(150 * ImGui::GetFontSize() / 15.0f);
            material_combo(app, "to the next", v.surface_id, "the shape's surface");
            ImGui::Unindent();
        }
        ImGui::PopID();
    };
    for (const auto& contour : boundary.contours) {
        if (boundary.contours.size() > 1) ImGui::Separator();
        for (int i : contour) edit_vertex(i, contour.size());
    }
    hint("Sharp: the outline turns at the vertex. Round: the corner is cut by a circle. Smooth: the outline curves past "
         "the vertex, touching the edges on either side; smooth vertices in a row make one curve.");
    if (insert_after >= 0) insert_vertex(p, insert_after);
    if (remove >= 0) remove_vertex(p, remove);
    ImGui::TreePop();
}

void edit_shape(App& app, Shape& shape) {
    const Material* body = find_material(app.scene(), shape_material_id(shape));
    const bool coatable = shape_is_closed(shape) && body && body->kind == MaterialKind::Glass;
    std::visit(overloaded{
        [&](Circle& c) {
            drag_vec2("Centre", c.center);
            ImGui::DragFloat("Radius", &c.radius, 0.002f, 0.01f, 1e6f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
        },
        [&](Segment& s) {
            drag_vec2("A", s.a);
            drag_vec2("B", s.b);
        },
        [&](Arc& a) {
            drag_vec2("Centre", a.center);
            ImGui::DragFloat("Radius", &a.radius, 0.002f, 0.01f, 1e6f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
            if (drag_angle("Start", a.angle_start, -360.0f, 720.0f)) a.angle_start = normalize_angle(a.angle_start);
            drag_angle("Sweep", a.sweep, 0.0f, 360.0f);
        },
        [&](Ellipse& e) {
            drag_vec2("Centre", e.center);
            ImGui::DragFloat("Semi-axis a", &e.semi_a, 0.002f, 0.01f, 1e6f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
            ImGui::DragFloat("Semi-axis b", &e.semi_b, 0.002f, 0.01f, 1e6f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
            drag_angle("Rotation", e.rotation);
        },
        [&](Path& p) { edit_path(app, p, coatable); },
    }, shape);
    edit_material_binding(app, shape_material_id(shape));
    if (const Material* material = find_material(app.scene(), shape_material_id(shape));
        material && material->kind == MaterialKind::Glass && !shape_is_closed(shape))
        ImGui::TextColored(color::error, "Glass fills a closed shape: on this open one it does nothing,\nand the shot cannot be saved.");
    if (std::string* surface = shape_surface_id(shape); surface && (coatable || !surface->empty())) {
        material_combo(app, "Surface", *surface, "the material's own");
        hint("What light meets at the outline, when that is not the glass itself: a mirror silvers the block. Of a glass "
             "only the roughness counts. The edges of a path can each have their own, under Vertices.");
    }
    if (!shape_is_closed(shape) || (body && body->kind != MaterialKind::Glass)) {
        bool own = false;
        const std::string& material_id = shape_material_id(shape);
        for_each_material_id(std::as_const(shape), [&](const std::string& id) { own = own || &id != &material_id; });
        if (own) ImGui::TextColored(color::error, "Only a closed shape of glass has a surface that is not its\nmaterial's: the shot cannot be saved.");
    }
}

void edit_light(Light& light) {
    std::visit(overloaded{
        [&](PointLight& l) {
            drag_vec2("Position", l.position);
            drag_intensity("Intensity", l.intensity);
            edit_spectrum(l.spectrum);
        },
        [&](SegmentLight& l) {
            drag_vec2("A", l.a);
            drag_vec2("B", l.b);
            drag_intensity("Intensity", l.intensity);
            edit_spectrum(l.spectrum);
        },
        [&](NeonLight& l) {
            ImGui::DragFloat("Width", &l.width, 0.0005f, 1e-6f, 1e6f, "%.5f", ImGuiSliderFlags_AlwaysClamp);
            ImGui::DragFloat("Reach", &l.reach, 0.005f, 1e-6f, 1e6f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
            drag_intensity("Glow", l.glow);
            drag_intensity("Intensity", l.intensity);
            hint("Power per unit length. Glow controls how bright the line and halo look.");
            edit_spectrum(l.spectrum);
        },
        [&](ProjectorLight& l) {
            if (ImGui::BeginCombo("Start from", "Choose...")) {
                struct { const char* name; float radius, spread; ProjectorSource source; float softness; } const kinds[] = {
                    {"Beam", 0.03f, 0.10f, ProjectorSource::Line, 0.0f},
                    {"Spot", 0.03f, 0.50f, ProjectorSource::Line, 0.5f},
                    {"Laser", 0.015f, 0.02f, ProjectorSource::Line, 1.0f},
                    {"Parallel", 0.15f, 0.0f, ProjectorSource::Line, 0.0f},
                    {"Bulb", 0.05f, 0.50f, ProjectorSource::Ball, 0.3f},
                };
                for (const auto& k : kinds)
                    if (ImGui::Selectable(k.name)) {
                        l.source_radius = k.radius;
                        l.spread = k.spread;
                        l.source = k.source;
                        l.softness = k.softness;
                    }
                ImGui::EndCombo();
            }
            hint("Sets the shape of the beam; position, direction, intensity and spectrum stay.");
            drag_vec2("Position", l.position);
            float heading = std::atan2(l.direction.y, l.direction.x);
            if (drag_angle("Direction", heading, -360.0f, 360.0f)) l.direction = {std::cos(heading), std::sin(heading)};
            ImGui::DragFloat("Source radius", &l.source_radius, 0.001f, 0.0f, 1e6f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
            drag_angle("Spread", l.spread, 0.0f, 360.0f);
            hint("The full angle of the beam; 0 is collimated.");
            const char* const sources[] = {"Line", "Ball"};
            combo_enum("Source", l.source, sources, 2);
            ImGui::SliderFloat("Softness", &l.softness, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            hint("How much of the beam, from its edge inwards, fades out: 0 is a hard edge, 1 a bell.");
            drag_intensity("Intensity", l.intensity);
            edit_spectrum(l.spectrum);
        },
    }, light);
}

void edit_group(App& app, Group& group) {
    drag_vec2("Position", group.transform.translate);
    drag_angle("Rotation", group.transform.rotate);
    ImGui::DragFloat2("Scale", &group.transform.scale.x, 0.005f, 0.01f, 1e4f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::TextDisabled("%d shape(s), %d light(s)", (int)group.shapes.size(), (int)group.lights.size());
    if (ImGui::Button("Edit its members")) {
        app.editing_group = group.id;
        app.selection.clear();
    }
    ImGui::SameLine();
    if (ImGui::Button("Ungroup")) ungroup_selection(app);
}

void edit_material(Material& m) {
    const char* const kinds[] = {"Glass", "Mirror", "Splitter", "Diffuse", "Absorber"};
    // The numbers of the other kinds are kept, so trying one and coming back loses nothing.
    combo_enum("Kind", m.kind, kinds, 5);
    const auto colour = [&](const char* what) {
        edit_color("Colour", &m.color.r);
        hint(what);
    };
    const auto roughness = [&] {
        ImGui::SliderFloat("Roughness", &m.roughness, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        hint("Spreads the light about its exact direction: 0 not at all, 1 as widely as a diffuse surface.");
    };
    switch (m.kind) {
        case MaterialKind::Glass:
            ImGui::TextDisabled("Bends light at its surface; fades it inside.");
            // One of the catalogue, or a glass of its own two numbers.
            if (ImGui::BeginCombo("Glass", m.glass.empty() ? "Of its own" : m.glass.c_str())) {
                if (ImGui::Selectable("Of its own", m.glass.empty())) m.glass.clear();
                for (const Glass& glass : glasses()) {
                    if (ImGui::Selectable(glass.name, m.glass == glass.name)) set_glass(m, glass.name);
                    if (glass.what[0] != '\0' && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", glass.what);
                }
                ImGui::EndCombo();
            }
            hint("A real glass has its maker's index at every wavelength. Moving a number below makes it a glass of "
                 "its own again.");
            if (ImGui::SliderFloat("Index of refraction", &m.ior, 1.0f, 3.0f, "%.4f", ImGuiSliderFlags_AlwaysClamp))
                m.glass.clear();
            hint("For yellow light, at 587.6 nm.");
            if (ImGui::SliderFloat("Dispersion", &m.dispersion, 0.0f, 0.1f, "%.4f", ImGuiSliderFlags_AlwaysClamp))
                m.glass.clear();
            hint("How much higher the index is for blue (486.1 nm) than for red (656.3 nm): 0.008 is crown glass, "
                 "0.03 a dense flint.");
            slider_open("Absorption", m.absorption, 5.0f);
            hint("Per unit of distance inside: over 1 / absorption light falls to 1/e and white light takes on the colour.");
            colour("What white light becomes inside, with absorption above 0.");
            roughness();
            break;
        case MaterialKind::Mirror:
        case MaterialKind::Splitter:
            ImGui::TextDisabled(m.kind == MaterialKind::Mirror ? "Reflects a share of the light and absorbs the rest."
                                                               : "Reflects a share of the light and lets the rest through.");
            ImGui::SliderFloat("Reflectance", &m.reflectance, 0.0f, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
            colour("Tints what is reflected.");
            roughness();
            break;
        case MaterialKind::Diffuse:
            ImGui::TextDisabled("Scatters a share of the light every way and absorbs the rest.");
            ImGui::SliderFloat("Reflectance", &m.reflectance, 0.0f, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
            colour("Tints what is scattered.");
            break;
        case MaterialKind::Absorber:
            ImGui::TextDisabled("Stops all light.");
            if (m.fill > 0.0f) colour("Of its fill.");
            break;
    }
    ImGui::SeparatorText("Also");
    slider_open("Emission", m.emission, 10.0f);
    hint("Light its surface sends out, per unit of length. The inside of a closed shape shows as bright as its surface.");
    if (m.emission > 0.0f) {
        ImGui::PushID("emission"); // it has a colour of its own, beside the material's
        edit_spectrum(m.emission_spectrum);
        ImGui::PopID();
    }
    slider_open("Fill", m.fill, 10.0f);
    hint("Paints the inside of closed shapes of this material into the image, in its colour. A body takes a few tenths; "
         "the white-hot core of a lamp 1 and more.");
}

} // namespace

void draw_spectrum(LightSpectrum& spectrum) { edit_spectrum(spectrum); }

void draw_properties(App& app) {
    section("Properties");
    if (app.selection.empty()) {
        ImGui::TextDisabled("Nothing is selected.");
        return;
    }
    const ObjectRef ref = *app.selection.active();
    Scene& scene = app.scene();
    if (app.selection.items.size() > 1) ImGui::TextDisabled("%d objects selected; these are the last one's.", (int)app.selection.items.size());

    name_field("Id", ref.id, [&](const std::string& id) { return id_is_free(scene, id); },
               [&](const std::string& id) { rename_object(app, ref, id); });
    // The rename may just have happened: look the object up by what it is called now.
    const ObjectRef now = *app.selection.active();
    if (!now.group.empty()) ImGui::TextDisabled("In %s, in its coordinates.", now.group.c_str());
    if (Shape* shape = shape_at(scene, now)) edit_shape(app, *shape);
    else if (Light* light = light_at(scene, now)) edit_light(*light);
    else if (Group* group = group_at(scene, now)) edit_group(app, *group);
}

void draw_materials(App& app) {
    section("Materials");
    Scene& scene = app.scene();
    // The material of what has just been selected is the one shown: what is clicked is what is edited.
    const ObjectRef* active = app.selection.active();
    const Shape* selected = active ? shape_at(scene, *active) : nullptr;
    const std::string wears = selected ? active->group + "/" + active->id + "/" + shape_material_id(*selected) : std::string();
    if (wears != app.selection_wears) {
        app.selection_wears = wears;
        if (selected) app.material = shape_material_id(*selected);
    }
    if (!find_material(scene, app.material)) app.material = scene.materials.empty() ? std::string() : scene.materials.begin()->first;

    for (const auto& [id, material] : scene.materials) {
        ImGui::PushID(id.c_str());
        ImGui::ColorButton("##swatch", material_swatch(material), ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoPicker,
                           {ImGui::GetFontSize(), ImGui::GetFontSize()});
        ImGui::SameLine();
        const std::string label = id + "   (" + std::to_string(material_usage_count(scene, id)) + ")";
        if (ImGui::Selectable(label.c_str(), id == app.material)) app.material = id;
        ImGui::PopID();
    }

    if (ImGui::Button("New")) {
        app.material = next_scene_material_id(scene, "material");
        scene.materials[app.material] = mat_glass(1.56f, 0.038f, 0.3f);
    }
    Material* material = find_material(scene, app.material);
    if (!material) return;
    ImGui::SameLine();
    if (ImGui::Button("Duplicate")) {
        const std::string copy = next_scene_material_id(scene, app.material);
        scene.materials[copy] = *material;
        app.material = copy;
        return;
    }
    ImGui::SameLine();
    const int users = material_usage_count(scene, app.material);
    ImGui::BeginDisabled(users > 0);
    if (ImGui::Button("Delete")) {
        scene.materials.erase(app.material);
        app.material.clear();
        ImGui::EndDisabled();
        return;
    }
    ImGui::EndDisabled();
    if (users > 0 && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%d shape(s) use it", users);
    ImGui::SameLine();
    ImGui::BeginDisabled(app.selection.empty());
    if (ImGui::Button("Give to selection")) {
        for (const ObjectRef& ref : app.selection.items) {
            if (Shape* shape = shape_at(scene, ref)) shape_material_id(*shape) = app.material;
            else if (Group* group = group_at(scene, ref))
                for (Shape& member : group->shapes) shape_material_id(member) = app.material;
        }
    }
    ImGui::EndDisabled();

    ImGui::Spacing();
    name_field("Name", app.material, [&](const std::string& id) { return !id.empty() && !scene.materials.contains(id); },
               [&](const std::string& id) {
                   if (!rename_material(scene, app.material, id)) return;
                   if (app.visibility.solo && app.visibility.solo->material == app.material) app.visibility.solo->material = id;
                   app.material = id;
               });
    if (const int worn = material_usage_count(scene, app.material), chosen = shapes_wearing(scene, app.selection, app.material); chosen > 0 && worn > chosen) {
        ImGui::TextColored(color::warning, "%d other shape(s) wear it and change too.", worn - chosen);
        ImGui::SameLine();
        if (ImGui::SmallButton("Separate")) app.material = separate_material(scene, app.selection, app.material);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("Give selected shapes a copy wherever they use this material, including coatings and edges");
    }
    if (Material* current = find_material(scene, app.material)) edit_material(*current);
}

void draw_sky(App& app) {
    section("Sky");
    Sky& sky = app.scene().sky;
    ImGui::PushID("sky");
    slider_open("Intensity", sky.intensity, 1.0f);
    hint("Light the same from every side, as in a room evenly lit: this much at any point of empty space, in the unit a "
         "lamp of 1 gives 1 / (2 pi r) in. It lifts the dark without a lamp's shadows: a perfect mirror is not seen under "
         "it, glass shows as the more light it holds, and what takes light in has a soft dark about it.");
    if (sky.intensity > 0.0f) edit_spectrum(sky.spectrum);
    ImGui::PopID();
}
