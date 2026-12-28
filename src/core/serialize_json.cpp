#include "serialize.h"

#include "color.h"
#include "geometry.h"
#include "glass.h"
#include "scene.h"

#include <nlohmann/json.hpp>

#include <stddef.h>
#include <stdint.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <exception>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {

using Json = nlohmann::ordered_json;
constexpr int SHOT_JSON_VERSION = 18;

[[noreturn]] void fail(std::string message) { throw std::runtime_error(std::move(message)); }

// Every authored number is a float: written with the fewest digits that read
// back as the same float (0.3, not the 0.30000001192092896 it is as a double).
void shorten_numbers(Json& json) {
    if (json.is_number_float()) {
        char text[32];
        const auto end = std::to_chars(text, text + sizeof text, json.get<float>()).ptr;
        double value = 0.0;
        std::from_chars(text, end, value);
        json = value;
    } else if (json.is_structured()) {
        for (auto& child : json)
            shorten_numbers(child);
    }
}

// Indented by two spaces, with a list of plain values on one line: a point, a colour or a
// vertex reads as one thing, and a list of them as one to a line.
void write_text(const Json& json, int depth, std::string& out) {
    const auto plain = [](const Json& value) { return !value.is_structured(); };
    const std::string inner((size_t)(depth + 1) * 2, ' '), outer((size_t)depth * 2, ' ');
    if (plain(json) || json.empty()) {
        out += json.dump();
    } else if (json.is_array() && std::all_of(json.begin(), json.end(), plain)) {
        out += '[';
        for (size_t i = 0; i < json.size(); ++i) out += (i ? ", " : "") + json[i].dump();
        out += ']';
    } else if (json.is_array()) {
        out += "[\n";
        for (size_t i = 0; i < json.size(); ++i) {
            out += inner;
            write_text(json[i], depth + 1, out);
            out += i + 1 < json.size() ? ",\n" : "\n";
        }
        out += outer + "]";
    } else {
        out += "{\n";
        size_t i = 0;
        for (const auto& [key, value] : json.items()) {
            out += inner + Json(key).dump() + ": ";
            write_text(value, depth + 1, out);
            out += ++i < json.size() ? ",\n" : "\n";
        }
        out += outer + "}";
    }
}

std::string text_of(Json json) {
    shorten_numbers(json);
    std::string out;
    write_text(json, 0, out);
    return out + "\n";
}

void expect_object(const Json& json, std::string_view context) {
    if (!json.is_object()) fail(std::string(context) + " must be an object");
}

void expect_array(const Json& json, std::string_view context) {
    if (!json.is_array()) fail(std::string(context) + " must be an array");
}

void reject_unknown_keys(const Json& json, std::initializer_list<std::string_view> allowed,
                         std::string_view context) {
    expect_object(json, context);
    for (const auto& [key, _] : json.items()) {
        bool ok = false;
        for (std::string_view candidate : allowed)
            if (candidate == key) { ok = true; break; }
        if (!ok) fail("unknown key in " + std::string(context) + ": " + key);
    }
}

const Json& require_key(const Json& json, std::string_view key, std::string_view context) {
    expect_object(json, context);
    auto it = json.find(std::string(key));
    if (it == json.end())
        fail(std::string(context) + " requires key: " + std::string(key));
    return *it;
}

const Json* find_key(const Json& json, std::string_view key) {
    if (!json.is_object()) return nullptr;
    auto it = json.find(std::string(key));
    return it == json.end() ? nullptr : &*it;
}

std::string read_string(const Json& json, std::string_view context) {
    if (!json.is_string()) fail(std::string(context) + " must be a string");
    return json.get<std::string>();
}

float read_float(const Json& json, std::string_view context) {
    if (!json.is_number()) fail(std::string(context) + " must be a number");
    return json.get<float>();
}

template <typename T = int>
T read_int(const Json& json, std::string_view context) {
    if (!json.is_number_integer())
        fail(std::string(context) + " must be an integer");
    const bool fits = json.is_number_unsigned() ? std::in_range<T>(json.get<uint64_t>())
                                                : std::in_range<T>(json.get<int64_t>());
    if (!fits) fail(std::string(context) + " is out of range");
    return json.get<T>();
}

Vec2 read_vec2(const Json& json, std::string_view context) {
    expect_array(json, context);
    if (json.size() != 2) fail(std::string(context) + " must contain exactly 2 numbers");
    return {read_float(json[0], std::string(context) + "[0]"),
            read_float(json[1], std::string(context) + "[1]")};
}

std::array<float, 3> read_triple(const Json& json, std::string_view context) {
    expect_array(json, context);
    if (json.size() != 3) fail(std::string(context) + " must contain exactly 3 numbers");
    return {read_float(json[0], std::string(context) + "[0]"),
            read_float(json[1], std::string(context) + "[1]"),
            read_float(json[2], std::string(context) + "[2]")};
}

