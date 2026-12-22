#include "geometry.h"

#include "outline.h"
#include "color.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <variant>

// ─── Arc geometry helpers ─────────────────────────────────────────

float normalize_angle(float angle) {
    angle = std::fmod(angle, TWO_PI);
    if (angle < 0.0f) angle += TWO_PI;
    return angle;
}

float clamp_arc_sweep(float sweep) {
    return std::clamp(sweep, 0.0f, TWO_PI);
}

float arc_end_angle(const Arc& arc) {
    return normalize_angle(arc.angle_start + clamp_arc_sweep(arc.sweep));
}

float arc_mid_angle(const Arc& arc) {
    return normalize_angle(arc.angle_start + 0.5f * clamp_arc_sweep(arc.sweep));
}

Vec2 arc_point(const Arc& arc, float angle) {
    return arc.center + Vec2{arc.radius * std::cos(angle), arc.radius * std::sin(angle)};
}

Vec2 arc_start_point(const Arc& arc) {
    return arc_point(arc, arc.angle_start);
}

Vec2 arc_end_point(const Arc& arc) {
    return arc_point(arc, arc_end_angle(arc));
}

Vec2 arc_mid_point(const Arc& arc) {
    return arc_point(arc, arc_mid_angle(arc));
}

bool angle_in_arc(float angle, const Arc& arc) {
    float sweep = clamp_arc_sweep(arc.sweep);
    if (sweep >= TWO_PI - INTERSECT_EPS)
        return true;
    float delta = normalize_angle(angle - arc.angle_start);
    return delta <= sweep + INTERSECT_EPS;
}

Bounds arc_bounds(const Arc& arc) {
    if (clamp_arc_sweep(arc.sweep) >= TWO_PI - INTERSECT_EPS) {
        return {arc.center - Vec2{arc.radius, arc.radius},
                arc.center + Vec2{arc.radius, arc.radius}};
    }

    float inf = std::numeric_limits<float>::max();
    Vec2 lo{inf, inf}, hi{-inf, -inf};
    auto expand = [&](Vec2 p) {
        lo.x = std::min(lo.x, p.x);
        lo.y = std::min(lo.y, p.y);
        hi.x = std::max(hi.x, p.x);
        hi.y = std::max(hi.y, p.y);
    };

    expand(arc_start_point(arc));
    expand(arc_end_point(arc));

    constexpr float cardinals[] = {0.0f, 0.5f * PI, PI, 1.5f * PI};
    for (float angle : cardinals) {
        if (angle_in_arc(angle, arc))
            expand(arc_point(arc, angle));
    }

    return {lo, hi};
}

float point_arc_distance(Vec2 p, const Arc& arc) {
    Vec2 d = p - arc.center;
    float dc = d.length();
    if (dc < 1e-10f)
        return arc.radius;

    float angle = std::atan2(d.y, d.x);
    if (angle_in_arc(angle, arc))
        return std::abs(dc - arc.radius);

    return std::min((p - arc_start_point(arc)).length(),
                    (p - arc_end_point(arc)).length());
}

namespace {

float cross(Vec2 a, Vec2 b) {
    return a.x * b.y - a.y * b.x;
}

bool point_in_triangle(Vec2 p, Vec2 a, Vec2 b, Vec2 c, float eps) {
    float c0 = cross(b - a, p - a);
    float c1 = cross(c - b, p - b);
    float c2 = cross(a - c, p - c);
    bool has_neg = (c0 < -eps) || (c1 < -eps) || (c2 < -eps);
    bool has_pos = (c0 > eps) || (c1 > eps) || (c2 > eps);
    return !(has_neg && has_pos);
}

} // namespace

// ─── Ellipse affine transform ─────────────────────────────────────

