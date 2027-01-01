#include "scene.h"

#include "glass.h"
#include "outline.h"

#include <algorithm>
#include <cstdio>
#include <set>
#include <string>
#include <utility>

namespace {

std::set<std::string> collect_entity_ids(const Scene& scene) {
    std::set<std::string> ids;
    const auto add = [&](const std::string& id) {
        if (!id.empty()) ids.insert(id);
    };
    for_each_shape(scene, [&](const Shape& shape) { add(shape_id(shape)); });
    for_each_light(scene, [&](const Light& light) { add(light_id(light)); });
    for (const auto& group : scene.groups) add(group.id);
    return ids;
}

// Names an entity that has no id; one that has an id keeps it, whatever it is.
void ensure_entity_id(std::string& id, std::string_view prefix, std::set<std::string>& used_ids) {
    if (!id.empty())
        return;
    std::string base = prefix.empty() ? "entity" : std::string(prefix);
    for (int suffix = 0;; ++suffix) {
        std::string candidate = base + "_" + std::to_string(suffix);
        if (used_ids.insert(candidate).second) {
            id = std::move(candidate);
            return;
        }
    }
}

} // namespace

bool shape_is_closed(const Shape& shape) {
    return std::visit(overloaded{
        [](const Circle&) { return true; },
        [](const Ellipse&) { return true; },
        [](const Path& p) { return p.closed && p.vertices.size() >= 3; },
        [](const auto&) { return false; },
    }, shape);
}

std::string shape_type_name(const Shape& shape) {
    return std::visit(overloaded{
        [](const Circle&) { return std::string{"circle"}; },
        [](const Segment&) { return std::string{"segment"}; },
        [](const Arc&) { return std::string{"arc"}; },
        [](const Ellipse&) { return std::string{"ellipse"}; },
        [](const Path&) { return std::string{"path"}; },
    }, shape);
}

std::string light_type_name(const Light& light) {
    return std::visit(overloaded{
        [](const PointLight&) { return std::string{"point_light"}; },
        [](const SegmentLight&) { return std::string{"segment_light"}; },
        [](const NeonLight&) { return std::string{"neon_light"}; },
        [](const ProjectorLight&) { return std::string{"projector_light"}; },
    }, light);
}

std::string next_scene_entity_id(const Scene& scene, std::string_view prefix) {
    std::set<std::string> used_ids = collect_entity_ids(scene);
    std::string base = prefix.empty() ? "entity" : std::string(prefix);
    int suffix = 0;
    while (true) {
        std::string candidate = base + "_" + std::to_string(suffix++);
        if (!used_ids.contains(candidate))
            return candidate;
    }
}

std::optional<Material> mat_glass(std::string_view name, float absorption) {
    Material m{.kind = MaterialKind::Glass, .absorption = absorption};
    if (!set_glass(m, name)) return std::nullopt;
    return m;
}

bool set_glass(Material& m, std::string_view name) {
    const Glass* glass = find_glass(name);
    if (!glass) return false;
    m.glass = glass->name;
    m.ior = static_cast<float>(glass->ior);
    m.dispersion = static_cast<float>(glass->dispersion);
    return true;
}

LightSpectrum used_fields(const LightSpectrum& s) {
    switch (s.type) {
        case LightSpectrumType::Range: return {.wavelength_min = s.wavelength_min, .wavelength_max = s.wavelength_max};
        case LightSpectrumType::Color: return light_spectrum_color(s.color);
        case LightSpectrumType::Blackbody: return light_spectrum_blackbody(s.temperature);
        case LightSpectrumType::Lines: return light_spectrum_lines(s.lines);
    }
    return s;
}

Material used_fields(const Material& m) {
    Material used{.kind = m.kind, .color = m.color, .emission = m.emission, .fill = m.fill,
                  .emission_spectrum = used_fields(m.emission_spectrum)};
    if (m.kind == MaterialKind::Glass) {
        used.ior = m.ior;
        used.dispersion = m.dispersion;
        used.absorption = m.absorption;
        used.glass = m.glass;
    } else if (m.kind != MaterialKind::Absorber) {
        used.reflectance = m.reflectance;
    }
    if (m.kind != MaterialKind::Diffuse && m.kind != MaterialKind::Absorber) used.roughness = m.roughness;
    return used;
}

void ensure_scene_entity_ids(Scene& scene) {
    std::set<std::string> used_ids = collect_entity_ids(scene); // the names that are taken, wherever they are
    for_each_shape(scene, [&](Shape& shape) {
        ensure_entity_id(shape_id(shape), shape_type_name(shape), used_ids);
    });
    for_each_light(scene, [&](Light& light) {
        ensure_entity_id(light_id(light), light_type_name(light), used_ids);
    });
    for (auto& group : scene.groups)
        ensure_entity_id(group.id, "group", used_ids);
}