Bounds read_bounds(const Json& json, std::string_view context) {
    expect_array(json, context);
    if (json.size() != 4) fail(std::string(context) + " must contain exactly 4 numbers");
    return {{read_float(json[0], std::string(context) + "[0]"),
             read_float(json[1], std::string(context) + "[1]")},
            {read_float(json[2], std::string(context) + "[2]"),
             read_float(json[3], std::string(context) + "[3]")}};
}

std::string read_required_string(const Json& json, std::string_view key, std::string_view context) {
    return read_string(require_key(json, key, context), std::string(context) + "." + std::string(key));
}

float read_required_float(const Json& json, std::string_view key, std::string_view context) {
    return read_float(require_key(json, key, context), std::string(context) + "." + std::string(key));
}

Json vec2_json(Vec2 value) { return Json::array({value.x, value.y}); }
Json bounds_json(const Bounds& value) { return Json::array({value.min.x, value.min.y, value.max.x, value.max.y}); }

SeedMode read_seed_mode(const Json& json, std::string_view context) {
    const std::string value = read_string(json, context);
    if (auto parsed = parse_seed_mode(value)) return *parsed;
    fail("invalid seed mode: " + value);
}

ProjectorSource read_projector_source(const Json& json, std::string_view context) {
    const std::string value = read_string(json, context);
    if (auto parsed = parse_projector_source(value)) return *parsed;
    fail("invalid projector source: " + value);
}

Vec3 read_color(const Json& json, std::string_view context) {
    const auto rgb = read_triple(json, context);
    return {rgb[0], rgb[1], rgb[2]};
}

Json color_json(Vec3 c) { return Json::array({c.r, c.g, c.b}); }

LightSpectrum read_light_spectrum(const Json& json, std::string_view context);
Json write_light_spectrum(const LightSpectrum& spectrum);

// Each kind of material is written with the fields that mean something for
// it, and read with exactly those.
Material read_material(const Json& json, std::string_view context) {
    expect_object(json, context);
    const std::string type = read_required_string(json, "type", context);
    const auto kind = parse_material_kind(type);
    if (!kind) fail(std::string(context) + ".type must be one of glass, mirror, splitter, diffuse, absorber");
    Material m;
    m.kind = *kind;
    const auto color = [&] { m.color = read_color(require_key(json, "color", context), std::string(context) + ".color"); };
    switch (m.kind) {
        case MaterialKind::Glass:
            // A glass of the catalogue by its name, or any other by its two numbers.
            if (json.contains("glass")) {
                reject_unknown_keys(json, {"type", "glass", "absorption", "color", "roughness", "emission", "emission_spectrum", "fill"}, context);
                const std::string name = read_required_string(json, "glass", context);
                if (!set_glass(m, name)) fail(std::string(context) + ": " + unknown_glass(name));
            } else {
                reject_unknown_keys(json, {"type", "ior", "dispersion", "absorption", "color", "roughness", "emission", "emission_spectrum", "fill"},
                                    context);
                m.ior = read_required_float(json, "ior", context);
                m.dispersion = read_required_float(json, "dispersion", context);
            }
            m.absorption = read_required_float(json, "absorption", context);
            color();
            m.roughness = read_required_float(json, "roughness", context);
            break;
        case MaterialKind::Mirror:
        case MaterialKind::Splitter:
            reject_unknown_keys(json, {"type", "reflectance", "color", "roughness", "emission", "emission_spectrum", "fill"}, context);
            m.reflectance = read_required_float(json, "reflectance", context);
            color();
            m.roughness = read_required_float(json, "roughness", context);
            break;
        case MaterialKind::Diffuse:
            reject_unknown_keys(json, {"type", "reflectance", "color", "emission", "emission_spectrum", "fill"}, context);
            m.reflectance = read_required_float(json, "reflectance", context);
            color();
            break;
        case MaterialKind::Absorber:
            reject_unknown_keys(json, {"type", "color", "emission", "emission_spectrum", "fill"}, context);
            color();
            break;
    }
    m.emission = read_required_float(json, "emission", context);
    // Left out, it is the even white of LightSpectrum.
    if (const Json* spectrum = find_key(json, "emission_spectrum"))
        m.emission_spectrum = read_light_spectrum(*spectrum, std::string(context) + ".emission_spectrum");
    m.fill = read_required_float(json, "fill", context);
    return m;
}

Json write_material(const Material& m) {
    Json json = Json::object();
    json["type"] = material_kind_to_string(m.kind);
    switch (m.kind) {
        case MaterialKind::Glass:
            if (!m.glass.empty()) {
                json["glass"] = m.glass;
            } else {
                json["ior"] = m.ior;
                json["dispersion"] = m.dispersion;
            }
            json["absorption"] = m.absorption;
            json["color"] = color_json(m.color);
            json["roughness"] = m.roughness;
            break;
        case MaterialKind::Mirror:
        case MaterialKind::Splitter:
            json["reflectance"] = m.reflectance;
            json["color"] = color_json(m.color);
            json["roughness"] = m.roughness;
            break;
        case MaterialKind::Diffuse:
            json["reflectance"] = m.reflectance;
            json["color"] = color_json(m.color);
            break;
        case MaterialKind::Absorber:
            json["color"] = color_json(m.color);
            break;
    }
    json["emission"] = m.emission;
    if (m.emission_spectrum != LightSpectrum{}) json["emission_spectrum"] = write_light_spectrum(m.emission_spectrum);
    json["fill"] = m.fill;
    return json;
}