static Ellipse transform_ellipse_affine(const Ellipse& ellipse, const Transform2D& t) {
    Ellipse out = ellipse;
    out.center = t.apply(ellipse.center);

    const float cr = std::cos(ellipse.rotation);
    const float sr = std::sin(ellipse.rotation);
    const float tc = std::cos(t.rotate);
    const float ts = std::sin(t.rotate);

    const float sx = t.scale.x;
    const float sy = t.scale.y;
    const float a = ellipse.semi_a;
    const float b = ellipse.semi_b;
    const float b00 = a * (tc * sx * cr - ts * sy * sr);
    const float b01 = -b * (tc * sx * sr + ts * sy * cr);
    const float b10 = a * (ts * sx * cr + tc * sy * sr);
    const float b11 = b * (-ts * sx * sr + tc * sy * cr);

    const float c00 = b00 * b00 + b01 * b01;
    const float c01 = b00 * b10 + b01 * b11;
    const float c11 = b10 * b10 + b11 * b11;
    const float trace = c00 + c11;
    const float det = c00 * c11 - c01 * c01;
    const float disc = std::sqrt(std::max(0.0f, trace * trace * 0.25f - det));
    const float lambda_major = std::max(0.0f, trace * 0.5f + disc);
    const float lambda_minor = std::max(0.0f, trace * 0.5f - disc);

    out.semi_a = std::max(std::sqrt(lambda_major), 0.01f);
    out.semi_b = std::max(std::sqrt(lambda_minor), 0.01f);

    Vec2 major_axis{1.0f, 0.0f};
    if (std::abs(c01) > 1e-6f || std::abs(lambda_major - c00) > 1e-6f) {
        major_axis = Vec2{c01, lambda_major - c00};
        if (major_axis.length_sq() < 1e-12f)
            major_axis = Vec2{lambda_major - c11, c01};
        if (major_axis.length_sq() > 1e-12f)
            major_axis = major_axis.normalized();
    }
    out.rotation = normalize_angle(std::atan2(major_axis.y, major_axis.x));
    return out;
}

// ─── Primitive bounds ─────────────────────────────────────────────

Bounds shape_bounds(const Shape& s) {
    return std::visit(overloaded{
                          [](const Circle& c) {
                              return Bounds{c.center - Vec2{c.radius, c.radius},
                                            c.center + Vec2{c.radius, c.radius}};
                          },
                          [](const Segment& seg) {
                              return Bounds{
                                  {std::min(seg.a.x, seg.b.x), std::min(seg.a.y, seg.b.y)},
                                  {std::max(seg.a.x, seg.b.x), std::max(seg.a.y, seg.b.y)},
                              };
                          },
                          [](const Arc& arc) { return arc_bounds(arc); },
                          [](const Bezier& bez) {
                              Vec2 lo{
                                  std::min({bez.p0.x, bez.p1.x, bez.p2.x}),
                                  std::min({bez.p0.y, bez.p1.y, bez.p2.y}),
                              };
                              Vec2 hi{
                                  std::max({bez.p0.x, bez.p1.x, bez.p2.x}),
                                  std::max({bez.p0.y, bez.p1.y, bez.p2.y}),
                              };
                              return Bounds{lo, hi};
                          },
                          [](const Polygon& p) {
                              if (p.vertices.empty()) return Bounds{{0, 0}, {0, 0}};
                              float inf = std::numeric_limits<float>::max();
                              Vec2 lo{inf, inf}, hi{-inf, -inf};
                              for (auto& v : p.vertices) {
                                  lo.x = std::min(lo.x, v.x); lo.y = std::min(lo.y, v.y);
                                  hi.x = std::max(hi.x, v.x); hi.y = std::max(hi.y, v.y);
                              }
                              return Bounds{lo, hi};
                          },
                          [](const Ellipse& e) {
                              float cr = std::cos(e.rotation), sr = std::sin(e.rotation);
                              float hx = std::sqrt(e.semi_a * e.semi_a * cr * cr + e.semi_b * e.semi_b * sr * sr);
                              float hy = std::sqrt(e.semi_a * e.semi_a * sr * sr + e.semi_b * e.semi_b * cr * cr);
                              return Bounds{e.center - Vec2{hx, hy}, e.center + Vec2{hx, hy}};
                          },
                          [](const Path& path) {
                              if (path.points.empty()) return Bounds{{0, 0}, {0, 0}};
                              float inf = std::numeric_limits<float>::max();
                              Vec2 lo{inf, inf}, hi{-inf, -inf};
                              for (auto& p : path.points) {
                                  lo.x = std::min(lo.x, p.x); lo.y = std::min(lo.y, p.y);
                                  hi.x = std::max(hi.x, p.x); hi.y = std::max(hi.y, p.y);
                              }
                              return Bounds{lo, hi};
                          },
                      },
                      s);
}

