// The fields of the active object and of the material library.

#include "app.h"

#include "color.h"
#include "widgets.h"

#include <imgui.h>

#include <algorithm>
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
    if (app.visibility.solo) renamed(*app.visibility.solo);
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
    const char* const types[] = {"Wavelength range", "Colour"};
    LightSpectrumType type = spectrum.type;
    if (combo_enum("Spectrum", type, types, 2)) {
        // A colour starts white and a range whole: neither is derived from the other.
        spectrum = type == LightSpectrumType::Range ? light_spectrum_range() : light_spectrum_color(1.0f, 1.0f, 1.0f);
    }
    if (spectrum.type == LightSpectrumType::Range) {
        ImGui::DragFloatRange2("Wavelengths", &spectrum.wavelength_min, &spectrum.wavelength_max, 1.0f, 380.0f, 780.0f, "%.0f nm", "%.0f nm",
                               ImGuiSliderFlags_AlwaysClamp);
    } else {
        float rgb[3] = {spectrum.linear_r, spectrum.linear_g, spectrum.linear_b};
        float white = spectrum.white_mix;
        bool changed = ImGui::ColorEdit3("Colour", rgb, ImGuiColorEditFlags_Float);
        changed |= ImGui::SliderFloat("White mix", &white, 0.0f, 1.0f, "%.2f");
        if (changed) spectrum = light_spectrum_color(rgb[0], rgb[1], rgb[2], white);
    }
}

void edit_material_binding(App& app, std::string& material_id) {
    const MaterialMap& library = app.scene().materials;
    const bool known = library.contains(material_id);
    if (ImGui::BeginCombo("Material", known ? material_id.c_str() : (material_id + " (missing)").c_str())) {
        for (const auto& [id, material] : library) {
            ImGui::ColorButton("##swatch", material_swatch(material), ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoPicker,
                               {ImGui::GetFontSize(), ImGui::GetFontSize()});
            ImGui::SameLine();
            if (ImGui::Selectable(id.c_str(), id == material_id)) material_id = id;
        }
        ImGui::EndCombo();
    }
    if (!known) ImGui::TextColored(color::error, "No such material in the library; the shot cannot be saved.");
    else if (app.material != material_id) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Edit")) app.material = material_id;
    }
}