std::string read_shape_material_id(const Json& json,
                                   const std::map<std::string, Material>& materials,
                                   std::string_view context) {
    if (json.contains("material"))
        fail("inline shape materials are no longer supported; use material_id");
    const std::string mid = read_required_string(json, "material_id", context);
    if (mid.empty()) fail("material_id must be a non-empty string");
    if (!materials.contains(mid)) fail("unknown material_id: " + mid);
    return mid;
}

// The surface a closed shape has besides its material: written only when it has one.
std::string read_surface_id(const Json& json, const std::map<std::string, Material>& materials, std::string_view context) {
    const std::string id = read_string(json, context);
    if (id.empty()) fail(std::string(context) + " must be a non-empty string; leave it out for the material's own surface");
    if (!materials.contains(id)) fail("unknown surface_id: " + id);
    return id;
}

void read_line(const Json& json, std::vector<PathVertex>& points, bool& is_closed, std::string_view context,
               const std::map<std::string, Material>* materials = nullptr) {
    const Json& vertices = require_key(json, "vertices", context);
    expect_array(vertices, std::string(context) + ".vertices");
    for (size_t i = 0; i < vertices.size(); ++i) {
        // [x, y], [x, y, radius] or [x, y, "smooth"], and after the corner (a radius of 0 is a
        // sharp one) the surface of the edge that sets out from the vertex, if it has its own.
        const std::string where = std::string(context) + ".vertices[" + std::to_string(i) + "]";
        const Json& entry = vertices[i];
        if (!entry.is_array() || entry.size() < 2 || entry.size() > 4)
            fail(where + " must be [x, y], [x, y, radius] or [x, y, \"smooth\"], or either of the last two and a surface_id");
        PathVertex vertex;
        vertex.at = {read_float(entry[0], where + "[0]"), read_float(entry[1], where + "[1]")};
        if (entry.size() >= 3) {
            if (entry[2].is_string()) {
                if (entry[2].get<std::string>() != "smooth")
                    fail(where + "[2] must be a radius or \"smooth\"");
                vertex.smooth = true;
            } else {
                vertex.radius = read_float(entry[2], where + "[2]");
            }
        }
        if (entry.size() == 4) {
            if (!materials) fail(where + " cannot have a surface on a neon light");
            vertex.surface_id = read_surface_id(entry[3], *materials, where + "[3]");
        }
        points.push_back(vertex);
    }
    const Json& closed = require_key(json, "closed", context);
    if (!closed.is_boolean()) fail(std::string(context) + ".closed must be true or false");
    is_closed = closed.get<bool>();
}

Json write_vertices(const std::vector<PathVertex>& points) {
    Json vertices = Json::array();
    for (const PathVertex& v : points) {
        Json entry = Json::array({v.at.x, v.at.y});
        if (v.smooth) entry.push_back("smooth");
        else if (v.radius > 0.0f || !v.surface_id.empty()) entry.push_back(v.radius);
        if (!v.surface_id.empty()) entry.push_back(v.surface_id);
        vertices.push_back(std::move(entry));
    }
    return vertices;
}

Shape read_shape(const Json& json, const std::map<std::string, Material>& materials,
                 std::string_view context) {
    const std::string type = read_required_string(json, "type", context);
    const std::string id = read_required_string(json, "id", context);
    if (id.empty()) fail("shape ids must be non-empty");
    const std::string material_id = read_shape_material_id(json, materials, context);
    std::string surface_id;
    if (const Json* surface = find_key(json, "surface_id"))
        surface_id = read_surface_id(*surface, materials, std::string(context) + ".surface_id");
    if (type == "circle") {
        reject_unknown_keys(json, {"id", "type", "center", "radius", "material_id", "surface_id"}, context);
        Circle circle{id, {}, 0.1f, material_id, surface_id};
                circle.center = read_vec2(require_key(json, "center", context), std::string(context) + ".center");
                circle.radius = read_required_float(json, "radius", context);
        return circle;
    }
    if (type == "segment") {
        reject_unknown_keys(json, {"id", "type", "a", "b", "material_id"}, context);
        Segment segment{id, {}, {}, material_id};
                segment.a = read_vec2(require_key(json, "a", context), std::string(context) + ".a");
                segment.b = read_vec2(require_key(json, "b", context), std::string(context) + ".b");
        return segment;
    }
    if (type == "arc") {
        reject_unknown_keys(json, {"id", "type", "center", "radius", "angle_start", "sweep",
                                   "material_id"}, context);
        Arc arc{id, {}, 0.1f, 0.0f, TWO_PI, material_id};
                arc.center = read_vec2(require_key(json, "center", context), std::string(context) + ".center");
                arc.radius = read_required_float(json, "radius", context);
                arc.angle_start = normalize_angle(read_required_float(json, "angle_start", context));
                arc.sweep = read_required_float(json, "sweep", context);
        return arc;
    }
    if (type == "ellipse") {
        reject_unknown_keys(json, {"id", "type", "center", "semi_a", "semi_b", "rotation",
                                   "material_id", "surface_id"}, context);
        Ellipse ellipse{id, {}, 0.2f, 0.1f, 0.0f, material_id, surface_id};
                ellipse.center = read_vec2(require_key(json, "center", context), std::string(context) + ".center");
                ellipse.semi_a = read_required_float(json, "semi_a", context);
                ellipse.semi_b = read_required_float(json, "semi_b", context);
                ellipse.rotation = read_required_float(json, "rotation", context);
        return ellipse;
    }
    if (type == "path") {
        reject_unknown_keys(json, {"id", "type", "vertices", "closed", "material_id", "surface_id"}, context);
        Path path;
        path.id = id;
        path.material_id = material_id;
        path.surface_id = surface_id;
        read_line(json, path.vertices, path.closed, context, &materials);
        if (const std::string fault = path_fault(path); !fault.empty())
            fail(std::string(context) + ": " + fault);
        return path;
    }
    fail("unknown shape type: " + type);
}