Bounds light_bounds(const Light& l) {
    return std::visit(overloaded{
                          [](const PointLight& light) {
                              return Bounds{light.position, light.position};
                          },
                          [](const SegmentLight& light) {
                              return Bounds{
                                  {std::min(light.a.x, light.b.x), std::min(light.a.y, light.b.y)},
                                  {std::max(light.a.x, light.b.x), std::max(light.a.y, light.b.y)},
                              };
                          },
                          [](const ProjectorLight& light) {
                              if (light.source == ProjectorSource::Ball) {
                                  float r = light.source_radius;
                                  return Bounds{
                                      {light.position.x - r, light.position.y - r},
                                      {light.position.x + r, light.position.y + r},
                                  };
                              }
                              Vec2 dir = light.direction.length_sq() > 1e-6f
                                  ? light.direction.normalized()
                                  : Vec2{1.0f, 0.0f};
                              Vec2 tangent = dir.perp() * light.source_radius;
                              Vec2 a = light.position - tangent;
                              Vec2 b = light.position + tangent;
                              return Bounds{
                                  {std::min({light.position.x, a.x, b.x}), std::min({light.position.y, a.y, b.y})},
                                  {std::max({light.position.x, a.x, b.x}), std::max({light.position.y, a.y, b.y})},
                              };
                          },
                      },
                      l);
}

// ─── Scene bounds ─────────────────────────────────────────────────

Bounds compute_bounds(const Scene& scene, float padding) {
    float inf = std::numeric_limits<float>::max();
    Vec2 lo{inf, inf}, hi{-inf, -inf};

    auto expand = [&](Vec2 p) {
        lo.x = std::min(lo.x, p.x);
        lo.y = std::min(lo.y, p.y);
        hi.x = std::max(hi.x, p.x);
        hi.y = std::max(hi.y, p.y);
    };

    for (const auto& shape : scene.shapes) {
        Bounds b = shape_bounds(shape);
        expand(b.min);
        expand(b.max);
    }

    for (const auto& light : scene.lights) {
        Bounds b = light_bounds(light);
        expand(b.min);
        expand(b.max);
    }

    for (const auto& group : scene.groups) {
        for (const auto& shape : group.shapes) {
            Shape ws = transform_shape(shape, group.transform);
            Bounds b = shape_bounds(ws);
            expand(b.min);
            expand(b.max);
        }
        for (const auto& light : group.lights) {
            Light wl = transform_light(light, group.transform);
            Bounds b = light_bounds(wl);
            expand(b.min);
            expand(b.max);
        }
    }

    Vec2 size = hi - lo;
    float pad = std::max(size.x, size.y) * padding;
    return {lo - Vec2{pad, pad}, hi + Vec2{pad, pad}};
}

// ─── Scene diagnostics ───────────────────────────────────────────

