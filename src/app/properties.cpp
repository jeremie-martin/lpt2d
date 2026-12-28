// The fields of the active object and of the material library.

#include "app.h"

#include "glass.h"
#include "lamp.h"
#include "widgets.h"

#include <imgui.h>

#include <algorithm>
#include <iterator>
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
    if (body && body->kind == MaterialKind::Glass && !shape_is_closed(shape))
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

void edit_material(Material& m, const BodyMaterials& bodies) {
    const char* const kinds[] = {"Glass", "Mirror", "Splitter", "Diffuse", "Absorber"};
    // The numbers of the other kinds are kept, so trying one and coming back loses nothing.
    if (ImGui::BeginCombo("Kind", kinds[(int)m.kind])) {
        if (ImGui::IsKeyReleased(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        for (int i = 0; i < (int)std::size(kinds); ++i) {
            const auto kind = (MaterialKind)i;
            const char* why = bodies.conflict(kind);
            ImGui::BeginDisabled(why != nullptr);
            if (ImGui::Selectable(kinds[i], m.kind == kind)) m.kind = kind;
            ImGui::EndDisabled();
            if (why && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", why);
        }
        ImGui::EndCombo();
    }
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
                if (ImGui::IsKeyReleased(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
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
}

// Keep whole names in the preview when possible, and show the complete list on hover.
void wearer_names(const Selection& users) {
    const float width = ImGui::GetContentRegionAvail().x;
    std::string names;
    for (const auto& ref : users.items) {
        const std::string next = names.empty() ? ref.id : names + ", " + ref.id;
        const float more = &ref == &users.items.back() ? 0 : ImGui::CalcTextSize(", ...").x;
        if (ImGui::CalcTextSize(next.c_str()).x + more > width) {
            names = names.empty() ? file_caption(ref.id, width) : names + ", ...";
            break;
        }
        names = next;
    }
    ImGui::TextDisabled("%s", names.c_str());
    if (!ImGui::IsItemHovered()) return;
    names.clear();
    for (const auto& ref : users.items) {
        if (!names.empty()) names += ", ";
        names += ref.id;
    }
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28);
    ImGui::TextUnformatted(names.c_str());
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

// All material edits go through these fields, whether reached from the library or a shape.
void material_fields(App& app, std::string id) {
    Scene& scene = app.scene();
    if (!find_material(scene, id)) {
        ImGui::TextColored(color::error, "Choose a material before saving.");
        return;
    }
    const Selection users = wearers(scene, id);
    const int total = (int)users.items.size();
    const int chosen = shapes_wearing(scene, app.selection, id);
    const bool library = app.selection.empty();

    if (library) {
        name_field("Material name", id, [&](const std::string& name) { return !name.empty() && !scene.materials.contains(name); },
                   [&](const std::string& name) {
                       if (!rename_material(scene, id, name)) return;
                       if (app.visibility.solo && app.visibility.solo->material == id) app.visibility.solo->material = name;
                       app.inspected_material = app.material = id = name;
                   });
    }
    if (!total) {
        ImGui::TextDisabled("Unused. Drag its row onto a shape to apply it.");
    } else {
        const std::string count = std::to_string(total) + (total == 1 ? " shape" : " shapes");
        const FramePresence presence = in_frame(scene, users, frame_bounds(app.doc.shot), app.visibility);
        if (presence == FramePresence::Outside)
            ImGui::TextColored(color::warning, "On %s, %soutside the frame", count.c_str(), total > 1 ? "all " : "");
        else if (presence == FramePresence::Hidden)
            ImGui::TextColored(color::warning, "Every shape in the frame using this is hidden.");
        if (chosen != total) {
            if (ImGui::Button(("Select " + count).c_str())) {
                app.selection = users;
                app.editing_group = users.common_group();
            }
            ImGui::SetItemTooltip("Select every shape using this material, including coatings and edges. F fits the selection.");
            if (library) {
                ImGui::SameLine();
                wearer_names(users);
            }
        } else if (presence == FramePresence::Outside && !app.free_view) {
            ImGui::TextDisabled("Press F to fit the selection.");
        }
    }
    if (chosen > 0 && total > chosen) {
        const int others = total - chosen;
        ImGui::TextColored(color::warning, "Edits also change %d other %s.", others, others == 1 ? "shape" : "shapes");
        ImGui::SameLine();
        if (ImGui::SmallButton("Separate")) {
            const auto copy = separate_material(scene, app.selection, id);
            if (app.inspected_material == id) app.inspected_material = copy;
            else app.material = copy;
            return;
        }
        ImGui::SetItemTooltip("Give the selection its own copy on every matching body, coating and edge.");
    }

    Material& material = scene.materials.at(id);
    edit_material(material, body_materials(scene, users, id));
    if (!ImGui::TreeNode("More")) return;
    slider_open("Emission", material.emission, 10.0f);
    hint("Light its surface sends out, per unit of length. The inside of a closed shape shows as bright as its surface.");
    if (material.emission > 0.0f) {
        ImGui::PushID("emission");
        edit_spectrum(material.emission_spectrum);
        ImGui::PopID();
    }
    slider_open("Fill", material.fill, 10.0f);
    hint("Paints the inside of closed shapes of this material into the image, in its colour. A body takes a few tenths, "
         "the white-hot core of a lamp 1 and more.");
    if (library) {
        if (ImGui::Button("Duplicate")) {
            const auto copy = next_scene_material_id(scene, id);
            scene.materials[copy] = material;
            app.material = app.inspected_material = copy;
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(total > 0);
        if (ImGui::Button("Delete")) {
            scene.materials.erase(id);
            app.material.clear();
            app.inspected_material.clear();
        }
        ImGui::EndDisabled();
        if (total > 0 && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Only unused materials can be deleted.");
    }
    ImGui::TreePop();
}

void selection_material(App& app, const BodyMaterials& bodies) {
    if (bodies.count == 0) return;
    Scene& scene = app.scene();
    const bool mixed = bodies.common.empty();
    const std::string label = bodies.count == 1 ? "Material" : "Apply to " + std::to_string(bodies.count) + " shapes";
    std::string id = bodies.common;
    if (material_combo(app, label.c_str(), id, nullptr, &bodies)) {
        if (assign_material(scene, app.selection, id)) {
            app.material = id;
            app.inspected_material.clear();
        }
        return;
    }
    if (mixed && bodies.open && bodies.coated)
        ImGui::TextWrapped("An open shape and coated glass cannot share a body material.");

    // Everything these shapes wear, body, coating or edge: one click shows it below.
    std::vector<std::string> worn;
    for (const auto& [name, material] : scene.materials)
        if (shapes_wearing(scene, app.selection, name) > 0) worn.push_back(name);
    std::string shown = app.inspected_material;
    if (std::ranges::find(worn, shown) == worn.end()) shown = mixed ? worn.front() : bodies.common;
    if (worn.size() > 1) {
        for (const auto& name : worn) {
            ImGui::PushID(name.c_str());
            ImGui::ColorButton("##swatch", material_swatch(scene.materials.at(name)),
                               ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoPicker, {ImGui::GetFontSize(), ImGui::GetFontSize()});
            ImGui::SameLine();
            const bool coating = std::ranges::find(bodies.surfaces, name) != bodies.surfaces.end();
            if (ImGui::Selectable((name + (coating ? "   coating or edge" : "")).c_str(), name == shown)) app.inspected_material = shown = name;
            if (ImGui::IsItemHovered()) app.linked = wearers(scene, name);
            ImGui::PopID();
        }
        ImGui::Separator();
    }
    app.material = shown;
    material_fields(app, shown);
}

void object_fields(App& app) {
    const ObjectRef ref = *app.selection.active();
    Scene& scene = app.scene();
    name_field("Id", ref.id, [&](const std::string& id) { return id_is_free(scene, id); },
               [&](const std::string& id) { rename_object(app, ref, id); });
    const ObjectRef now = *app.selection.active();
    if (!now.group.empty()) ImGui::TextDisabled("In %s, in its coordinates.", now.group.c_str());
    if (Shape* shape = shape_at(scene, now)) edit_shape(app, *shape);
    else if (Light* light = light_at(scene, now)) edit_light(*light);
    else if (Group* group = group_at(scene, now)) edit_group(app, *group);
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

} // namespace

void draw_spectrum(LightSpectrum& spectrum) { edit_spectrum(spectrum); }

void draw_properties(App& app) {
    if (app.selection.empty()) {
        if (app.inspected_material.empty()) {
            section("Scene");
            ImGui::TextWrapped("Shift-click shapes to give them one material.");
            ImGui::TextWrapped("Click a material to see where it is used, or drag it onto a shape.");
            draw_sky(app);
        } else {
            section("Material");
            material_fields(app, app.inspected_material);
        }
        return;
    }

    if (app.selection.items.size() > 1) {
        section((std::to_string(app.selection.items.size()) + " objects selected").c_str());
        selection_material(app, body_materials(app.scene(), app.selection));
        if (ImGui::TreeNode("active", "Last selected (%s)", app.selection.active()->id.c_str())) {
            object_fields(app);
            ImGui::TreePop();
        }
    } else {
        section("Properties");
        object_fields(app);
        const auto bodies = body_materials(app.scene(), app.selection);
        if (bodies.count) {
            ImGui::Separator();
            selection_material(app, bodies);
        }
    }
}