Json write_shape(const Shape& shape) {
    Json written = std::visit(overloaded{
        [&](const Circle& value) {
            Json json = {{"id", value.id}, {"type", "circle"}, {"center", vec2_json(value.center)},
                         {"radius", value.radius}, {"material_id", value.material_id}};
            return json;
        },
        [&](const Segment& value) {
            Json json = {{"id", value.id}, {"type", "segment"}, {"a", vec2_json(value.a)},
                         {"b", vec2_json(value.b)}, {"material_id", value.material_id}};
            return json;
        },
        [&](const Arc& value) {
            Json json = {{"id", value.id}, {"type", "arc"}, {"center", vec2_json(value.center)},
                         {"radius", value.radius}, {"angle_start", value.angle_start},
                         {"sweep", value.sweep}, {"material_id", value.material_id}};
            return json;
        },
        [&](const Ellipse& value) {
            Json json = {{"id", value.id}, {"type", "ellipse"}, {"center", vec2_json(value.center)},
                         {"semi_a", value.semi_a}, {"semi_b", value.semi_b},
                         {"rotation", value.rotation}, {"material_id", value.material_id}};
            return json;
        },
        [&](const Path& value) {
            Json json = {{"id", value.id}, {"type", "path"}, {"vertices", write_vertices(value.vertices)},
                         {"closed", value.closed}, {"material_id", value.material_id}};
            return json;
        },
    }, shape);
    if (const std::string* surface = shape_surface_id(shape); surface && !surface->empty()) written["surface_id"] = *surface;
    return written;
}

LightSpectrum read_light_spectrum(const Json& json, std::string_view context) {
    expect_object(json, context);
    const std::string type = read_required_string(json, "type", context);
    if (type == "range") {
        reject_unknown_keys(json, {"type", "wavelength_min", "wavelength_max"}, context);
        const float lo = read_required_float(json, "wavelength_min", context);
        const float hi = read_required_float(json, "wavelength_max", context);
        LightSpectrum spectrum;
        spectrum.wavelength_min = lo;
        spectrum.wavelength_max = hi;
        return spectrum;
    }
    if (type == "color") {
        reject_unknown_keys(json, {"type", "color"}, context);
        return light_spectrum_color(read_color(require_key(json, "color", context), std::string(context) + ".color"));
    }
    if (type == "blackbody") {
        reject_unknown_keys(json, {"type", "temperature"}, context);
        const float kelvin = read_required_float(json, "temperature", context);
        return light_spectrum_blackbody(kelvin);
    }
    if (type == "lines") {
        // Each line as [wavelength, width, weight].
        reject_unknown_keys(json, {"type", "lines"}, context);
        const Json& lines = require_key(json, "lines", context);
        if (!lines.is_array()) fail(std::string(context) + ".lines must be a list");
        LightSpectrum spectrum = light_spectrum_lines({});
        for (const Json& line : lines) {
            if (!line.is_array() || line.size() != 3 || !line[0].is_number() || !line[1].is_number() || !line[2].is_number())
                fail(std::string(context) + ".lines must hold [wavelength, width, weight] each");
            spectrum.lines.push_back({line[0].get<float>(), line[1].get<float>(), line[2].get<float>()});
        }
        return spectrum;
    }
    fail(std::string(context) + ".type must be one of range, color, blackbody, lines");
}