std::vector<std::string> diagnose_scene(const Scene& scene) {
    std::vector<std::string> warnings;

    auto overlaps = [](const Bounds& a, const Bounds& b) {
        return a.min.x < b.max.x && a.max.x > b.min.x && a.min.y < b.max.y && a.max.y > b.min.y;
    };

    std::vector<Shape> all_shapes(scene.shapes.begin(), scene.shapes.end());
    for (const auto& group : scene.groups)
        for (const auto& shape : group.shapes)
            all_shapes.push_back(transform_shape(shape, group.transform));

    if ((int)all_shapes.size() > 20) {
        warnings.push_back(
            "High surface count (" + std::to_string(all_shapes.size()) +
            "): many optical surfaces increase scatter probability");
    }

    int glass_no_absorb = 0;
    int emissive_sources = 0;
    for (const auto& shape : all_shapes) {
        const Material& mat = resolve_shape_material(shape, scene.materials);
        if (mat.transmission > 0.5f && mat.absorption < 0.01f)
            ++glass_no_absorb;
        if (mat.emission > 0.0f)
            ++emissive_sources;
    }
    if (glass_no_absorb > 5) {
        warnings.push_back(
            std::to_string(glass_no_absorb) +
            " transparent shapes with near-zero absorption: rays may bounce indefinitely, creating muddy renders");
    }

    std::vector<Bounds> shape_bounds_list;
    shape_bounds_list.reserve(all_shapes.size());
    for (const auto& shape : all_shapes)
        shape_bounds_list.push_back(shape_bounds(shape));

    int overlap_count = 0;
    for (int i = 0; i < (int)shape_bounds_list.size(); ++i) {
        for (int j = i + 1; j < (int)shape_bounds_list.size(); ++j) {
            if (overlaps(shape_bounds_list[i], shape_bounds_list[j]))
                ++overlap_count;
        }
    }
    if (overlap_count > 10)
        warnings.push_back(std::to_string(overlap_count) + " overlapping shape pairs: may cause visual clutter");

    int total_sources = (int)scene.lights.size() + emissive_sources;
    for (const auto& group : scene.groups)
        total_sources += (int)group.lights.size();
    if (total_sources > 10) {
        warnings.push_back(
            "High light/source count (" + std::to_string(total_sources) + "): may create visual noise");
    }

    return warnings;
}

// ─── Polygon fill ───────────────────────────────────────────────

std::vector<Vec2> polygon_fill_boundary(const Polygon& poly, int arc_segments) {
    if (poly.vertices.size() < 3)
        return {};
    return trace_outline(poly).flatten(arc_segments);
}

std::vector<uint32_t> triangulate_simple_polygon(const std::vector<Vec2>& vertices) {
    constexpr float TRI_EPS = 1e-8f;
    int n = (int)vertices.size();
    if (n < 3) return {};

    float area2 = 0.0f;
    for (int i = 0; i < n; ++i) {
        const Vec2& a = vertices[i];
        const Vec2& b = vertices[(i + 1) % n];
        area2 += a.x * b.y - b.x * a.y;
    }
    if (std::abs(area2) <= TRI_EPS) return {};

    bool ccw = area2 > 0.0f;
    std::vector<uint32_t> remaining;
    remaining.reserve(vertices.size());
    for (uint32_t i = 0; i < vertices.size(); ++i)
        remaining.push_back(i);

    std::vector<uint32_t> indices;
    indices.reserve((vertices.size() - 2) * 3);

    bool failed = false;
    size_t guard = 0;
    size_t guard_limit = vertices.size() * vertices.size();
    while (remaining.size() > 3 && guard++ < guard_limit) {
        bool found_ear = false;
        size_t flattest = remaining.size();
        float flattest_turn = std::numeric_limits<float>::max();

        for (size_t i = 0; i < remaining.size(); ++i) {
            uint32_t ia = remaining[(i + remaining.size() - 1) % remaining.size()];
            uint32_t ib = remaining[i];
            uint32_t ic = remaining[(i + 1) % remaining.size()];
            const Vec2& a = vertices[ia];
            const Vec2& b = vertices[ib];
            const Vec2& c = vertices[ic];

            float turn = cross(b - a, c - a);
            if (std::abs(turn) < flattest_turn) {
                flattest_turn = std::abs(turn);
                flattest = i;
            }

            bool convex = ccw ? (turn > TRI_EPS) : (turn < -TRI_EPS);
            if (!convex) continue;

            bool contains_vertex = false;
            for (uint32_t idx : remaining) {
                if (idx == ia || idx == ib || idx == ic) continue;
                if (point_in_triangle(vertices[idx], a, b, c, TRI_EPS)) {
                    contains_vertex = true;
                    break;
                }
            }
            if (contains_vertex) continue;

            indices.push_back(ia);
            indices.push_back(ib);
            indices.push_back(ic);
            remaining.erase(remaining.begin() + (ptrdiff_t)i);
            found_ear = true;
            break;
        }

        if (found_ear) continue;

        if (flattest < remaining.size() && flattest_turn <= TRI_EPS) {
            remaining.erase(remaining.begin() + (ptrdiff_t)flattest);
            continue;
        }

        failed = true;
        break;
    }

    if (failed || remaining.size() != 3)
        return {};

    const Vec2& a = vertices[remaining[0]];
    const Vec2& b = vertices[remaining[1]];
    const Vec2& c = vertices[remaining[2]];
    if (std::abs(cross(b - a, c - a)) <= TRI_EPS)
        return {};

    indices.push_back(remaining[0]);
    indices.push_back(remaining[1]);
    indices.push_back(remaining[2]);
    return indices;
}

