#include "scene.h"

#include "glass.h"
#include "outline.h"

#include <algorithm>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <set>
#include <string>
#include <type_traits>
#include <utility>

namespace {

template <typename Fn>
void for_each_shape(Scene& scene, Fn&& fn) {
    for (auto& shape : scene.shapes) fn(shape);
    for (auto& group : scene.groups)
        for (auto& shape : group.shapes)
            fn(shape);
}

template <typename Fn>
void for_each_shape(const Scene& scene, Fn&& fn) {
    for (const auto& shape : scene.shapes) fn(shape);
    for (const auto& group : scene.groups)
        for (const auto& shape : group.shapes)
            fn(shape);
}

template <typename Fn>
void for_each_light(Scene& scene, Fn&& fn) {
    for (auto& light : scene.lights) fn(light);
    for (auto& group : scene.groups)
        for (auto& light : group.lights)
            fn(light);
}

template <typename Fn>
void for_each_light(const Scene& scene, Fn&& fn) {
    for (const auto& light : scene.lights) fn(light);
    for (const auto& group : scene.groups)
        for (const auto& light : group.lights)
            fn(light);
}

template <typename Variant>
bool entity_has_id(const Variant& entity, std::string_view id) {
    return std::visit([&](const auto& value) {
        return value.id == id;
    }, entity);
}

std::set<std::string> collect_entity_ids(const Scene& scene) {
    std::set<std::string> ids;
    for_each_shape(scene, [&](const Shape& shape) {
        std::visit([&](const auto& value) {
            if (!value.id.empty()) ids.insert(value.id);
        }, shape);
    });
    for_each_light(scene, [&](const Light& light) {
        std::visit([&](const auto& value) {
            if (!value.id.empty()) ids.insert(value.id);
        }, light);
    });
    for (const auto& group : scene.groups)
        if (!group.id.empty())
            ids.insert(group.id);
    return ids;
}

// Names an entity that has no id; one that has an id keeps it, whatever it is.
template <typename T>
void ensure_entity_id(T& entity, std::string_view prefix, std::set<std::string>& used_ids) {
    if (!entity.id.empty())
        return;
    std::string base = prefix.empty() ? "entity" : std::string(prefix);
    for (int suffix = 0;; ++suffix) {
        std::string candidate = base + "_" + std::to_string(suffix);
        if (used_ids.insert(candidate).second) {
            entity.id = std::move(candidate);
            return;
        }
    }
}

bool finite(Vec2 p) { return std::isfinite(p.x) && std::isfinite(p.y); }

} // namespace

std::string shape_fault(const Shape& shape) {
    return std::visit(overloaded{
        [&](const Circle& c) -> std::string {
            if (!finite(c.center)) return "center must be finite";
            if (!(c.radius > 0.0f) || !std::isfinite(c.radius)) return "radius must be > 0";
            return {};
        },
        [&](const Segment& s) -> std::string {
            if (!finite(s.a) || !finite(s.b)) return "a and b must be finite";
            return {};
        },
        [&](const Arc& a) -> std::string {
            if (!finite(a.center)) return "center must be finite";
            if (!(a.radius > 0.0f) || !std::isfinite(a.radius)) return "radius must be > 0";
            if (!std::isfinite(a.angle_start) || !(a.sweep >= 0.0f) || !(a.sweep <= TWO_PI + 1e-4f))
                return "sweep must be between 0 and a full turn";
            return {};
        },
        [&](const Ellipse& e) -> std::string {
            if (!finite(e.center) || !std::isfinite(e.rotation)) return "center and rotation must be finite";
            if (!(e.semi_a > 0.0f) || !(e.semi_b > 0.0f) || !std::isfinite(e.semi_a) || !std::isfinite(e.semi_b))
                return "semi_a and semi_b must be > 0";
            return {};
        },
        [](const Path& p) { return path_fault(p); },
    }, shape);
}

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