Json write_light_spectrum(const LightSpectrum& spectrum) {
    switch (spectrum.type) {
        case LightSpectrumType::Color: return Json{{"type", "color"}, {"color", color_json(spectrum.color)}};
        case LightSpectrumType::Blackbody: return Json{{"type", "blackbody"}, {"temperature", spectrum.temperature}};
        case LightSpectrumType::Lines: {
            Json lines = Json::array();
            for (const SpectralLine& line : spectrum.lines) lines.push_back(Json::array({line.wavelength, line.width, line.weight}));
            return Json{{"type", "lines"}, {"lines", std::move(lines)}};
        }
        case LightSpectrumType::Range: break;
    }
    return Json{{"type", "range"},
                {"wavelength_min", spectrum.wavelength_min},
                {"wavelength_max", spectrum.wavelength_max}};
}

Light read_light(const Json& json, std::string_view context) {
    const std::string type = read_required_string(json, "type", context);
    const std::string id = read_required_string(json, "id", context);
    if (id.empty()) fail("light ids must be non-empty");
    if (type == "point") {
        reject_unknown_keys(json, {"id", "type", "position", "intensity", "spectrum"}, context);
        PointLight light{id, {}, 1.0f};
        light.position = read_vec2(require_key(json, "position", context), std::string(context) + ".position");
        light.intensity = read_required_float(json, "intensity", context);
        light.spectrum = read_light_spectrum(require_key(json, "spectrum", context), std::string(context) + ".spectrum");
        return light;
    }
    if (type == "segment") {
        reject_unknown_keys(json, {"id", "type", "a", "b", "intensity", "spectrum"}, context);
        SegmentLight light{id, {}, {}, 1.0f};
        light.a = read_vec2(require_key(json, "a", context), std::string(context) + ".a");
        light.b = read_vec2(require_key(json, "b", context), std::string(context) + ".b");
        light.intensity = read_required_float(json, "intensity", context);
        light.spectrum = read_light_spectrum(require_key(json, "spectrum", context), std::string(context) + ".spectrum");
        return light;
    }
    if (type == "neon") {
        reject_unknown_keys(json, {"id", "type", "vertices", "closed", "width", "intensity", "glow", "reach", "spectrum"}, context);
        NeonLight light;
        light.id = id;
        read_line(json, light.vertices, light.closed, context);
        light.width = read_required_float(json, "width", context);
        light.intensity = read_required_float(json, "intensity", context);
        light.glow = read_required_float(json, "glow", context);
        light.reach = read_required_float(json, "reach", context);
        light.spectrum = read_light_spectrum(require_key(json, "spectrum", context), std::string(context) + ".spectrum");
        return light;
    }
    if (type == "projector") {
        reject_unknown_keys(json, {"id", "type", "position", "direction", "source_radius", "spread",
                                                                       "source", "softness", "intensity", "spectrum"}, context);
        ProjectorLight light{id, {}, {1.0f, 0.0f}, 0.03f, 0.1f, ProjectorSource::Line, 0.0f, 1.0f};
        light.position = read_vec2(require_key(json, "position", context), std::string(context) + ".position");
        light.direction = read_vec2(require_key(json, "direction", context), std::string(context) + ".direction");
        light.source_radius = read_required_float(json, "source_radius", context);
        light.spread = read_required_float(json, "spread", context);
        light.source = read_projector_source(require_key(json, "source", context), std::string(context) + ".source");
        light.softness = read_required_float(json, "softness", context);
        light.intensity = read_required_float(json, "intensity", context);
        light.spectrum = read_light_spectrum(require_key(json, "spectrum", context), std::string(context) + ".spectrum");
        return light;
    }
    fail("unknown light type: " + type);
}

Json write_light(const Light& light) {
    return std::visit(overloaded{
        [](const PointLight& value) { return Json{{"id", value.id}, {"type", "point"}, {"position", vec2_json(value.position)},
                                                  {"intensity", value.intensity},
                                                  {"spectrum", write_light_spectrum(value.spectrum)}}; },
        [](const SegmentLight& value) { return Json{{"id", value.id}, {"type", "segment"}, {"a", vec2_json(value.a)},
                                                    {"b", vec2_json(value.b)}, {"intensity", value.intensity},
                                                    {"spectrum", write_light_spectrum(value.spectrum)}}; },
        [](const NeonLight& value) {
            return Json{{"id", value.id}, {"type", "neon"}, {"vertices", write_vertices(value.vertices)},
                        {"closed", value.closed}, {"width", value.width}, {"intensity", value.intensity},
                        {"glow", value.glow}, {"reach", value.reach}, {"spectrum", write_light_spectrum(value.spectrum)}};
        },
        [](const ProjectorLight& value) {
            return Json{{"id", value.id}, {"type", "projector"}, {"position", vec2_json(value.position)},
                        {"direction", vec2_json(value.direction)}, {"source_radius", value.source_radius},
                        {"spread", value.spread},
                        {"source", projector_source_to_string(value.source)},
                        {"softness", value.softness}, {"intensity", value.intensity},
                        {"spectrum", write_light_spectrum(value.spectrum)}};
        },
    }, light);
}

