#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <compare>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

// --- Constants ---

inline constexpr float PI = 3.14159265358979f;
inline constexpr float TWO_PI = 2.0f * PI;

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
        const float squared = length_sq();
        if (std::isnormal(squared)) return *this / std::sqrt(squared);
        // The components can be finite even when squaring them overflows or underflows.
        const double l = std::hypot(double(x), double(y));
        return l > 0 ? Vec2{float(x / l), float(y / l)} : Vec2{};
    }
    Vec2 perp() const { return {-y, x}; }
    Vec2 reflect(Vec2 n) const { return *this - n * (2.0f * dot(n)); }

    bool operator==(const Vec2&) const = default;
};

inline Vec2 operator*(float s, Vec2 v) { return {s * v.x, s * v.y}; }

struct Vec3 {
    float r = 0, g = 0, b = 0;
    Vec3 operator*(float s) const { return {r * s, g * s, b * s}; }

    auto operator<=>(const Vec3&) const = default;
};

// --- Spectra ---

// What a light emits at each wavelength:
//   Range      evenly between two wavelengths (the same one twice: a laser);
//   Color      the smooth spectrum that looks `color` (linear sRGB);
//   Blackbody  what a body at `temperature` kelvin radiates (a candle is
//              1900, a filament 2800, the sun 5800);
//   Lines      light about a few wavelengths, as a gas discharge, a laser or
//              a diode emits: each line its wavelength, how wide it is and
//              its share of the light (`lines`; lamp.h has real ones).
// A light's intensity is the power it emits when its spectrum is a range, a
// black body or lines, whatever the range, the temperature or the lines. A
// colour is white light through a filter: a darker colour is a dimmer light.
enum class LightSpectrumType : int {
    Range,
    Color,
    Blackbody,
    Lines,
};

// One line of a spectrum of lines: a bell about one wavelength.
struct SpectralLine {
    float wavelength = 589.0f; // nm
    float width = 0.0f;        // nm across at half its height; 0 is a sharp line
    float weight = 1.0f;       // its share of the light, relative to the other lines'

    auto operator<=>(const SpectralLine&) const = default;
};
inline constexpr size_t kMostSpectralLines = 16;

inline std::optional<LightSpectrumType> parse_light_spectrum_type(const std::string& s) {
    if (s == "range") return LightSpectrumType::Range;
    if (s == "color") return LightSpectrumType::Color;
    if (s == "blackbody") return LightSpectrumType::Blackbody;
    if (s == "lines") return LightSpectrumType::Lines;
    return std::nullopt;
}

inline const char* light_spectrum_type_to_string(LightSpectrumType type) {
    switch (type) {
        case LightSpectrumType::Range: return "range";
        case LightSpectrumType::Color: return "color";
        case LightSpectrumType::Blackbody: return "blackbody";
        case LightSpectrumType::Lines: return "lines";
    }
    return "range";
}

struct LightSpectrum {
    LightSpectrumType type = LightSpectrumType::Range;
    float wavelength_min = 380.0f; // range
    float wavelength_max = 780.0f;
    Vec3 color{1.0f, 1.0f, 1.0f};  // color
    float temperature = 6500.0f;   // blackbody
    std::vector<SpectralLine> lines{{}}; // lines: from 1 to 16 of them

    auto operator<=>(const LightSpectrum&) const = default;
};

