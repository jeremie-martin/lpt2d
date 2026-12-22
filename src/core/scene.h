#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// --- Constants ---

inline constexpr float PI = 3.14159265358979f;
inline constexpr float TWO_PI = 2.0f * PI;
inline constexpr float INTERSECT_EPS = 1e-5f;
inline constexpr float SCATTER_EPS = 1e-4f;

// --- Math ---

struct Vec2 {
    float x = 0, y = 0;

    Vec2 operator+(Vec2 v) const { return {x + v.x, y + v.y}; }
    Vec2 operator-(Vec2 v) const { return {x - v.x, y - v.y}; }
    Vec2 operator*(float s) const { return {x * s, y * s}; }
    Vec2 operator/(float s) const { return {x / s, y / s}; }
    Vec2 operator-() const { return {-x, -y}; }

    float dot(Vec2 v) const { return x * v.x + y * v.y; }
    float length() const { return std::sqrt(x * x + y * y); }
    float length_sq() const { return x * x + y * y; }
    Vec2 normalized() const {
        float l = length();
        return l > 0 ? Vec2{x / l, y / l} : Vec2{0, 0};
    }
    Vec2 perp() const { return {-y, x}; }
    Vec2 reflect(Vec2 n) const { return *this - n * (2.0f * dot(n)); }

    bool operator==(const Vec2&) const = default;
};

inline Vec2 operator*(float s, Vec2 v) { return {s * v.x, s * v.y}; }

struct Vec3 {
    float r = 0, g = 0, b = 0;
    Vec3 operator*(float s) const { return {r * s, g * s, b * s}; }

    bool operator==(const Vec3&) const = default;
};

// --- Materials ---
//
// What a surface does to a ray, and what the inside of a shape does to it.
// A material is of one kind, and each kind has the few numbers that mean
// something for it; the others are ignored and kept at their defaults.
//
//   Glass     A transparent medium. At its surface a ray is reflected or
//             refracted as Fresnel's and Snell's laws say for `ior`, which
//             grows towards the blue by `dispersion` (Cauchy's B, in nm^2:
//             the index at a wavelength is ior + dispersion / wavelength^2).
//             Inside, light fades with distance: over 1 / `absorption` it
//             falls to 1/e and white light takes on `color`.
//   Mirror    Reflects the share `reflectance` of what reaches it, tinted
//             by `color`, and absorbs the rest.
//   Splitter  A half-silvered mirror: reflects the share `reflectance`,
//             tinted by `color`, and lets the rest through unbent.
//   Diffuse   Scatters the share `reflectance` of what reaches it, tinted
//             by `color`, evenly over every direction on the side it came
//             from (Lambert's law), and absorbs the rest.
//   Absorber  Stops everything.
//
// `roughness` spreads what a glass, a mirror or a splitter reflects or lets
// through about the exact direction: 0 not at all, 1 as widely as a diffuse
// surface does.
//
// Any material can also glow (`emission`: light sent per unit length of its
// surface, in its colour) and be shown filled in the picture (`fill`: how
// bright, in its colour; see docs/FILL_SEMANTICS.md).

enum class MaterialKind : int { Glass, Mirror, Splitter, Diffuse, Absorber };

inline std::optional<MaterialKind> parse_material_kind(std::string_view s) {
    if (s == "glass") return MaterialKind::Glass;
    if (s == "mirror") return MaterialKind::Mirror;
    if (s == "splitter") return MaterialKind::Splitter;
    if (s == "diffuse") return MaterialKind::Diffuse;
    if (s == "absorber") return MaterialKind::Absorber;
    return std::nullopt;
}

inline const char* material_kind_to_string(MaterialKind kind) {
    switch (kind) {
        case MaterialKind::Glass: return "glass";
        case MaterialKind::Mirror: return "mirror";
        case MaterialKind::Splitter: return "splitter";
        case MaterialKind::Diffuse: return "diffuse";
        case MaterialKind::Absorber: return "absorber";
    }
    return "absorber";
}