Transform2D read_transform(const Json& json, std::string_view context) {
    reject_unknown_keys(json, {"translate", "rotate", "scale"}, context);
    return {read_vec2(require_key(json, "translate", context), std::string(context) + ".translate"),
            read_required_float(json, "rotate", context),
            read_vec2(require_key(json, "scale", context), std::string(context) + ".scale")};
}

Json write_transform(const Transform2D& transform) {
    return Json{{"translate", vec2_json(transform.translate)}, {"rotate", transform.rotate},
                {"scale", vec2_json(transform.scale)}};
}

Group read_group(const Json& json, const std::map<std::string, Material>& materials,
                 std::string_view context) {
    reject_unknown_keys(json, {"id", "transform", "shapes", "lights"}, context);
    Group group;
    group.id = read_required_string(json, "id", context);
    if (group.id.empty()) fail("group ids must be non-empty");
    group.transform = read_transform(require_key(json, "transform", context), std::string(context) + ".transform");
    expect_array(require_key(json, "shapes", context), std::string(context) + ".shapes");
    for (size_t i = 0; i < json["shapes"].size(); ++i)
        group.shapes.push_back(read_shape(json["shapes"][i], materials,
                                          std::string(context) + ".shapes[" + std::to_string(i) + "]"));
    expect_array(require_key(json, "lights", context), std::string(context) + ".lights");
    for (size_t i = 0; i < json["lights"].size(); ++i)
        group.lights.push_back(read_light(json["lights"][i],
                                          std::string(context) + ".lights[" + std::to_string(i) + "]"));
    return group;
}

Json write_group(const Group& group) {
    Json shapes = Json::array();
    for (const Shape& shape : group.shapes) shapes.push_back(write_shape(shape));
    Json lights = Json::array();
    for (const Light& light : group.lights) lights.push_back(write_light(light));
    return Json{{"id", group.id}, {"transform", write_transform(group.transform)},
                {"shapes", std::move(shapes)}, {"lights", std::move(lights)}};
}

Camera2D read_camera(const Json& json, std::string_view context) {
    reject_unknown_keys(json, {"bounds", "center", "width"}, context);
    Camera2D camera;
    const bool has_bounds = json.contains("bounds");
    const bool has_center = json.contains("center");
    const bool has_width = json.contains("width");
    if (has_bounds && (has_center || has_width))
        fail(std::string(context) + " cannot mix bounds with center/width");
    if (has_bounds) {
        camera.bounds = read_bounds(json["bounds"], std::string(context) + ".bounds");
        return camera;
    }
    if (has_center != has_width)
        fail(std::string(context) + " requires both center and width, or neither");
    if (has_center) {
        camera.center = read_vec2(json["center"], std::string(context) + ".center");
        camera.width = read_float(json["width"], std::string(context) + ".width");
    }
    return camera;
}

Json write_camera(const Camera2D& camera) {
    // As Camera2D::resolve reads it: bounds first, then a width about a centre that is the
    // origin unless given; a centre without a width frames nothing, like no camera at all.
    if (camera.bounds) return Json{{"bounds", bounds_json(*camera.bounds)}};
    if (camera.width) return Json{{"center", vec2_json(camera.center.value_or(Vec2{0.0f, 0.0f}))}, {"width", *camera.width}};
    return Json::object();
}

Canvas read_canvas(const Json& json, std::string_view context) {
    reject_unknown_keys(json, {"width", "height"}, context);
    return {read_int(require_key(json, "width", context), std::string(context) + ".width"),
            read_int(require_key(json, "height", context), std::string(context) + ".height")};
}

Json write_canvas(const Canvas& canvas) { return Json{{"width", canvas.width}, {"height", canvas.height}}; }

Look read_look(const Json& json, std::string_view context) {
    reject_unknown_keys(json, {"style", "exposure", "depth", "color", "white", "white_softness", "glow", "glow_spread",
                               "background", "opacity", "warmth", "tint", "shadows", "highlights", "curve",
                               "shadow_tone", "highlight_tone"}, context);
    Look look;
    if (!find_key(json, "style"))
        fail(std::string(context) + R"( requires key: style. Add "style": "film" to keep the original look.)");
    const auto style = read_required_string(json, "style", context);
    if (auto parsed = parse_film_style(style)) look.style = *parsed;
    else fail("invalid film style: " + style);
    look.exposure = read_required_float(json, "exposure", context);
    look.depth = read_required_float(json, "depth", context);
    look.color = read_required_float(json, "color", context);
    look.white = read_required_float(json, "white", context);
    look.white_softness = read_required_float(json, "white_softness", context);
    look.glow = read_required_float(json, "glow", context);
    look.glow_spread = read_required_float(json, "glow_spread", context);
    look.background = read_triple(require_key(json, "background", context), std::string(context) + ".background");
    look.warmth = read_required_float(json, "warmth", context);
    look.tint = read_required_float(json, "tint", context);
    look.shadows = read_required_float(json, "shadows", context);
    look.highlights = read_required_float(json, "highlights", context);
    look.curve = read_triple(require_key(json, "curve", context), std::string(context) + ".curve");
    look.shadow_tone = read_vec2(require_key(json, "shadow_tone", context), std::string(context) + ".shadow_tone");
    look.highlight_tone = read_vec2(require_key(json, "highlight_tone", context), std::string(context) + ".highlight_tone");
    look.opacity = read_required_float(json, "opacity", context);
    if (const std::string fault = look_fault(look); !fault.empty()) fail("Invalid look: " + fault);
    return look;
}

