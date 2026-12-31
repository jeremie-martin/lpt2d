#include "scene.h"

#include "glass.h"
#include "outline.h"

#include <cmath>
#include <initializer_list>
#include <limits>
#include <set>
#include <string>
#include <type_traits>

namespace {

bool finite(Vec2 p) { return std::isfinite(p.x) && std::isfinite(p.y); }

// What is wrong with a number that has a range, or nothing.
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

std::string framing_fault(const Camera2D& camera, const Canvas& canvas) {
    if (canvas.width < 1) return "canvas.width must be positive";
    if (canvas.height < 1) return "canvas.height must be positive";
    if (camera.bounds || camera.width) {
        if (std::string fault = view_fault(camera.resolve(canvas.aspect(), {})); !fault.empty()) return "camera " + fault;
    }
    return {};
}

std::string view_fault(const Bounds& view) {
    const Vec2 size = view.max - view.min;
    return finite(view.min) && finite(size) && size.x > 0 && size.y > 0 ? "" : "must have finite, positive width and height";
}

std::string trace_fault(const TraceConfig& trace, int64_t rays) {
    if (rays < 0 || rays > kMostRays) return "trace.rays must be between 0 and 2^32 (4294967296)";
    if (trace.batch_size < 1) return "trace.batch must be positive";
    if (trace.depth < 1) return "trace.depth must be positive";
    return out_of("trace.intensity", trace.intensity, 0, kMost, ">= 0");
}