// What is wrong with a number that has a range, or nothing.
namespace {

std::string out_of(const char* name, float v, float lo, float hi, const char* range) {
    return v >= lo && v <= hi ? std::string() : std::string(name) + " must be " + range;
}

std::string first_of(std::initializer_list<std::string> faults) {
    for (const std::string& fault : faults)
        if (!fault.empty()) return fault;
    return {};
}

constexpr float kMost = std::numeric_limits<float>::max();

std::string above_zero(const char* name, float v) {
    return v > 0.0f && v <= kMost ? std::string() : std::string(name) + " must be > 0";
}

std::string color_fault(const char* name, Vec3 c) {
    for (float v : {c.r, c.g, c.b})
        if (!(v >= 0.0f && v <= 1.0f)) return std::string(name) + " must have each channel between 0 and 1";
    return {};
}

} // namespace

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

namespace {

// A glass that is one of the catalogue is that glass and has its numbers; one that is not
// has an index of at least 1 for every light there is.
std::string index_fault(const Material& m) {
    if (!m.glass.empty()) {
        const Glass* glass = find_glass(m.glass);
        if (!glass) return unknown_glass(m.glass);
        if (m.ior != static_cast<float>(glass->ior) || m.dispersion != static_cast<float>(glass->dispersion))
            return "ior and dispersion are not those of glass '" + m.glass + "': name no glass to give your own";
        return {};
    }
    if (std::string fault = first_of({out_of("ior", m.ior, 1.0f, kMost, ">= 1"),
                                      out_of("dispersion", m.dispersion, 0.0f, kMost, ">= 0")});
        !fault.empty())
        return fault;
    if (cauchy_of(m.ior, m.dispersion).index(780.0) < 1.0)
        return "dispersion is too much for this ior: the index of red light would be under 1";
    return {};
}

std::string spectrum_fault(const LightSpectrum& s) {
    switch (s.type) {
        case LightSpectrumType::Range:
            if (!(s.wavelength_min >= 380.0f && s.wavelength_min <= s.wavelength_max && s.wavelength_max <= 780.0f))
                return "spectrum must have 380 <= wavelength_min <= wavelength_max <= 780";
            return {};
        case LightSpectrumType::Color: return color_fault("spectrum.color", s.color);
        case LightSpectrumType::Blackbody:
            return out_of("spectrum.temperature", s.temperature, 500.0f, 40000.0f, "between 500 and 40000 kelvin");
        case LightSpectrumType::Lines: {
            if (s.lines.empty() || s.lines.size() > kMostSpectralLines) return "spectrum must have from 1 to 16 lines";
            float all = 0.0f;
            for (const SpectralLine& line : s.lines) {
                if (std::string fault =
                        first_of({out_of("a line's wavelength", line.wavelength, 380.0f, 780.0f, "between 380 and 780"),
                                  out_of("a line's width", line.width, 0.0f, 400.0f, "between 0 and 400"),
                                  out_of("a line's weight", line.weight, 0.0f, kMost, ">= 0")});
                    !fault.empty())
                    return "spectrum: " + fault;
                all += line.weight;
            }
            return all > 0.0f ? std::string() : std::string("spectrum must have a line of some weight");
        }
    }
    return {};
}

} // namespace

std::string material_fault(const Material& m) {
    std::string kind;
    switch (m.kind) {
        case MaterialKind::Glass:
            kind = first_of({index_fault(m), out_of("absorption", m.absorption, 0.0f, kMost, ">= 0"),
                             color_fault("color", m.color),
                             out_of("roughness", m.roughness, 0.0f, 1.0f, "between 0 and 1")});
            break;
        case MaterialKind::Mirror:
        case MaterialKind::Splitter:
            kind = first_of({out_of("reflectance", m.reflectance, 0.0f, 1.0f, "between 0 and 1"), color_fault("color", m.color),
                             out_of("roughness", m.roughness, 0.0f, 1.0f, "between 0 and 1")});
            break;
        case MaterialKind::Diffuse:
            kind = first_of({out_of("reflectance", m.reflectance, 0.0f, 1.0f, "between 0 and 1"), color_fault("color", m.color)});
            break;
        case MaterialKind::Absorber: kind = color_fault("color", m.color); break;
    }
    const std::string emitted = spectrum_fault(m.emission_spectrum);
    return first_of({kind, out_of("emission", m.emission, 0.0f, kMost, ">= 0"), emitted.empty() ? emitted : "emission_" + emitted,
                     out_of("fill", m.fill, 0.0f, kMost, ">= 0")});
}