Json write_look(const Look& look) {
    return Json{{"style", film_style_to_string(look.style)}, {"exposure", look.exposure}, {"depth", look.depth}, {"color", look.color},
                {"white", look.white}, {"white_softness", look.white_softness},
                {"glow", look.glow}, {"glow_spread", look.glow_spread},
                {"background", look.background}, {"opacity", look.opacity},
                {"warmth", look.warmth}, {"tint", look.tint}, {"shadows", look.shadows}, {"highlights", look.highlights},
                {"curve", look.curve}, {"shadow_tone", vec2_json(look.shadow_tone)}, {"highlight_tone", vec2_json(look.highlight_tone)}};
}

TraceDefaults read_trace(const Json& json, std::string_view context) {
    reject_unknown_keys(json, {"rays", "batch", "depth", "intensity", "seed_mode"}, context);
    TraceDefaults trace;
        trace.rays = read_int<int64_t>(require_key(json, "rays", context), std::string(context) + ".rays");
        trace.batch = read_int(require_key(json, "batch", context), std::string(context) + ".batch");
        trace.depth = read_int(require_key(json, "depth", context), std::string(context) + ".depth");
        trace.intensity = read_required_float(json, "intensity", context);
        trace.seed_mode = read_seed_mode(require_key(json, "seed_mode", context),
                                         std::string(context) + ".seed_mode");
    return trace;
}

Json write_trace(const TraceDefaults& trace) {
    return Json{{"rays", trace.rays}, {"batch", trace.batch}, {"depth", trace.depth},
                {"intensity", trace.intensity},
                {"seed_mode", seed_mode_to_string(trace.seed_mode)}};
}

Scene read_scene(const Json& root) {
    Scene scene;
    const Json& materials = require_key(root, "materials", "shot");
    expect_object(materials, "materials");
    for (const auto& [name, value] : materials.items()) {
        if (name.empty()) fail("material ids must be non-empty");
        scene.materials[name] = read_material(value, "materials." + name);
    }

    const Json& shapes = require_key(root, "shapes", "shot");
    expect_array(shapes, "shapes");
    for (size_t i = 0; i < shapes.size(); ++i)
        scene.shapes.push_back(read_shape(shapes[i], scene.materials,
                                          "shapes[" + std::to_string(i) + "]"));

    const Json& lights = require_key(root, "lights", "shot");
    expect_array(lights, "lights");
    for (size_t i = 0; i < lights.size(); ++i)
        scene.lights.push_back(read_light(lights[i], "lights[" + std::to_string(i) + "]"));

    const Json& sky = require_key(root, "sky", "shot");
    expect_object(sky, "sky");
    reject_unknown_keys(sky, {"intensity", "spectrum"}, "sky");
    scene.sky.intensity = read_float(require_key(sky, "intensity", "sky"), "sky.intensity");
    scene.sky.spectrum = read_light_spectrum(require_key(sky, "spectrum", "sky"), "sky.spectrum");

    const Json& groups = require_key(root, "groups", "shot");
    expect_array(groups, "groups");
    for (size_t i = 0; i < groups.size(); ++i)
        scene.groups.push_back(read_group(groups[i], scene.materials,
                                          "groups[" + std::to_string(i) + "]"));

    std::string error;
    if (!validate_scene(scene, &error)) fail("Invalid scene: " + error);
    return scene;
}

Json write_scene(const Scene& scene) {
    Json materials = Json::object();
    for (const auto& [name, material] : scene.materials) materials[name] = write_material(material);
    Json shapes = Json::array();
    for (const Shape& shape : scene.shapes) shapes.push_back(write_shape(shape));
    Json lights = Json::array();
    for (const Light& light : scene.lights) lights.push_back(write_light(light));
    Json groups = Json::array();
    for (const Group& group : scene.groups) groups.push_back(write_group(group));
    Json sky{{"intensity", scene.sky.intensity}, {"spectrum", write_light_spectrum(scene.sky.spectrum)}};
    return Json{{"materials", std::move(materials)}, {"shapes", std::move(shapes)},
                {"lights", std::move(lights)}, {"sky", std::move(sky)}, {"groups", std::move(groups)}};
}

Json parse_root(std::string_view json_content) {
    Json root = Json::parse(json_content, nullptr, false);
    if (root.is_discarded() || !root.is_object()) fail("Invalid JSON");
    return root;
}