struct Material {
    MaterialKind kind = MaterialKind::Diffuse;
    float ior = 1.5f;         // glass
    float dispersion = 0.0f;  // glass
    float absorption = 0.0f;  // glass
    float reflectance = 1.0f; // mirror, splitter, diffuse
    float roughness = 0.0f;   // glass, mirror, splitter
    Vec3 color{1.0f, 1.0f, 1.0f}; // linear sRGB, each channel in [0, 1]
    float emission = 0.0f;
    float fill = 0.0f;

    bool operator==(const Material&) const = default;
};

inline Material mat_glass(float ior, float dispersion = 0.0f, float absorption = 0.0f) {
    return {.kind = MaterialKind::Glass, .ior = ior, .dispersion = dispersion, .absorption = absorption};
}
inline Material mat_mirror(float reflectance, float roughness = 0.0f) {
    return {.kind = MaterialKind::Mirror, .reflectance = reflectance, .roughness = roughness};
}
inline Material mat_splitter(float reflectance, float roughness = 0.0f) {
    return {.kind = MaterialKind::Splitter, .reflectance = reflectance, .roughness = roughness};
}
inline Material mat_diffuse(float reflectance) { return {.kind = MaterialKind::Diffuse, .reflectance = reflectance}; }
inline Material mat_absorber() { return {.kind = MaterialKind::Absorber}; }
inline Material mat_emissive(float emission, Material base = mat_absorber()) {
    base.emission = emission;
    return base;
}

// A material bounds a medium when light goes on inside its shapes and is bent
// or absorbed there: a glass, unless it does neither, which no ray notices.
inline bool bounds_medium(const Material& m) {
    return m.kind == MaterialKind::Glass && (m.ior != 1.0f || m.dispersion != 0.0f || m.absorption > 0.0f);
}

using MaterialMap = std::map<std::string, Material>;

inline const Material& resolve_material_id(std::string_view material_id,
                                           const MaterialMap& materials) {
    auto it = materials.find(std::string(material_id));
    if (it != materials.end()) return it->second;
    static const Material default_material;
    return default_material;
}

// --- Transform ---

struct Transform2D {
    Vec2 translate{0, 0};
    float rotate = 0;      // radians
    Vec2 scale{1, 1};

    // Apply transform to a point: scale → rotate → translate
    Vec2 apply(Vec2 p) const {
        p = {p.x * scale.x, p.y * scale.y};
        float c = std::cos(rotate), s = std::sin(rotate);
        p = {p.x * c - p.y * s, p.x * s + p.y * c};
        return p + translate;
    }

    // Apply to a direction vector (no translate)
    Vec2 apply_direction(Vec2 d) const {
        d = {d.x * scale.x, d.y * scale.y};
        float c = std::cos(rotate), s = std::sin(rotate);
        return {d.x * c - d.y * s, d.x * s + d.y * c};
    }

    bool is_identity() const {
        return translate.x == 0 && translate.y == 0 && rotate == 0 && scale.x == 1 && scale.y == 1;
    }

    bool operator==(const Transform2D&) const = default;
};

// --- Geometry ---

struct Circle {
    std::string id;
    Vec2 center;
    float radius;
    std::string material_id;
    bool operator==(const Circle&) const = default;
};

struct Segment {
    std::string id;
    Vec2 a, b;
    std::string material_id;
    bool operator==(const Segment&) const = default;
};

struct Arc {
    std::string id;
    Vec2 center;
    float radius;
    float angle_start = 0.0f; // radians [0, 2π)
    float sweep = TWO_PI;     // radians [0, 2π], CCW from angle_start
    std::string material_id;
    bool operator==(const Arc&) const = default;
};

struct Bezier {
    std::string id;
    Vec2 p0, p1, p2; // p1 is control point
    std::string material_id;
    bool operator==(const Bezier&) const = default;
};

enum class PolygonJoinMode : int {
    Auto,
    Sharp,
    Smooth,
};

inline std::optional<PolygonJoinMode> parse_polygon_join_mode(const std::string& s) {
    if (s == "auto") return PolygonJoinMode::Auto;
    if (s == "sharp") return PolygonJoinMode::Sharp;
    if (s == "smooth") return PolygonJoinMode::Smooth;
    return std::nullopt;
}