inline LightSpectrum light_spectrum_range(float wl_min = 380.0f, float wl_max = 780.0f) {
    LightSpectrum s;
    s.wavelength_min = wl_min;
    s.wavelength_max = wl_max;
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

inline LightSpectrum light_spectrum_lines(std::vector<SpectralLine> lines) {
    LightSpectrum s;
    s.type = LightSpectrumType::Lines;
    s.lines = std::move(lines);
    return s;
}

// --- Materials ---
//
// What a surface does to a ray, and what the inside of a shape does to it.
// A material is of one kind, and each kind has the few numbers that mean
// something for it; the others are ignored and kept at their defaults.
//
//   Glass     A transparent medium. At its surface a ray is reflected or
//             refracted as Fresnel's and Snell's laws say for its index:
//             `ior` for yellow light (587.6 nm), and higher for blue (486.1
//             nm) than for red (656.3 nm) by `dispersion`. Or the index of
//             a real glass, named in `glass`, whose two numbers `ior` and
//             `dispersion` then are (glass.h). Inside, light fades with
//             distance: over 1 / `absorption` it falls to 1/e and white
//             light takes on `color`.
//   Mirror    Reflects the share `reflectance` of what reaches it, tinted
//             by `color`, and absorbs the rest.
//   Splitter  A half-silvered mirror: reflects the share `reflectance`,
//             tinted by `color`, and lets the rest through, bent only where
//             it is the surface of a glass.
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
// surface, of the spectrum `emission_spectrum`, whatever its colour) and be
// shown filled in the picture (`fill`: how much light, in its colour). The
// inside of a closed shape that glows shows as bright as its surface is
// (docs/FILL_SEMANTICS.md).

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
    std::string glass{}; // glass: a name from the catalogue (glass.h), or none
    LightSpectrum emission_spectrum{};

    bool operator==(const Material&) const = default;
};

inline Material mat_glass(float ior, float dispersion = 0.0f, float absorption = 0.0f) {
    return {.kind = MaterialKind::Glass, .ior = ior, .dispersion = dispersion, .absorption = absorption};
}
// A glass of the catalogue, or nothing if the name is not in it.
std::optional<Material> mat_glass(std::string_view name, float absorption = 0.0f);
// Make a glass material the glass of that name: its name and its two numbers.
bool set_glass(Material& m, std::string_view name);
inline Material mat_mirror(float reflectance, float roughness = 0.0f) {
    return {.kind = MaterialKind::Mirror, .reflectance = reflectance, .roughness = roughness};
}
inline Material mat_splitter(float reflectance, float roughness = 0.0f) {
    return {.kind = MaterialKind::Splitter, .reflectance = reflectance, .roughness = roughness};
}
inline Material mat_diffuse(float reflectance) { return {.kind = MaterialKind::Diffuse, .reflectance = reflectance}; }
inline Material mat_absorber() { return {.kind = MaterialKind::Absorber}; }
inline Material mat_emissive(float emission, Material base = mat_absorber(), LightSpectrum spectrum = {}) {
    base.emission = emission;
    base.emission_spectrum = std::move(spectrum);
    return base;
}

// A material or a spectrum with the fields its kind does not use at their defaults, as a file has
// it. The editor keeps those, for when the kind is changed back; they mean nothing.
LightSpectrum used_fields(const LightSpectrum& spectrum);
Material used_fields(const Material& material);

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
//
// `material_id` is what a shape is made of. A closed shape of glass can have a surface of
// another material, `surface_id`: a block of glass silvered all round. The material then is
// what is inside (the medium, and the fill), and the surface what a ray meets at the outline
// and what shines from it. Of a surface that is a glass only the roughness counts: which way
// light goes through is the business of the media on its two sides. Empty: the material's own.

struct Circle {
    std::string id;
    Vec2 center;
    float radius;
    std::string material_id;
    std::string surface_id{};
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
    float angle_start = 0.0f; // radians
    float sweep = TWO_PI;     // radians [0, 2π], CCW from angle_start
    std::string material_id;
    bool operator==(const Arc&) const = default;
};

// A vertex of a path, and how the outline passes it.
//   Sharp   through the vertex: a corner (the default).
//   Round   radius > 0: the corner is cut by a circular arc of that radius
//           touching both edges, or by the largest that reaches no further
//           than half way along the shorter one.
//   Smooth  the corner is cut by a curve touching both edges, as far along
//           each as the corner at its other end leaves free. Smooth vertices
//           in a row are one curve that touches every edge between them at
//           its middle; the vertex itself is a control point, off the curve.
// The edge that sets out from a vertex can have a surface of its own, in place of the path's.
// Along the curve that cuts a corner between two surfaces the one gives way gradually to the
// other (docs/OUTLINES.md); at a sharp corner the one ends where the other starts.
struct PathVertex {
    Vec2 at;
    float radius = 0.0f;
    bool smooth = false;
    std::string surface_id{};