void check_version(const Json& root) {
    const Json* version = find_key(root, "version");
    if (!version || (!version->is_number_integer() && !version->is_number_unsigned()))
        fail("Unsupported shot version");
    if (*version == Json(17))
        fail("Unsupported shot version 17 (expected 18). To bring it to 18, set \"version\" to 18 and look at the materials. "
             "An \"absorber\" has a \"color\" now, that of its fill: give it [1, 1, 1]. The light of one whose \"emission\" is "
             "above 0 no longer has its \"color\" but a spectrum of its own, white if none is given: to keep it as it was, give it "
             "\"emission_spectrum\": {\"type\": \"color\", \"color\": [r, g, b]} with the numbers of its \"color\". "
             "In the shot's look and in standalone presets, add \"style\": \"film\" and the seven "
             "neutral finishing fields from docs/AUTHORED.md#look: "
             "warmth, tint, shadows, highlights, curve, shadow_tone and highlight_tone.");
    // Compared as it is written, before it is made an int, which a large number would wrap to.
    if (*version != Json(SHOT_JSON_VERSION))
        fail("Unsupported shot version (expected " + std::to_string(SHOT_JSON_VERSION) + ")");
}

Shot read_authored_shot(const Json& root) {
    reject_unknown_keys(root, {"version", "name", "camera", "canvas", "look", "trace",
                               "materials", "shapes", "lights", "sky", "groups"}, "shot");
    check_version(root);
    Shot shot;
    shot.name = read_required_string(root, "name", "shot");
    shot.camera = read_camera(require_key(root, "camera", "shot"), "camera");
    shot.canvas = read_canvas(require_key(root, "canvas", "shot"), "canvas");
    shot.look = read_look(require_key(root, "look", "shot"), "look");
    shot.trace = read_trace(require_key(root, "trace", "shot"), "trace");
    if (auto why = framing_fault(shot.camera, shot.canvas); !why.empty()) fail(why);
    if (auto why = trace_fault(shot.trace.to_trace_config(), shot.trace.rays); !why.empty()) fail(why);
    shot.scene = read_scene(root);
    return shot;
}


Json write_shot(const Shot& shot) {
    Json json = Json::object();
    json["version"] = SHOT_JSON_VERSION;
    json["name"] = shot.name;
    json["camera"] = write_camera(shot.camera);
    json["canvas"] = write_canvas(shot.canvas);
    json["look"] = write_look(shot.look);
    json["trace"] = write_trace(shot.trace);
    Json scene = write_scene(shot.scene);
    json["materials"] = std::move(scene["materials"]);
    json["shapes"] = std::move(scene["shapes"]);
    json["lights"] = std::move(scene["lights"]);
    json["sky"] = std::move(scene["sky"]);
    json["groups"] = std::move(scene["groups"]);
    return json;
}

template <typename Fn>
std::optional<Shot> parse_shot(std::string_view json_content, std::string* error, Fn&& fn) {
    if (error) error->clear();
    try {
        return fn(parse_root(json_content));
    } catch (const std::exception& ex) {
        if (error) *error = ex.what();
        else std::cerr << ex.what() << "\n";
        return std::nullopt;
    }
}

} // namespace

bool save_shot_json(const Shot& shot, const std::string& path, std::string* error, SaveMode mode, std::string* published) {
    const auto fail = [&](std::string why) {
        if (error) *error = std::move(why);
        else std::cerr << why << "\n";
        return false;
    };
    if (error) error->clear();
    // What is written is what the loader accepts: a scene or a look it would refuse is not saved.
    std::string why;
    if (!validate_scene(shot.scene, &why)) return fail("Invalid scene: " + why);
    if (why = look_fault(shot.look); !why.empty()) return fail("Invalid look: " + why);
    return write_file(path, [&](std::ostream& out) {
        const std::string text = text_of(write_shot(shot));
        if (!try_load_shot_json_string(text, &why)) throw std::runtime_error(why);
        out << text;
    }, error, mode, published);
}

std::optional<Shot> try_load_shot_json_string(std::string_view json_content, std::string* error) {
    return parse_shot(json_content, error, [](const Json& root) { return read_authored_shot(root); });
}

std::string look_to_json(const Look& look) { return text_of(write_look(look)); }

std::optional<Look> try_parse_look_json(std::string_view json_content, std::string* error) {
    if (error) error->clear();
    try {
        return read_look(parse_root(json_content), "look");
    } catch (const std::exception& ex) {
        if (error) *error = ex.what();
        return std::nullopt;
    }
}

std::optional<Shot> try_load_shot_json(const std::string& path, std::string* error) {
    if (error) error->clear();
    std::ifstream file(path);
    if (!file) {
        if (error) *error = "Failed to open " + path;
        else std::cerr << "Failed to open " << path << "\n";
        return std::nullopt;
    }
    std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return try_load_shot_json_string(content, error);
}

Shot load_shot_json(const std::string& path) {
    std::string error;
    if (auto shot = try_load_shot_json(path, &error)) return std::move(*shot);
    throw std::runtime_error(path + ": " + error);
}