inline const char* polygon_join_mode_to_string(PolygonJoinMode mode) {
    switch (mode) {
        case PolygonJoinMode::Auto: return "auto";
        case PolygonJoinMode::Sharp: return "sharp";
        case PolygonJoinMode::Smooth: return "smooth";
    }
    return "auto";
}

inline bool polygon_join_mode_is_valid(PolygonJoinMode mode) {
    switch (mode) {
        case PolygonJoinMode::Auto:
        case PolygonJoinMode::Sharp:
        case PolygonJoinMode::Smooth:
            return true;
    }
    return false;
}

struct Polygon {
    std::string id;
    std::vector<Vec2> vertices; // closed polyline: edge i = vertices[i] → vertices[(i+1) % n]
    std::string material_id;
    float corner_radius = 0.0f; // bevel-fillet radius; 0 = sharp corners
    std::vector<float> corner_radii; // optional per-vertex bevel-fillet override; empty = use corner_radius
    std::vector<PolygonJoinMode> join_modes; // optional per-vertex shading join override; empty = auto
    float smooth_angle = 0.0f; // radians; threshold for auto-smoothed polygon joins

    bool operator==(const Polygon&) const = default;
};

inline float polygon_signed_area2(const Polygon& p) {
    float area2 = 0.0f;
    int n = (int)p.vertices.size();
    for (int i = 0; i < n; ++i) {
        const Vec2& a = p.vertices[i];
        const Vec2& b = p.vertices[(i + 1) % n];
        area2 += a.x * b.y - b.x * a.y;
    }
    return area2;
}

inline bool polygon_is_clockwise(const Polygon& p) {
    return polygon_signed_area2(p) <= 0.0f;
}

inline bool polygon_uses_per_vertex_corner_radii(const Polygon& p) {
    return !p.corner_radii.empty() && p.corner_radii.size() == p.vertices.size();
}

inline bool polygon_uses_per_vertex_join_modes(const Polygon& p) {
    return !p.join_modes.empty() && p.join_modes.size() == p.vertices.size();
}

inline float polygon_effective_corner_radius(const Polygon& p, int index) {
    if (polygon_uses_per_vertex_corner_radii(p) && index >= 0 && index < (int)p.corner_radii.size())
        return p.corner_radii[(size_t)index];
    return p.corner_radius;
}

inline PolygonJoinMode polygon_effective_join_mode(const Polygon& p, int index) {
    if (polygon_uses_per_vertex_join_modes(p) && index >= 0 && index < (int)p.join_modes.size())
        return p.join_modes[(size_t)index];
    return PolygonJoinMode::Auto;
}

enum class PolygonFieldValidationError {
    None,
    NegativeCornerRadius,
    NegativeSmoothAngle,
    CornerRadiiSizeMismatch,
    NegativeCornerRadiiEntry,
    JoinModesSizeMismatch,
    InvalidJoinModeEntry,
};

struct PolygonFieldValidationResult {
    PolygonFieldValidationError error = PolygonFieldValidationError::None;
    size_t index = 0;
};

inline PolygonFieldValidationResult validate_polygon_fields(const Polygon& p) {
    if (p.corner_radius < 0.0f)
        return {PolygonFieldValidationError::NegativeCornerRadius, 0};
    if (p.smooth_angle < 0.0f)
        return {PolygonFieldValidationError::NegativeSmoothAngle, 0};
    if (!p.corner_radii.empty() && p.corner_radii.size() != p.vertices.size())
        return {PolygonFieldValidationError::CornerRadiiSizeMismatch, 0};
    for (size_t i = 0; i < p.corner_radii.size(); ++i)
        if (p.corner_radii[i] < 0.0f)
            return {PolygonFieldValidationError::NegativeCornerRadiiEntry, i};
    if (!p.join_modes.empty() && p.join_modes.size() != p.vertices.size())
        return {PolygonFieldValidationError::JoinModesSizeMismatch, 0};
    for (size_t i = 0; i < p.join_modes.size(); ++i)
        if (!polygon_join_mode_is_valid(p.join_modes[i]))
            return {PolygonFieldValidationError::InvalidJoinModeEntry, i};
    return {};
}