static auto find_entity_in(auto& entities, std::string_view id) -> decltype(entities.data()) {
    if (id.empty()) return nullptr;
    const auto it = std::ranges::find_if(entities, [&](const auto& entity) {
        return std::visit([&](const auto& value) { return value.id == id; }, entity);
    });
    return it == entities.end() ? nullptr : &*it;
}

Shape* find_shape_in(std::vector<Shape>& shapes, std::string_view id) {
    return find_entity_in(shapes, id);
}

const Shape* find_shape_in(const std::vector<Shape>& shapes, std::string_view id) {
    return find_entity_in(shapes, id);
}

Light* find_light_in(std::vector<Light>& lights, std::string_view id) {
    return find_entity_in(lights, id);
}

const Light* find_light_in(const std::vector<Light>& lights, std::string_view id) {
    return find_entity_in(lights, id);
}

Shape* find_shape(Scene& scene, std::string_view id) {
    if (auto* shape = find_shape_in(scene.shapes, id)) return shape;
    for (auto& group : scene.groups)
        if (auto* shape = find_shape_in(group.shapes, id)) return shape;
    return nullptr;
}

const Shape* find_shape(const Scene& scene, std::string_view id) {
    return find_shape(const_cast<Scene&>(scene), id);
}

Light* find_light(Scene& scene, std::string_view id) {
    if (auto* light = find_light_in(scene.lights, id)) return light;
    for (auto& group : scene.groups)
        if (auto* light = find_light_in(group.lights, id)) return light;
    return nullptr;
}

const Light* find_light(const Scene& scene, std::string_view id) {
    return find_light(const_cast<Scene&>(scene), id);
}

Group* find_group(Scene& scene, std::string_view id) {
    if (id.empty()) return nullptr;
    const auto it = std::ranges::find(scene.groups, id, &Group::id);
    return it == scene.groups.end() ? nullptr : &*it;
}

const Group* find_group(const Scene& scene, std::string_view id) {
    return find_group(const_cast<Scene&>(scene), id);
}

Material* find_material(Scene& scene, std::string_view id) {
    if (id.empty()) return nullptr;
    if (auto it = scene.materials.find(std::string(id)); it != scene.materials.end())
        return &it->second;
    return nullptr;
}

const Material* find_material(const Scene& scene, std::string_view id) {
    return find_material(const_cast<Scene&>(scene), id);
}

bool shape_uses_material(const Shape& shape, std::string_view material_id) {
    bool uses = false;
    for_each_material_id(shape, [&](const std::string& id) { uses = uses || id == material_id; });
    return uses;
}

bool uses_emissive_material(const Shape& shape, const MaterialMap& materials) {
    bool glows = false;
    for_each_material_id(shape, [&](const std::string& id) { glows = glows || resolve_material_id(id, materials).emission > 0.0f; });
    return glows;
}

std::vector<std::string> glowing_materials(const Scene& scene) {
    // A closed body shines through its inside even when coated. A coating or edge
    // must survive on the outline: a default can be overridden everywhere.
    std::set<std::string> glowing;
    for_each_shape(scene, [&](const Shape& shape) {
        if (!uses_emissive_material(shape, scene.materials)) return;
        const auto& id = shape_material_id(shape);
        const Material& body = resolve_material_id(id, scene.materials);
        if (body.emission > 0.0f && shape_is_closed(shape)) glowing.insert(id);
        const auto add_surface = [&](const std::string& edge) {
            const auto& surface = effective_surface_id(shape, body, edge);
            if (resolve_material_id(surface, scene.materials).emission > 0.0f) glowing.insert(surface);
        };
        if (std::holds_alternative<Circle>(shape) || std::holds_alternative<Ellipse>(shape)) {
            add_surface({});
        } else {
            for (const OutlinePiece& piece : trace_outline(shape).pieces) {
                add_surface(piece.surface_from);
                if (piece.surface_to != piece.surface_from) add_surface(piece.surface_to);
            }
        }
    });
    return {glowing.begin(), glowing.end()};
}

int material_usage_count(const Scene& scene, std::string_view material_id) {
    int count = 0;
    for_each_shape(scene, [&](const Shape& shape) { count += shape_uses_material(shape, material_id); });
    return count;
}

bool rename_material(Scene& scene, std::string_view old_name, std::string_view new_name, std::string* error) {
    // Copies: a caller may name the material by a string of the scene itself, which changes below.
    const std::string old_id(old_name), new_id(new_name);
    auto fail = [&](std::string message) {
        if (error) *error = std::move(message);
        return false;
    };

    if (old_id.empty() || new_id.empty())
        return fail("material ids must be non-empty");
    if (old_id == new_id)
        return find_material(scene, old_id) != nullptr || fail("unknown material_id: " + old_id);
    if (scene.materials.contains(new_id))
        return fail("duplicate material_id: " + new_id);

    auto it = scene.materials.find(old_id);
    if (it == scene.materials.end())
        return fail("unknown material_id: " + old_id);

    Material material = it->second;
    scene.materials.erase(it);
    scene.materials[new_id] = material;

    for_each_shape(scene, [&](Shape& shape) {
        for_each_material_id(shape, [&](std::string& id) {
            if (id == old_id) id = new_id;
        });
    });
    return true;
}