    bool sharp() const { return !smooth && !(radius > 0.0f); }
    bool operator==(const PathVertex&) const = default;
};

struct Ellipse {
    std::string id;
    Vec2 center;
    float semi_a;          // semi-axis length along rotated X
    float semi_b;          // semi-axis length along rotated Y
    float rotation = 0.0f; // radians, angle of semi_a axis from +X
    std::string material_id;
    std::string surface_id{};
    bool operator==(const Ellipse&) const = default;
};

// An outline through vertices, open or closed: a segment's worth of polyline, a polygon,
// a lens, a freehand curve. A closed path with three vertices or more has an inside.
// The first and last vertices of an open path are its ends and have no corner to cut.
struct Path {
    std::string id;
    std::vector<PathVertex> vertices;
    std::string material_id;
    bool closed = false;
    std::string surface_id{};
    bool operator==(const Path&) const = default;
};

// Twice the area inside a closed line through points, positive when it runs counter-clockwise.
// Measured from the first of them: far from the origin the products of coordinates are much
// larger than the area, and it would be lost between them.
template <typename Points, typename At>
double signed_area2(const Points& points, At&& at) {
    double area2 = 0.0;
    const size_t n = points.size();
    for (size_t i = 1; i + 1 < n; ++i) {
        const Vec2 o = at(points[0]), a = at(points[i]), b = at(points[i + 1]);
        area2 += ((double)a.x - o.x) * ((double)b.y - o.y) - ((double)b.x - o.x) * ((double)a.y - o.y);
    }
    return area2;
}

// What is wrong with a path, or nothing.
inline std::string path_fault(const Path& p) {
    const size_t n = p.vertices.size();
    if (n < 2) return "path needs at least 2 vertices";
    if (p.closed && n < 3) return "a closed path needs at least 3 vertices";
    for (size_t i = 0; i < n; ++i) {
        const PathVertex& v = p.vertices[i];
        const std::string where = "vertices[" + std::to_string(i) + "]";
        if (!std::isfinite(v.at.x) || !std::isfinite(v.at.y)) return where + " must be finite";
        if (!(v.radius >= 0.0f) || !std::isfinite(v.radius)) return where + " radius must be >= 0";
        if (v.smooth && v.radius > 0.0f) return where + " is either smooth or rounded, not both";
        if (!p.closed && (i == 0 || i + 1 == n) && !v.sharp())
            return where + " is an end of an open path and has no corner to round or smooth";
    }
    return {};
}

using Shape = std::variant<Circle, Segment, Arc, Ellipse, Path>;

// --- Lights ---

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

// A line of isotropic emitters. Its appearance is independent of the power it sends out.
struct NeonLight {
    std::string id;
    std::vector<PathVertex> vertices;
    bool closed = false;
    float width = 0.022f;
    float intensity = 0.4f; // power per world unit along the line
    float glow = 2.5f; // peak white contribution is six times this
    float reach = 0.45f;
    LightSpectrum spectrum = light_spectrum_range();

    Path path() const { return {id, vertices, {}, closed}; }
    bool operator==(const NeonLight&) const = default;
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

using Light = std::variant<PointLight, SegmentLight, ProjectorLight, NeonLight>;

// --- Groups ---

struct Group {
    std::string id;
    Transform2D transform;
    std::vector<Shape> shapes;  // in local coordinates
    std::vector<Light> lights;  // in local coordinates
    bool operator==(const Group&) const = default;
};

// --- Scene ---

// The light the scene stands in: the same from every side, as in a room evenly lit. Its
// intensity is the light it gives a point of empty space, in the unit an image is read in
// (a lamp of 1 gives 1 / (2 pi r)). It has no place: it comes from beyond everything.
// What gives back all the light it takes shows nothing new under it: a perfect mirror is not
// seen, and glass only as the more light it holds, its index times as much.
struct Sky {
    float intensity = 0.0f; // none
    LightSpectrum spectrum;
    bool operator==(const Sky&) const = default;
};

struct Scene {
    std::vector<Shape> shapes;   // ungrouped shapes (world coords)
    std::vector<Light> lights;   // ungrouped lights (world coords)
    std::vector<Group> groups;
    std::map<std::string, Material> materials; // named material library
    Sky sky;