inline std::string format_polygon_field_validation_error(const PolygonFieldValidationResult& result,
                                                         std::string_view context,
                                                         bool member_path_context) {
    auto field_context = [&](std::string_view field) {
        if (context.empty()) return std::string(field);
        return member_path_context ? std::string(context) + "." + std::string(field)
                                   : std::string(context) + " " + std::string(field);
    };

    switch (result.error) {
        case PolygonFieldValidationError::None:
            return {};
        case PolygonFieldValidationError::NegativeCornerRadius:
            return field_context("corner_radius") + " must be >= 0";
        case PolygonFieldValidationError::NegativeSmoothAngle:
            return field_context("smooth_angle") + " must be >= 0";
        case PolygonFieldValidationError::CornerRadiiSizeMismatch:
            return field_context("corner_radii") + " must be empty or match vertices.size()";
        case PolygonFieldValidationError::NegativeCornerRadiiEntry:
            if (member_path_context)
                return std::string(context) + ".corner_radii[" + std::to_string(result.index) +
                       "] must be >= 0";
            return field_context("corner_radii entries") + " must be >= 0";
        case PolygonFieldValidationError::JoinModesSizeMismatch:
            return field_context("join_modes") + " must be empty or match vertices.size()";
        case PolygonFieldValidationError::InvalidJoinModeEntry:
            if (member_path_context)
                return std::string(context) + ".join_modes[" + std::to_string(result.index) +
                       "] must be one of auto, sharp, smooth";
            return field_context("join_modes entries") + " must be one of auto, sharp, smooth";
    }
    return {};
}

struct Ellipse {
    std::string id;
    Vec2 center;
    float semi_a;          // semi-axis length along rotated X
    float semi_b;          // semi-axis length along rotated Y
    float rotation = 0.0f; // radians, angle of semi_a axis from +X
    std::string material_id;
    bool operator==(const Ellipse&) const = default;
};

struct Path {
    std::string id;
    std::vector<Vec2> points; // 2N+1 points for N quadratic Bezier segments;
                              // even-indexed are on-curve, odd-indexed are control points
    std::string material_id;
    bool closed = false;      // if true, auto-close with extra Bezier back to start
    bool operator==(const Path&) const = default;
};

using Shape = std::variant<Circle, Segment, Arc, Bezier, Polygon, Ellipse, Path>;

// --- Lights ---

// What a light emits at each wavelength:
//   Range      evenly between two wavelengths (the same one twice: a laser);
//   Color      the smooth spectrum that looks `color` (linear sRGB);
//   Blackbody  what a body at `temperature` kelvin radiates (a candle is
//              1900, a filament 2800, the sun 5800).
// A light's intensity is the power it emits when its spectrum is a range or a
// black body, whatever the range or the temperature. A colour is white light
// through a filter: a darker colour is a dimmer light.
enum class LightSpectrumType : int {
    Range,
    Color,
    Blackbody,
};

inline std::optional<LightSpectrumType> parse_light_spectrum_type(const std::string& s) {
    if (s == "range") return LightSpectrumType::Range;
    if (s == "color") return LightSpectrumType::Color;
    if (s == "blackbody") return LightSpectrumType::Blackbody;
    return std::nullopt;
}

inline const char* light_spectrum_type_to_string(LightSpectrumType type) {
    switch (type) {
        case LightSpectrumType::Range: return "range";
        case LightSpectrumType::Color: return "color";
        case LightSpectrumType::Blackbody: return "blackbody";
    }
    return "range";
}

struct LightSpectrum {
    LightSpectrumType type = LightSpectrumType::Range;
    float wavelength_min = 380.0f; // range
    float wavelength_max = 780.0f;
    Vec3 color{1.0f, 1.0f, 1.0f};  // color
    float temperature = 6500.0f;   // blackbody

    bool operator==(const LightSpectrum&) const = default;
};

inline LightSpectrum light_spectrum_range(float wl_min = 380.0f, float wl_max = 780.0f) {
    LightSpectrum s;
    s.wavelength_min = wl_min;
    s.wavelength_max = wl_max < wl_min ? wl_min : wl_max;
    return s;
}

inline LightSpectrum light_spectrum_color(Vec3 color) {
    LightSpectrum s;
    s.type = LightSpectrumType::Color;
    s.color = color;
    return s;
}