std::string next_scene_material_id(const Scene& scene, std::string_view base) {
    std::string stem = base.empty() ? "Material" : std::string(base);
    if (!scene.materials.contains(stem))
        return stem;

    char suffix[16];
    for (int n = 1; ; ++n) {
        std::snprintf(suffix, sizeof(suffix), ".%03d", n);
        std::string candidate = stem + suffix;
        if (!scene.materials.contains(candidate))
            return candidate;
    }
}

bool normalize_scene(Scene& scene, std::string* error) {
    ensure_scene_entity_ids(scene);
    return validate_scene(scene, error);
}

// ─── Common variant field accessors ───────────────────────────────

const std::string& shape_id(const Shape& s) {
    return std::visit([](const auto& v) -> const std::string& { return v.id; }, s);
}
std::string& shape_id(Shape& s) {
    return std::visit([](auto& v) -> std::string& { return v.id; }, s);
}
const std::string& light_id(const Light& l) {
    return std::visit([](const auto& v) -> const std::string& { return v.id; }, l);
}
std::string& light_id(Light& l) {
    return std::visit([](auto& v) -> std::string& { return v.id; }, l);
}
const std::string& shape_material_id(const Shape& s) {
    return std::visit([](const auto& v) -> const std::string& { return v.material_id; }, s);
}
std::string& shape_material_id(Shape& s) {
    return std::visit([](auto& v) -> std::string& { return v.material_id; }, s);
}
std::string* shape_surface_id(Shape& s) {
    return std::visit([](auto& v) -> std::string* {
        if constexpr (requires { v.surface_id; }) return &v.surface_id;
        else return nullptr;
    }, s);
}
const std::string* shape_surface_id(const Shape& s) { return shape_surface_id(const_cast<Shape&>(s)); }

const std::string& effective_surface_id(const Shape& shape, const Material& body, const std::string& edge) {
    if (body.kind == MaterialKind::Glass && shape_is_closed(shape)) {
        if (!edge.empty()) return edge;
        if (const auto* own = shape_surface_id(shape); own && !own->empty()) return *own;
    }
    return shape_material_id(shape);
}

void for_each_material_id(Shape& s, const std::function<void(std::string&)>& fn) {
    const auto give = [&](std::string& id) {
        if (!id.empty()) fn(id);
    };
    give(shape_material_id(s));
    if (std::string* surface = shape_surface_id(s)) give(*surface);
    if (Path* path = std::get_if<Path>(&s))
        for (PathVertex& v : path->vertices) give(v.surface_id);
}
void for_each_material_id(const Shape& s, const std::function<void(const std::string&)>& fn) {
    for_each_material_id(const_cast<Shape&>(s), [&](std::string& id) { fn(id); });
}

void add_box_walls(Scene& scene, float half_w, float half_h, std::string_view material_id) {
    // Named as the walls of the built-in scenes are, or after them if the scene has those already.
    const auto wall = [&](const char* name, Vec2 a, Vec2 b) {
        Segment s;
        s.id = find_shape(scene, name) || find_light(scene, name) || find_group(scene, name)
                   ? next_scene_entity_id(scene, name) : std::string(name);
        s.a = a;
        s.b = b;
        s.material_id = std::string(material_id);
        scene.shapes.push_back(std::move(s));
    };
    wall("wall_floor", {-half_w, -half_h}, {half_w, -half_h});
    wall("wall_ceiling", {half_w, half_h}, {-half_w, half_h});
    wall("wall_left", {-half_w, half_h}, {-half_w, -half_h});
    wall("wall_right", {half_w, -half_h}, {half_w, half_h});
}

// --- Shot types ---

std::optional<Bounds> Camera2D::resolve(float aspect) const {
    if (bounds) return bounds;
    if (width) {
        Vec2 c = center.value_or(Vec2{0, 0});
        float hw = *width / 2.0f;
        float hh = hw / aspect;
        return Bounds{{c.x - hw, c.y - hh}, {c.x + hw, c.y + hh}};
    }
    return std::nullopt;
}

TraceConfig TraceDefaults::to_trace_config(int frame) const {
    return {
        .batch_size = batch,
        .depth = depth,
        .intensity = intensity,
        .seed_mode = seed_mode,
        .frame = frame,
        .denoise = denoise,
    };
}

ViewportXform viewport_xform(const Bounds& bounds, int width, int height) {
    const Vec2 size = bounds.max - bounds.min;
    if (size.x <= 0.0f || size.y <= 0.0f || width <= 0 || height <= 0)
        return {1.0f, 0.0f, 0.0f};
    const float s = std::min((float)width / size.x, (float)height / size.y);
    return {s, ((float)width - size.x * s) * 0.5f, ((float)height - size.y * s) * 0.5f};
}