void edit_polygon(Polygon& p) {
    if (ImGui::DragFloat("Corner radius", &p.corner_radius, 0.002f, 0.0f, 1e6f, "%.4f", ImGuiSliderFlags_AlwaysClamp) && !p.corner_radii.empty())
        p.corner_radii.assign(p.vertices.size(), p.corner_radius); // one radius for all again
    hint("Rounds every corner, inward and outward ones alike, as far as its edges allow. A vertex can have its own below.");
    drag_angle("Smooth below", p.smooth_angle, 0.0f, 180.0f);
    hint("Corners left on Auto that turn by less than this are smoothed: the outline curves through the edges' "
         "midpoints instead of turning at the vertex. Sharp and Smooth decide it for one vertex.");

    if (!ImGui::TreeNode("vertices", "Vertices (%d)", (int)p.vertices.size())) return;
    const char* const joins[] = {"Auto", "Sharp", "Smooth"};
    int insert_after = -1, remove = -1;
    for (int i = 0; i < (int)p.vertices.size(); ++i) {
        ImGui::PushID(i);
        ImGui::SetNextItemWidth(150 * ImGui::GetFontSize() / 15.0f);
        ImGui::DragFloat2("##at", &p.vertices[i].x, 0.005f, 0.0f, 0.0f, "%.4f");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(60 * ImGui::GetFontSize() / 15.0f);
        float radius = polygon_effective_corner_radius(p, i);
        if (ImGui::DragFloat("##radius", &radius, 0.002f, 0.0f, 1e6f, "r %.3f", ImGuiSliderFlags_AlwaysClamp)) set_corner_radius(p, i, radius);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(72 * ImGui::GetFontSize() / 15.0f);
        PolygonJoinMode mode = polygon_effective_join_mode(p, i);
        if (combo_enum("##join", mode, joins, 3)) set_join_mode(p, i, mode);
        ImGui::SameLine();
        if (ImGui::SmallButton("+")) insert_after = i;
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("Add a vertex half way to the next");
        ImGui::SameLine();
        ImGui::BeginDisabled(p.vertices.size() <= 3);
        if (ImGui::SmallButton("x")) remove = i;
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    if (insert_after >= 0) insert_vertex(p, insert_after);
    if (remove >= 0) remove_vertex(p, remove);
    ImGui::TreePop();
}

void edit_path(Path& path) {
    ImGui::Checkbox("Closed", &path.closed);
    if (!ImGui::TreeNode("points", "Points (%d)", (int)path.points.size())) return;
    for (int i = 0; i < (int)path.points.size(); ++i) {
        ImGui::PushID(i);
        ImGui::DragFloat2(i % 2 ? "control" : "on the curve", &path.points[i].x, 0.005f, 0.0f, 0.0f, "%.4f");
        ImGui::PopID();
    }
    // A path is a chain of curves, each adding a control point and an end.
    if (ImGui::SmallButton("Add a curve") && path.points.size() >= 2) {
        const Vec2 end = path.points.back(), step = end - path.points[path.points.size() - 2];
        path.points.push_back(end + step);
        path.points.push_back(end + step * 2.0f);
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(path.points.size() <= 3);
    if (ImGui::SmallButton("Remove the last")) path.points.resize(path.points.size() - 2);
    ImGui::EndDisabled();
    ImGui::TreePop();
}

void edit_shape(App& app, Shape& shape) {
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
        [&](Bezier& b) {
            drag_vec2("Start", b.p0);
            drag_vec2("Control", b.p1);
            drag_vec2("End", b.p2);
        },
        [&](Polygon& p) { edit_polygon(p); },
        [&](Ellipse& e) {
            drag_vec2("Centre", e.center);
            ImGui::DragFloat("Semi-axis a", &e.semi_a, 0.002f, 0.01f, 1e6f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
            ImGui::DragFloat("Semi-axis b", &e.semi_b, 0.002f, 0.01f, 1e6f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
            drag_angle("Rotation", e.rotation);
        },
        [&](Path& p) { edit_path(p); },
    }, shape);
    edit_material_binding(app, shape_material_id(shape));
}

void edit_light(Light& light) {
    std::visit(overloaded{
        [&](PointLight& l) {
            drag_vec2("Position", l.position);
            ImGui::DragFloat("Intensity", &l.intensity, 0.01f, 0.0f, 1e6f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
            edit_spectrum(l.spectrum);
        },
        [&](SegmentLight& l) {
            drag_vec2("A", l.a);
            drag_vec2("B", l.b);
            ImGui::DragFloat("Intensity", &l.intensity, 0.01f, 0.0f, 1e6f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
            edit_spectrum(l.spectrum);
        },
        [&](ProjectorLight& l) {
            if (ImGui::BeginCombo("Start from", "Choose...")) {
                // radius, spread, source, profile, softness
                struct { const char* name; float radius, spread; ProjectorSource source; ProjectorProfile profile; float softness; } const kinds[] = {
                    {"Beam", 0.03f, 0.10f, ProjectorSource::Line, ProjectorProfile::Uniform, 0.0f},
                    {"Spot", 0.03f, 0.50f, ProjectorSource::Line, ProjectorProfile::Soft, 0.5f},
                    {"Laser", 0.015f, 0.02f, ProjectorSource::Line, ProjectorProfile::Gaussian, 0.8f},
                    {"Parallel", 0.15f, 0.0f, ProjectorSource::Line, ProjectorProfile::Uniform, 0.0f},
                    {"Bulb", 0.05f, 0.50f, ProjectorSource::Ball, ProjectorProfile::Soft, 0.3f},
                };
                for (const auto& k : kinds)
                    if (ImGui::Selectable(k.name)) {
                        l.source_radius = k.radius;
                        l.spread = k.spread;
                        l.source = k.source;
                        l.profile = k.profile;
                        l.softness = k.softness;
                    }
                ImGui::EndCombo();
            }
            hint("Sets the shape of the beam; position, direction, intensity and spectrum stay.");
            drag_vec2("Position", l.position);
            float heading = std::atan2(l.direction.y, l.direction.x);
            if (drag_angle("Direction", heading, -360.0f, 360.0f)) l.direction = {std::cos(heading), std::sin(heading)};
            ImGui::DragFloat("Source radius", &l.source_radius, 0.001f, 0.0f, 1e6f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
            drag_angle("Spread", l.spread, 0.0f, 180.0f);
            hint("The full angle of the beam; 0 is collimated.");
            const char* const sources[] = {"Line", "Ball"};
            combo_enum("Source", l.source, sources, 2);
            const char* const profiles[] = {"Uniform", "Soft", "Gaussian"};
            combo_enum("Profile", l.profile, profiles, 3);
            ImGui::BeginDisabled(l.profile == ProjectorProfile::Uniform);
            ImGui::SliderFloat("Softness", &l.softness, 0.0f, 1.0f, "%.2f");
            ImGui::EndDisabled();
            ImGui::DragFloat("Intensity", &l.intensity, 0.01f, 0.0f, 1e6f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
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
    if (ImGui::BeginCombo("Start from", "Choose...")) {
        if (ImGui::Selectable("Glass")) m = mat_glass(1.5f, 20000.0f, 0.3f);
        if (ImGui::Selectable("Mirror")) m = mat_mirror(0.95f);
        if (ImGui::Selectable("Diffuse")) m = mat_diffuse(0.5f);
        if (ImGui::Selectable("Absorber")) m = mat_absorber();
        ImGui::EndCombo();
    }
    ImGui::SliderFloat("Index of refraction", &m.ior, 1.0f, 3.0f, "%.3f");
    ImGui::SliderFloat("Dispersion", &m.cauchy_b, 0.0f, 50000.0f, "%.0f");
    hint("Cauchy's B, in nm^2: the index is this much over the wavelength squared higher.");
    ImGui::SliderFloat("Transmission", &m.transmission, 0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Absorption", &m.absorption, 0.0f, 5.0f, "%.3f");
    hint("Per unit of distance travelled inside: light falls to 1/e over 1 / absorption.");
    ImGui::SliderFloat("Roughness", &m.roughness, 0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Metallic", &m.metallic, 0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Albedo", &m.albedo, 0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Emission", &m.emission, 0.0f, 10.0f, "%.3f", ImGuiSliderFlags_Logarithmic);

    bool coloured = m.spectral_c0 != 0.0f || m.spectral_c1 != 0.0f || m.spectral_c2 != 0.0f;
    const auto set_colour = [&](float r, float g, float b) {
        const SpectralCoeffs c = rgb_to_spectral(r, g, b);
        m.spectral_c0 = c.c0;
        m.spectral_c1 = c.c1;
        m.spectral_c2 = c.c2;
    };
    if (ImGui::Checkbox("Coloured", &coloured)) {
        if (coloured) set_colour(0.8f, 0.2f, 0.2f);
        else m.spectral_c0 = m.spectral_c1 = m.spectral_c2 = 0.0f;
    }
    if (coloured) {
        const Vec3 rgb = spectral_to_rgb(m.spectral_c0, m.spectral_c1, m.spectral_c2);
        float c[3] = {rgb.r, rgb.g, rgb.b};
        if (ImGui::ColorEdit3("Colour", c, ImGuiColorEditFlags_Float)) set_colour(c[0], c[1], c[2]);
    }
    ImGui::SliderFloat("Fill", &m.fill, 0.0f, 1.0f, "%.2f");
    hint("Paints the inside of closed shapes of this material into the image.");
}

} // namespace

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
        scene.materials[app.material] = mat_glass(1.5f, 20000.0f, 0.3f);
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
                   if (rename_material(scene, app.material, id)) app.material = id;
               });
    if (Material* current = find_material(scene, app.material)) edit_material(*current);
}