    bool operator==(const Scene&) const = default;
};

void for_each_shape(auto& scene, auto&& fn) {
    for (auto& shape : scene.shapes) fn(shape);
    for (auto& group : scene.groups)
        for (auto& shape : group.shapes)
            fn(shape);
}

void for_each_placed_light(auto& scene, auto&& fn) {
    size_t i = 0;
    for (auto& light : scene.lights) fn(i++, light, Transform2D{});
    for (auto& group : scene.groups)
        for (auto& light : group.lights)
            fn(i++, light, group.transform);
}

void for_each_light(auto& scene, auto&& fn) {
    for_each_placed_light(scene, [&](size_t, auto& light, const Transform2D&) { fn(light); });
}

struct Look;

std::string shape_type_name(const Shape& shape);
// What is wrong with a shape's own fields, or nothing.
std::string shape_fault(const Shape& shape);
// Whether a shape has an inside: a circle, an ellipse, a closed path of three vertices or more.
bool shape_is_closed(const Shape& shape);
std::string light_type_name(const Light& light);
// What is wrong with a material's or a light's numbers (an index below 1, a
// share outside 0 to 1, a colour outside the gamut, ...), or nothing.
std::string material_fault(const Material& m);
std::string light_fault(const Light& light);
// All lamps, the sky and group placements, including groups with lamps alone.
std::string lighting_fault(const Scene& scene);
// What is wrong with a look's numbers, or nothing. A renderer refuses such a look, and it is
// neither loaded nor saved.
std::string look_fault(const Look& look);

// What is wrong with what a scene means, or nothing: a material, a shape or a light with
// impossible numbers, a shape bound to no material, glass on an open shape, a surface on what
// is not a closed shape of glass. A renderer
// refuses such a scene.
std::string scene_fault(const Scene& scene);
// Whether a scene can be saved: nothing wrong by scene_fault, and every material, shape, light
// and group has an id that no other has.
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
// Authored references, including defaults covered by edge overrides.
bool shape_uses_material(const Shape& shape, std::string_view material_id);
bool uses_emissive_material(const Shape& shape, const MaterialMap& materials);
// The materials that shine on a body or its outline, each once.
std::vector<std::string> glowing_materials(const Scene& scene);
// How many shapes are bound to a material, as what they are made of or as a surface.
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
// The surface of its own a shape has (empty: none), or nullptr for a kind that is always open.
const std::string* shape_surface_id(const Shape& s);
std::string* shape_surface_id(Shape& s);
// The surface actually met on an outline piece, including the fallback from edge to coating to body.
const std::string& effective_surface_id(const Shape& shape, const Material& body, const std::string& edge);
// Every material id a shape holds that is not empty: its material's, its surface's, its edges'.
void for_each_material_id(Shape& s, const std::function<void(std::string&)>& fn);
void for_each_material_id(const Shape& s, const std::function<void(const std::string&)>& fn);

// Scene bounds (AABB with padding)
struct Bounds {
    Vec2 min, max;
    bool operator==(const Bounds&) const = default;
};

// From the world to an image that shows all of a rectangle, in its middle: pixel = (p - min) * scale + offset.
struct ViewportXform {
    float scale = 1.0f;
    float offset_x = 0.0f;
    float offset_y = 0.0f;
};
ViewportXform viewport_xform(const Bounds& bounds, int width, int height);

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
    bool denoise = false;

    bool operator==(const TraceConfig&) const = default;
};

// --- Shot: the authored document ---

struct Camera2D {
    std::optional<Bounds> bounds;   // explicit [xmin, ymin, xmax, ymax]
    std::optional<Vec2> center;     // center point (requires width)
    std::optional<float> width;     // world width (height derived from aspect)

    // The framing it gives, if it gives one: else the camera follows the scene (camera_bounds in geometry.h).
    std::optional<Bounds> resolve(float aspect) const;
    bool empty() const { return !bounds && !center && !width; }