inline LightSpectrum light_spectrum_blackbody(float kelvin) {
    LightSpectrum s;
    s.type = LightSpectrumType::Blackbody;
    s.temperature = kelvin;
    return s;
}

struct PointLight {
    std::string id;
    Vec2 position;
    float intensity = 1.0f;
    LightSpectrum spectrum = light_spectrum_range();
    bool operator==(const PointLight&) const = default;
};

struct SegmentLight {
    std::string id;
    Vec2 a, b;
    float intensity = 1.0f;
    LightSpectrum spectrum = light_spectrum_range();
    bool operator==(const SegmentLight&) const = default;
};

enum class ProjectorSource : int {
    Line,
    Ball,
};

inline std::optional<ProjectorSource> parse_projector_source(const std::string& s) {
    if (s == "line") return ProjectorSource::Line;
    if (s == "ball") return ProjectorSource::Ball;
    return std::nullopt;
}

inline const char* projector_source_to_string(ProjectorSource source) {
    switch (source) {
        case ProjectorSource::Line: return "line";
        case ProjectorSource::Ball: return "ball";
    }
    return "line";
}

// A beam from an aperture. Its rays leave within `spread` about `direction`,
// most along it: evenly over the middle of the beam, fading smoothly to
// nothing over the share `softness` of the way from the axis to the edge.
// With no softness the beam has a hard edge; with 1 it is a bell.
struct ProjectorLight {
    std::string id;
    Vec2 position;
    Vec2 direction{1.0f, 0.0f};  // of any length but none
    float source_radius = 0.03f; // the aperture is twice this wide; 0 is a point
    float spread = 0.1f;         // the full angle of the beam in radians: 0 is collimated, 2 pi every direction
    ProjectorSource source = ProjectorSource::Line; // rays start along the aperture, or around a circle of its radius
    float softness = 0.0f;       // from 0 to 1
    float intensity = 1.0f;      // the power it emits
    LightSpectrum spectrum = light_spectrum_range();
    bool operator==(const ProjectorLight&) const = default;
};

using Light = std::variant<PointLight, SegmentLight, ProjectorLight>;

// --- Groups ---

struct Group {
    std::string id;
    Transform2D transform;
    std::vector<Shape> shapes;  // in local coordinates
    std::vector<Light> lights;  // in local coordinates
    bool operator==(const Group&) const = default;
};

// --- Scene ---

struct Scene {
    std::vector<Shape> shapes;   // ungrouped shapes (world coords)
    std::vector<Light> lights;   // ungrouped lights (world coords)
    std::vector<Group> groups;
    std::map<std::string, Material> materials; // named material library

    bool operator==(const Scene&) const = default;
};

std::string shape_type_name(const Shape& shape);
std::string light_type_name(const Light& light);
// What is wrong with a material's or a light's numbers (an index below 1, a
// share outside 0 to 1, a colour outside the gamut, ...), or nothing.
std::string material_fault(const Material& m);
std::string light_fault(const Light& light);

bool validate_scene(const Scene& scene, std::string* error = nullptr);
// Give an id to every shape, light and group that has none. Ids that are there are kept, even
// when two are the same, which validate_scene reports.
void ensure_scene_entity_ids(Scene& scene);
std::string next_scene_entity_id(const Scene& scene, std::string_view prefix);
Shape* find_shape(Scene& scene, std::string_view id);
const Shape* find_shape(const Scene& scene, std::string_view id);
Light* find_light(Scene& scene, std::string_view id);
const Light* find_light(const Scene& scene, std::string_view id);
Group* find_group(Scene& scene, std::string_view id);
const Group* find_group(const Scene& scene, std::string_view id);

// Find shape/light within a specific vector (for group-scoped lookups)
Shape* find_shape_in(std::vector<Shape>& shapes, std::string_view id);
const Shape* find_shape_in(const std::vector<Shape>& shapes, std::string_view id);
Light* find_light_in(std::vector<Light>& lights, std::string_view id);
const Light* find_light_in(const std::vector<Light>& lights, std::string_view id);
Material* find_material(Scene& scene, std::string_view id);
const Material* find_material(const Scene& scene, std::string_view id);
int material_usage_count(const Scene& scene, std::string_view material_id);
bool rename_material(Scene& scene, std::string_view old_id, std::string_view new_id, std::string* error = nullptr);
std::string next_scene_material_id(const Scene& scene, std::string_view base = "Material");