// ─── Path fitting ──────────────────────────────────────────────

Path fit_path_from_samples(const std::vector<Vec2>& samples, std::string material_id, bool closed) {
    Path path;
    path.material_id = std::move(material_id);
    path.closed = closed;
    int n = (int)samples.size();

    if (n < 2) {
        if (n == 1) path.points = {samples[0], samples[0], samples[0]};
        return path;
    }
    if (n == 2) {
        path.points = {samples[0], (samples[0] + samples[1]) * 0.5f, samples[1]};
        return path;
    }

    // B-spline midpoint method: samples become control points,
    // midpoints between consecutive samples become on-curve points.
    // First/last on-curve are clamped to first/last samples.
    path.points.push_back(samples[0]);
    path.points.push_back(samples[1]);
    for (int i = 1; i < n - 2; ++i) {
        path.points.push_back((samples[i] + samples[i + 1]) * 0.5f);
        path.points.push_back(samples[i + 1]);
    }
    path.points.push_back(samples[n - 1]);

    return path;
}

// ─── Transform helpers ───────────────────────────────────────────

Shape transform_shape(const Shape& s, const Transform2D& t) {
    if (t.is_identity()) return s;
    float uniform_scale = std::sqrt(std::abs(t.scale.x * t.scale.y));
    return std::visit(overloaded{
        [&](const Circle& c) -> Shape {
            Circle r = c;
            r.center = t.apply(c.center);
            r.radius = std::max(c.radius * uniform_scale, 0.01f);
            return r;
        },
        [&](const Segment& seg) -> Shape {
            Segment r = seg;
            r.a = t.apply(seg.a);
            r.b = t.apply(seg.b);
            return r;
        },
        [&](const Arc& a) -> Shape {
            Arc r = a;
            r.center = t.apply(a.center);
            r.radius = std::max(a.radius * uniform_scale, 0.01f);
            r.angle_start = normalize_angle(a.angle_start + t.rotate);
            r.sweep = clamp_arc_sweep(a.sweep);
            return r;
        },
        [&](const Bezier& b) -> Shape {
            Bezier r = b;
            r.p0 = t.apply(b.p0);
            r.p1 = t.apply(b.p1);
            r.p2 = t.apply(b.p2);
            return r;
        },
        [&](const Polygon& p) -> Shape {
            Polygon r = p;
            for (auto& v : r.vertices) v = t.apply(v);
            if (r.corner_radius > 0.0f)
                r.corner_radius = std::max(r.corner_radius * uniform_scale, 0.0f);
            for (auto& radius : r.corner_radii)
                radius = std::max(radius * uniform_scale, 0.0f);
            return r;
        },
        [&](const Ellipse& e) -> Shape {
            return transform_ellipse_affine(e, t);
        },
        [&](const Path& p) -> Shape {
            Path r = p;
            for (auto& v : r.points) v = t.apply(v);
            return r;
        },
    }, s);
}

Light transform_light(const Light& l, const Transform2D& t) {
    if (t.is_identity()) return l;
    return std::visit(overloaded{
        [&](const PointLight& pl) -> Light {
            PointLight r = pl;
            r.position = t.apply(pl.position);
            return r;
        },
        [&](const SegmentLight& sl) -> Light {
            SegmentLight r = sl;
            r.a = t.apply(sl.a);
            r.b = t.apply(sl.b);
            return r;
        },
        [&](const ProjectorLight& pl) -> Light {
            ProjectorLight r = pl;
            r.position = t.apply(pl.position);
            r.direction = t.apply_direction(pl.direction);
            float uniform_scale = std::sqrt(std::abs(t.scale.x * t.scale.y));
            r.source_radius = pl.source_radius * uniform_scale;
            r.spread = pl.spread * uniform_scale;
            sanitize_projector_light(r);
            return r;
        },
    }, l);
}