std::string look_fault(const Look& look) {
    if (!film_style_to_string(look.style)) return "invalid film style";
    const auto& [low, mid, high] = look.curve;
    if (!(0 < low && low < mid && mid < high && high < 1))
        return "curve must have three increasing values strictly between 0 and 1";
    if (!(look.shadow_tone.length() <= 1)) return "shadow_tone must be inside the unit disc";
    if (!(look.highlight_tone.length() <= 1)) return "highlight_tone must be inside the unit disc";
    return first_of({out_of("warmth", look.warmth, -1, 1, "between -1 and 1"),
                     out_of("tint", look.tint, -1, 1, "between -1 and 1"),
                     out_of("shadows", look.shadows, -2, 2, "between -2 and 2"),
                     out_of("highlights", look.highlights, -3, 3, "between -3 and 3"),
                     out_of("exposure", look.exposure, -kMost, kMost, "finite"),
                     out_of("depth", look.depth, 0.0f, kMost, ">= 0"), out_of("color", look.color, 0.0f, kMost, ">= 0"),
                     above_zero("white", look.white), above_zero("white_softness", look.white_softness),
                     out_of("glow", look.glow, 0.0f, kMost, ">= 0"),
                     out_of("glow_spread", look.glow_spread, 0.0f, 1.0f, "between 0 and 1"),
                     color_fault("background", {look.background[0], look.background[1], look.background[2]}),
                     out_of("opacity", look.opacity, 0.0f, 1.0f, "between 0 and 1")});
}

std::string light_fault(const Light& light) {
    return std::visit([](const auto& l) -> std::string {
        using T = std::decay_t<decltype(l)>;
        if constexpr (std::is_same_v<T, SegmentLight>) {
            if (!finite(l.a) || !finite(l.b)) return "a and b must be finite";
        } else if constexpr (!std::is_same_v<T, NeonLight>) { // its line is checked as a path
            if (!finite(l.position)) return "position must be finite";
        }
        std::string own;
        if constexpr (std::is_same_v<T, NeonLight>) {
            own = first_of({path_fault(l.path()), above_zero("width", l.width), above_zero("reach", l.reach),
                            out_of("glow", l.glow, 0.0f, kMost, ">= 0")});
            for (const PathVertex& v : l.vertices)
                if (!v.surface_id.empty()) return std::string("neon has no surface");
            if (own.empty() && trace_outline(l.path()).pieces.empty()) own = "neon needs a line of positive length";
        }
        if constexpr (std::is_same_v<T, ProjectorLight>) {
            if (!finite(l.direction)) return "direction must be finite";
            if (l.direction == Vec2{}) return "direction must have a length";
            own = first_of({out_of("source_radius", l.source_radius, 0.0f, kMost, ">= 0"),
                            out_of("spread", l.spread, 0.0f, TWO_PI, "an angle between 0 and 2 pi"),
                            out_of("softness", l.softness, 0.0f, 1.0f, "between 0 and 1")});
        }
        return first_of({own, out_of("intensity", l.intensity, 0.0f, kMost, ">= 0"), spectrum_fault(l.spectrum)});
    }, light);
}