// Prepare a scene for serialization: assign IDs, validate.
// Returns false and sets *error if validation fails.
bool normalize_scene(Scene& scene, std::string* error = nullptr);

// Common variant field accessors
const std::string& shape_id(const Shape& s);
std::string& shape_id(Shape& s);
const std::string& light_id(const Light& l);
std::string& light_id(Light& l);
const std::string& shape_material_id(const Shape& s);
std::string& shape_material_id(Shape& s);

// Scene bounds (AABB with padding)
struct Bounds {
    Vec2 min, max;
    bool operator==(const Bounds&) const = default;
};

enum class ToneMap { None, Reinhard, ReinhardExtended, ACES, Logarithmic };

inline std::optional<ToneMap> parse_tonemap(const std::string& s) {
    if (s == "none") return ToneMap::None;
    if (s == "reinhard") return ToneMap::Reinhard;
    if (s == "reinhardx") return ToneMap::ReinhardExtended;
    if (s == "aces") return ToneMap::ACES;
    if (s == "log") return ToneMap::Logarithmic;
    return std::nullopt;
}

inline const char* tonemap_to_string(ToneMap tm) {
    switch (tm) {
        case ToneMap::None: return "none";
        case ToneMap::Reinhard: return "reinhard";
        case ToneMap::ReinhardExtended: return "reinhardx";
        case ToneMap::ACES: return "aces";
        case ToneMap::Logarithmic: return "log";
    }
    return "none";
}

enum class NormalizeMode : int {
    Max = 0,   // per-frame max pixel (or percentile)
    Rays = 1,  // total accumulated rays — stable across ray counts (default)
    Fixed = 2, // light divided by normalize_ref; RenderSession::max_light() is the one that shows a frame as Max does
    Off = 3,   // no normalization (divisor = 1.0)
};

inline std::optional<NormalizeMode> parse_normalize_mode(const std::string& s) {
    if (s == "max") return NormalizeMode::Max;
    if (s == "rays") return NormalizeMode::Rays;
    if (s == "fixed") return NormalizeMode::Fixed;
    if (s == "off") return NormalizeMode::Off;
    return std::nullopt;
}

inline const char* normalize_mode_to_string(NormalizeMode nm) {
    switch (nm) {
        case NormalizeMode::Max: return "max";
        case NormalizeMode::Rays: return "rays";
        case NormalizeMode::Fixed: return "fixed";
        case NormalizeMode::Off: return "off";
    }
    return "rays";
}

enum class SeedMode : int {
    Deterministic = 0,
    Decorrelated = 1,
};

inline std::optional<SeedMode> parse_seed_mode(const std::string& s) {
    if (s == "deterministic") return SeedMode::Deterministic;
    if (s == "decorrelated") return SeedMode::Decorrelated;
    return std::nullopt;
}

inline const char* seed_mode_to_string(SeedMode mode) {
    switch (mode) {
        case SeedMode::Deterministic: return "deterministic";
        case SeedMode::Decorrelated: return "decorrelated";
    }
    return "deterministic";
}

struct TraceConfig {
    int batch_size = 200000;
    int depth = 12;
    float intensity = 1.0f;
    SeedMode seed_mode = SeedMode::Deterministic;
    int frame = 0;

    bool operator==(const TraceConfig&) const = default;
};