// ─── Centroid ────────────────────────────────────────────────────

Vec2 shape_centroid(const Shape& s) {
    return std::visit(overloaded{
        [](const Circle& c) { return c.center; },
        [](const Segment& seg) { return (seg.a + seg.b) * 0.5f; },
        [](const Arc& a) { return a.center; },
        [](const Bezier& b) { return (b.p0 + b.p1 + b.p2) * (1.0f / 3.0f); },
        [](const Polygon& p) { return p.centroid(); },
        [](const Ellipse& e) { return e.center; },
        [](const Path& path) {
            if (path.points.empty()) return Vec2{0, 0};
            Vec2 sum{0, 0};
            for (auto& v : path.points) sum = sum + v;
            return sum * (1.0f / path.points.size());
        },
    }, s);
}

Vec2 light_centroid(const Light& l) {
    return std::visit(overloaded{
        [](const PointLight& pl) { return pl.position; },
        [](const SegmentLight& sl) { return (sl.a + sl.b) * 0.5f; },
        [](const ProjectorLight& pl) { return pl.position; },
    }, l);
}

// ─── Interior ────────────────────────────────────────────────────

std::vector<Vec2> shape_outline(const Shape& s) {
    constexpr int kRound = 96; // points around a circle or an ellipse
    constexpr int kCurve = 12; // points along one curved piece of an outline
    return std::visit(overloaded{
        [&](const Circle& c) {
            std::vector<Vec2> out;
            for (int i = 0; i < kRound; ++i) {
                const float a = TWO_PI * static_cast<float>(i) / kRound;
                out.push_back(c.center + Vec2{std::cos(a), std::sin(a)} * c.radius);
            }
            return out;
        },
        [&](const Ellipse& e) {
            std::vector<Vec2> out;
            const float cr = std::cos(e.rotation), sr = std::sin(e.rotation);
            for (int i = 0; i < kRound; ++i) {
                const float a = TWO_PI * static_cast<float>(i) / kRound;
                const float x = e.semi_a * std::cos(a), y = e.semi_b * std::sin(a);
                out.push_back(e.center + Vec2{x * cr - y * sr, x * sr + y * cr});
            }
            return out;
        },
        [&](const auto&) {
            const Outline outline = trace_outline(s);
            return outline.closed ? outline.flatten(kCurve) : std::vector<Vec2>{};
        },
    }, s);
}

bool outline_contains(const std::vector<Vec2>& outline, Vec2 p) {
    bool inside = false;
    for (size_t i = 0, j = outline.size() - 1; i < outline.size(); j = i++) {
        const Vec2 a = outline[i], b = outline[j];
        if ((a.y > p.y) != (b.y > p.y) && p.x < a.x + (b.x - a.x) * (p.y - a.y) / (b.y - a.y))
            inside = !inside;
    }
    return inside;
}

float outline_area(const std::vector<Vec2>& outline) {
    float twice = 0.0f;
    for (size_t i = 0, j = outline.size() - 1; i < outline.size(); j = i++)
        twice += outline[j].x * outline[i].y - outline[i].x * outline[j].y;
    return std::abs(twice) * 0.5f;
}

// ─── Perimeter ───────────────────────────────────────────────────

float shape_perimeter(const Shape& s) {
    return std::visit(overloaded{
        [](const Circle& c) { return TWO_PI * c.radius; },
        [](const Ellipse& e) {
            // Ramanujan's second approximation.
            const float a = e.semi_a, b = e.semi_b;
            const float h = (a - b) * (a - b) / ((a + b) * (a + b));
            return PI * (a + b) * (1.0f + 3.0f * h / (10.0f + std::sqrt(4.0f - 3.0f * h)));
        },
        [&](const auto&) { return trace_outline(s).length(); },
    }, s);
}