    bool operator==(const Camera2D&) const = default;
};

struct Canvas {
    int width = 1920;
    int height = 1080;
    float aspect() const { return (float)width / height; }

    bool operator==(const Canvas&) const = default;
};

enum class FilmStyle { Film, AgX, ACES2, Neutral };

inline const char* film_style_to_string(FilmStyle style) {
    switch (style) {
        case FilmStyle::Film: return "film";
        case FilmStyle::AgX: return "agx";
        case FilmStyle::ACES2: return "aces2";
        case FilmStyle::Neutral: return "neutral";
    }
    return nullptr;
}

inline std::optional<FilmStyle> parse_film_style(std::string_view name) {
    for (auto style : {FilmStyle::Film, FilmStyle::AgX, FilmStyle::ACES2, FilmStyle::Neutral})
        if (name == film_style_to_string(style)) return style;
    return std::nullopt;
}

// From light to pixels (postprocess.frag). Light is what RenderSession::read_light() returns: per
// ray traced and per unit of lamp intensity, so a look means the same at any ray count, image
// size and zoom.
struct Look {
    float exposure = -2.5f;      // stops: light, and fill with it, is multiplied by 2^exposure
    float depth = 0.04f;         // how soon dim light sinks towards black; it is never cut to it
    float color = 1.2f;          // 0 grey, 1 as the style shows it, more is stronger
    float white = 2.2f;          // film only: how many times the display's white light must be to be shown white
    float white_softness = 3.0f; // over how many stops it gets there
    float glow = 0.0f;           // how much of what is brighter than white spreads around it
    float glow_spread = 0.3f;    // from close about it (0) to wide (1)
    std::array<float, 3> background = {0, 0, 0}; // linear sRGB as displayed, where no light arrives
    float opacity = 1.0f;        // a fade to black, of the pixels

    float warmth = 0.0f; // blue to amber, in stops of red gain and opposite blue gain
    float tint = 0.0f;   // green to magenta, in stops of green loss
    float shadows = 0.0f, highlights = 0.0f; // stops below and above 1/4 white
    std::array<float, 3> curve = {0.25f, 0.5f, 0.75f}; // output at those brightnesses, in sqrt luminance
    Vec2 shadow_tone{}, highlight_tone{}; // colour wheel positions, centre is neutral

    FilmStyle style = FilmStyle::Film;

    bool operator==(const Look&) const = default;
};

// In authored JSON order. Style has its own conversion to and from a name.
void look_fields(auto f) {
    f("exposure", &Look::exposure);
    f("depth", &Look::depth);
    f("color", &Look::color);
    f("white", &Look::white);
    f("white_softness", &Look::white_softness);
    f("glow", &Look::glow);
    f("glow_spread", &Look::glow_spread);
    f("background", &Look::background);
    f("opacity", &Look::opacity);
    f("warmth", &Look::warmth);
    f("tint", &Look::tint);
    f("shadows", &Look::shadows);
    f("highlights", &Look::highlights);
    f("curve", &Look::curve);
    f("shadow_tone", &Look::shadow_tone);
    f("highlight_tone", &Look::highlight_tone);
}

struct TraceDefaults {
    int64_t rays = 10'000'000;
    int batch = 200'000;
    int depth = 12;
    float intensity = 1.0f;
    SeedMode seed_mode = SeedMode::Deterministic;
    bool denoise = true; // show what about ten times the rays would give (denoise.h); off in a file that does not say

    TraceConfig to_trace_config(int frame = 0) const;

    bool operator==(const TraceDefaults&) const = default;
};

std::string framing_fault(const Camera2D& camera, const Canvas& canvas);
// A frame has at most 2^32 rays: its Sobol points have no more numbers, and further rays would be the same ones.
inline constexpr int64_t kMostRays = int64_t{1} << 32;
std::string trace_fault(const TraceConfig& trace, int64_t rays);
// What is wrong with the rectangle an image is to show, or nothing.
std::string view_fault(const Bounds& view);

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