struct PostProcess {
    float exposure = -5.0f;
    float contrast = 1.0f;
    float gamma = 2.0f;
    ToneMap tonemap = ToneMap::ReinhardExtended;
    float white_point = 0.5f;
    NormalizeMode normalize = NormalizeMode::Rays;
    float normalize_ref = 0.0f; // Fixed: the light shown as 1, before exposure
    float normalize_pct = 1.0f; // percentile for Max mode (1.0=max, 0.99=P99)
    float ambient = 0.0f;       // constant fill light (added after exposure, before tonemap)
    float background[3] = {0, 0, 0}; // background color (linear RGB, applied to unlit pixels)
    float opacity = 1.0f;       // global opacity (applied after tonemap, for fade-to-black)
    float saturation = 1.0f;    // color saturation (1=normal, 0=grayscale, >1=boosted)
    float vignette = 0.0f;      // radial edge darkening strength [0,1]
    float vignette_radius = 0.7f; // falloff start (smaller=more aggressive, default 0.7)
    float temperature = 0.0f;   // warm/cool color shift (-1=cool, 0=neutral, 1=warm)
    float highlights = 0.0f;    // highlight adjustment (-1=compress, 0=neutral, 1=boost)
    float shadows = 0.0f;       // shadow adjustment (-1=crush, 0=neutral, 1=lift)
    float hue_shift = 0.0f;     // hue rotation in degrees (-180 to 180)
    float grain = 0.0f;         // film grain strength (0=off)
    int grain_seed = 0;         // grain noise seed (vary per frame for animation)
    float chromatic_aberration = 0.0f; // per-channel UV offset strength (0=off)

    bool operator==(const PostProcess&) const = default;
};

// --- Shot: the authored document ---

struct Camera2D {
    std::optional<Bounds> bounds;   // explicit [xmin, ymin, xmax, ymax]
    std::optional<Vec2> center;     // center point (requires width)
    std::optional<float> width;     // world width (height derived from aspect)

    // Resolve to concrete bounds. Uses fallback (e.g. scene bounds) if unset.
    Bounds resolve(float aspect, const Bounds& fallback) const;
    bool empty() const { return !bounds && !center && !width; }

    bool operator==(const Camera2D&) const = default;
};

struct Canvas {
    int width = 1920;
    int height = 1080;
    float aspect() const { return (float)width / height; }

    bool operator==(const Canvas&) const = default;
};

// Look: authored display intent (what the user saves).
// PostProcess: runtime GPU uniform state (what the shader consumes).
// Identical fields, distinct types — use to_post_process() to convert.
struct Look {
    float exposure = -5.0f;
    float contrast = 1.0f;
    float gamma = 2.0f;
    ToneMap tonemap = ToneMap::ReinhardExtended;
    float white_point = 0.5f;
    NormalizeMode normalize = NormalizeMode::Rays;
    float normalize_ref = 0.0f;
    float normalize_pct = 1.0f;
    float ambient = 0.0f;
    float background[3] = {0, 0, 0};
    float opacity = 1.0f;
    float saturation = 1.0f;
    float vignette = 0.0f;
    float vignette_radius = 0.7f;
    float temperature = 0.0f;
    float highlights = 0.0f;
    float shadows = 0.0f;
    float hue_shift = 0.0f;
    float grain = 0.0f;
    int grain_seed = 0;
    float chromatic_aberration = 0.0f;

    PostProcess to_post_process() const {
        return {exposure, contrast, gamma, tonemap, white_point, normalize,
                normalize_ref, normalize_pct, ambient,
                {background[0], background[1], background[2]},
                opacity, saturation, vignette, vignette_radius,
                temperature, highlights, shadows, hue_shift,
                grain, grain_seed, chromatic_aberration};
    }

    bool operator==(const Look&) const = default;
};

struct TraceDefaults {
    int64_t rays = 10'000'000;
    int batch = 200'000;
    int depth = 12;
    float intensity = 1.0f;
    SeedMode seed_mode = SeedMode::Deterministic;

    TraceConfig to_trace_config(int frame = 0) const;

    bool operator==(const TraceDefaults&) const = default;
};

struct Shot {
    Scene scene;
    Camera2D camera;
    Canvas canvas;
    Look look;
    TraceDefaults trace;
    std::string name;
    bool operator==(const Shot&) const = default;
};

// --- Utilities ---

// Variant dispatch helper
template <class... Ts>
struct overloaded : Ts... {
    using Ts::operator()...;
};

// Add four walls forming a box around the origin, named as the built-in scenes name theirs
// (wall_floor, wall_ceiling, wall_left, wall_right).
void add_box_walls(Scene& scene, float half_w, float half_h, std::string_view material_id);