std::string scene_fault(const Scene& scene) {
    std::string why;
    const auto named = [](const char* kind, const std::string& id) {
        return std::string(kind) + (id.empty() ? "" : " " + id) + ": ";
    };
    for (const auto& [material_id, material] : scene.materials) {
        if (!why.empty()) break;
        if (const std::string fault = material_fault(material); !fault.empty())
            why = named("material", material_id) + fault;
    }
    for_each_shape(scene, [&](const Shape& shape) {
        std::visit([&](const auto& value) {
            if (!why.empty()) return;
            if (value.material_id.empty()) why = "shape material_id must be non-empty";
            else if (!scene.materials.contains(value.material_id)) why = "unknown material_id: " + value.material_id;
            else if (const std::string fault = shape_fault(shape); !fault.empty()) why = named("shape", value.id) + fault;
            else if (scene.materials.at(value.material_id).kind == MaterialKind::Glass && !shape_is_closed(shape))
                why = named("shape", value.id) + "glass fills a closed shape (a circle, an ellipse or a closed path), "
                                                 "and this one is open";
        }, shape);
        if (!why.empty()) return;
        // What is bound besides the material is a surface.
        const std::string& body = shape_material_id(shape);
        for_each_material_id(shape, [&](const std::string& id) {
            if (&id == &body || !why.empty()) return;
            if (!scene.materials.contains(id)) why = "unknown surface_id: " + id;
            else if (!shape_is_closed(shape) || scene.materials.at(body).kind != MaterialKind::Glass)
                why = named("shape", shape_id(shape)) + "only a closed shape of glass has a surface that is not its material's";
        });
    });
    for_each_light(scene, [&](const Light& light) {
        std::visit([&](const auto& value) {
            if (!why.empty()) return;
            if (const std::string fault = light_fault(light); !fault.empty()) why = named("light", value.id) + fault;
        }, light);
    });
    if (why.empty())
        if (const std::string fault = first_of({out_of("intensity", scene.sky.intensity, 0.0f, kMost, ">= 0"),
                                                spectrum_fault(scene.sky.spectrum)});
            !fault.empty())
            why = "sky: " + fault;
    for (const Group& group : scene.groups) {
        if (!why.empty()) break;
        const Transform2D& t = group.transform;
        const bool finite = std::isfinite(t.translate.x) && std::isfinite(t.translate.y) && std::isfinite(t.rotate) &&
                            std::isfinite(t.scale.x) && std::isfinite(t.scale.y);
        if (!finite) why = named("group", group.id) + "transform must be finite";
        else if (t.scale.x == 0.0f || t.scale.y == 0.0f) why = named("group", group.id) + "scale must not be 0";
    }
    return why;
}

bool validate_scene(const Scene& scene, std::string* error) {
    // The first thing wrong with the scene; found whether or not the caller wants to read it.
    std::string why;
    std::set<std::string> used_ids;
    // Shapes, lights and groups share one set of names; materials have their own.
    const auto name = [&](const char* kind, const std::string& id, bool entity) {
        if (!why.empty()) return;
        if (id.empty()) why = std::string(kind) + " ids must be non-empty";
        else if (entity && !used_ids.insert(id).second) why = "duplicate entity id: " + id;
    };
    for (const auto& [material_id, material] : scene.materials) name("material", material_id, false);
    for_each_shape(scene, [&](const Shape& shape) { name("shape", shape_id(shape), true); });
    for_each_light(scene, [&](const Light& light) { name("light", light_id(light), true); });
    for (const auto& group : scene.groups) name("group", group.id, true);
    if (why.empty()) why = scene_fault(scene);
    if (error) *error = why;
    return why.empty();
}

void ensure_scene_entity_ids(Scene& scene) {
    std::set<std::string> used_ids = collect_entity_ids(scene); // the names that are taken, wherever they are
    for_each_shape(scene, [&](Shape& shape) {
        std::visit([&](auto& value) {
            ensure_entity_id(value, shape_type_name(shape), used_ids);
        }, shape);
    });
    for_each_light(scene, [&](Light& light) {
        std::visit([&](auto& value) {
            ensure_entity_id(value, light_type_name(light), used_ids);
        }, light);
    });
    for (auto& group : scene.groups)
        ensure_entity_id(group, "group", used_ids);
}

Shape* find_shape_in(std::vector<Shape>& shapes, std::string_view id) {
    if (id.empty()) return nullptr;
    for (auto& shape : shapes)
        if (entity_has_id(shape, id))
            return &shape;
    return nullptr;
}

const Shape* find_shape_in(const std::vector<Shape>& shapes, std::string_view id) {
    return find_shape_in(const_cast<std::vector<Shape>&>(shapes), id);
}

Light* find_light_in(std::vector<Light>& lights, std::string_view id) {
    if (id.empty()) return nullptr;
    for (auto& light : lights)
        if (entity_has_id(light, id))
            return &light;
    return nullptr;
}

const Light* find_light_in(const std::vector<Light>& lights, std::string_view id) {
    return find_light_in(const_cast<std::vector<Light>&>(lights), id);
}

Shape* find_shape(Scene& scene, std::string_view id) {
    if (id.empty()) return nullptr;
    Shape* result = nullptr;
    for_each_shape(scene, [&](Shape& shape) {
        if (!result && entity_has_id(shape, id))
            result = &shape;
    });
    return result;
}

const Shape* find_shape(const Scene& scene, std::string_view id) {
    return find_shape(const_cast<Scene&>(scene), id);
}

Light* find_light(Scene& scene, std::string_view id) {
    if (id.empty()) return nullptr;
    Light* result = nullptr;
    for_each_light(scene, [&](Light& light) {
        if (!result && entity_has_id(light, id))
            result = &light;
    });
    return result;
}

const Light* find_light(const Scene& scene, std::string_view id) {
    return find_light(const_cast<Scene&>(scene), id);
}

Group* find_group(Scene& scene, std::string_view id) {
    if (id.empty()) return nullptr;
    for (auto& group : scene.groups)
        if (group.id == id)
            return &group;
    return nullptr;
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

std::string framing_fault(const Camera2D& camera, const Canvas& canvas) {
    if (canvas.width < 1) return "canvas.width must be positive";
    if (canvas.height < 1) return "canvas.height must be positive";
    if (camera.bounds || camera.width) {
        const Bounds view = camera.resolve(canvas.aspect(), {});
        const Vec2 size = view.max - view.min;
        if (!finite(size) || size.x <= 0 || size.y <= 0)
            return "camera must have finite, positive width and height";
    }
    return {};
}

std::string trace_fault(const TraceConfig& trace, int64_t rays) {
    if (rays < 0) return "trace.rays must be >= 0";
    if (trace.batch_size < 1) return "trace.batch must be positive";
    if (trace.depth < 1) return "trace.depth must be positive";
    return out_of("trace.intensity", trace.intensity, 0, kMost, ">= 0");
}

Bounds Camera2D::resolve(float aspect, const Bounds& fallback) const {
    if (bounds) return *bounds;
    if (width) {
        Vec2 c = center.value_or(Vec2{0, 0});
        float hw = *width / 2.0f;
        float hh = hw / aspect;
        return {{c.x - hw, c.y - hh}, {c.x + hw, c.y + hh}};
    }
    return fallback;
}

TraceConfig TraceDefaults::to_trace_config(int frame) const {
    return {
        .batch_size = batch,
        .depth = depth,
        .intensity = intensity,
        .seed_mode = seed_mode,
        .frame = frame,
    };
}

ViewportXform viewport_xform(const Bounds& bounds, int width, int height) {
    const Vec2 size = bounds.max - bounds.min;
    if (size.x <= 0.0f || size.y <= 0.0f || width <= 0 || height <= 0)
        return {1.0f, 0.0f, 0.0f};
    const float s = std::min((float)width / size.x, (float)height / size.y);
    return {s, ((float)width - size.x * s) * 0.5f, ((float)height - size.y * s) * 0.5f};
}
