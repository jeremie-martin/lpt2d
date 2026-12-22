#include "geometry.h"

#include "outline.h"
#include "color.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>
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
            // The beam is what lies between its two edges, and those are
            // directions like any other: an even scale leaves the angle
            // between them as it is, an uneven one opens or closes it. A beam
            // wider than half a turn is followed by the edges of what it leaves out.
            r.direction = t.apply_direction(pl.direction);
            if (std::abs(t.scale.x) != std::abs(t.scale.y) && pl.spread > 0.0f && pl.spread < TWO_PI) {
                const float axis = std::atan2(pl.direction.y, pl.direction.x);
                const bool wide = pl.spread > PI;
                const float half = 0.5f * (wide ? TWO_PI - pl.spread : pl.spread);
                const float middle = wide ? axis + PI : axis;
                const Vec2 one = t.apply_direction({std::cos(middle + half), std::sin(middle + half)}).normalized();
                const Vec2 other = t.apply_direction({std::cos(middle - half), std::sin(middle - half)}).normalized();
                const float between = std::atan2(std::abs(one.x * other.y - one.y * other.x), one.dot(other));
                const Vec2 bisector = one + other;
                // Edges that have become opposite have no bisector: the axis, though no longer in the middle, is kept.
                if (bisector.length_sq() > 1e-12f) r.direction = wide ? -bisector : bisector;
                r.spread = wide ? TWO_PI - between : between;
            }
            // The aperture lies across the beam, and is scaled as that direction is.
            const Vec2 across = t.apply_direction({-pl.direction.y, pl.direction.x});
            r.source_radius = pl.source_radius * across.length() / std::max(pl.direction.length(), 1e-30f);
            return r;
        },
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

// ─── Media ───────────────────────────────────────────────────────

std::optional<Vec2> media_nested_deeper_than(const Scene& scene, int limit) {
    struct Region {
        std::vector<Vec2> outline;
        Bounds box;
        bool crowded = false; // its box is one of more than `limit` that share a point
    };
    std::vector<Region> regions;
    const auto add = [&](const Shape& shape) {
        const auto material = scene.materials.find(shape_material_id(shape));
        if (material == scene.materials.end() || !bounds_medium(material->second)) return;
        std::vector<Vec2> outline = shape_outline(shape);
        if (outline.size() < 3) return;
        Bounds box{outline[0], outline[0]};
        for (const Vec2 p : outline)
            box = {{std::min(box.min.x, p.x), std::min(box.min.y, p.y)}, {std::max(box.max.x, p.x), std::max(box.max.y, p.y)}};
        regions.push_back({std::move(outline), box});
    };
    for (const Shape& shape : scene.shapes) add(shape);
    for (const Group& group : scene.groups)
        for (const Shape& shape : group.shapes) add(transform_shape(shape, group.transform));
    if (static_cast<int>(regions.size()) <= limit) return std::nullopt;

    // Shapes that overlap somewhere have boxes that do, and boxes that share a point share the
    // corner where the last of them starts in x and in y. So: at the left side of each box, the
    // boxes that span it, swept in y. Nearly every scene is cleared here.
    bool any = false;
    for (const Region& at : regions) {
        std::vector<std::pair<float, int>> ends; // y, +1 where a box starts and -1 where it ends
        for (const Region& r : regions)
            if (r.box.min.x <= at.box.min.x && at.box.min.x <= r.box.max.x) {
                ends.push_back({r.box.min.y, +1});
                ends.push_back({r.box.max.y, -1});
            }
        std::sort(ends.begin(), ends.end(), [](const auto& a, const auto& b) {
            return a.first < b.first || (a.first == b.first && a.second > b.second);
        });
        int depth = 0;
        for (const auto& [y, step] : ends) {
            depth += step;
            if (depth <= limit) continue;
            any = true;
            for (Region& r : regions)
                if (r.box.min.x <= at.box.min.x && at.box.min.x <= r.box.max.x && r.box.min.y <= y && y <= r.box.max.y)
                    r.crowded = true;
        }
    }
    if (!any) return std::nullopt;

    // The shapes themselves, among those. Where the most of them overlap is a patch bounded by
    // pieces of their outlines, each with the patch on its shape's inside. Every stretch of an
    // outline between two crossings with other outlines is tried: the point half way to the next
    // outline on either side of its middle is strictly inside a patch next to it.
    std::vector<const Region*> crowded;
    float extent = 0.0f;
    for (const Region& r : regions)
        if (r.crowded) {
            crowded.push_back(&r);
            extent = std::max({extent, r.box.max.x - r.box.min.x, r.box.max.y - r.box.min.y});
        }
    const float touching = 1e-6f * extent; // outlines closer than this to each other are one line
    const auto overlap = [](const Bounds& a, const Bounds& b) {
        return a.min.x <= b.max.x && b.min.x <= a.max.x && a.min.y <= b.max.y && b.min.y <= a.max.y;
    };
    const auto depth_at = [&](Vec2 p) {
        int depth = 0;
        for (const Region* r : crowded)
            if (r->box.min.x <= p.x && p.x <= r->box.max.x && r->box.min.y <= p.y && p.y <= r->box.max.y &&
                outline_contains(r->outline, p))
                ++depth;
        return depth;
    };
    std::vector<float> cuts;
    for (const Region* region : crowded) {
        std::vector<const Region*> near;
        for (const Region* other : crowded)
            if (overlap(region->box, other->box)) near.push_back(other);
        const std::vector<Vec2>& points = region->outline;
        for (size_t i = 0; i < points.size(); ++i) {
            const Vec2 a = points[i], along = points[(i + 1) % points.size()] - a;
            if (along.length_sq() == 0.0f) continue;
            cuts.assign({0.0f, 1.0f});
            for (const Region* other : near) {
                if (other == region) continue;
                for (size_t j = 0; j < other->outline.size(); ++j) {
                    const Vec2 c = other->outline[j], edge = other->outline[(j + 1) % other->outline.size()] - c;
                    const float across = cross(along, edge);
                    if (across == 0.0f) continue;
                    const float t = cross(c - a, edge) / across, u = cross(c - a, along) / across;
                    if (t > 0.0f && t < 1.0f && u >= 0.0f && u <= 1.0f) cuts.push_back(t);
                }
            }
            std::sort(cuts.begin(), cuts.end());
            const Vec2 normal = along.perp().normalized();
            for (size_t k = 0; k + 1 < cuts.size(); ++k) {
                if (cuts[k + 1] <= cuts[k]) continue;
                const Vec2 middle = a + along * (0.5f * (cuts[k] + cuts[k + 1]));
                for (const float side : {1.0f, -1.0f}) {
                    const Vec2 toward = normal * side;
                    float nearest = std::numeric_limits<float>::infinity();
                    for (const Region* other : near)
                        for (size_t j = 0; j < other->outline.size(); ++j) {
                            const Vec2 c = other->outline[j], edge = other->outline[(j + 1) % other->outline.size()] - c;
                            const float across = cross(toward, edge);
                            if (across == 0.0f) continue;
                            const float t = cross(c - middle, edge) / across, u = cross(c - middle, toward) / across;
                            if (t > touching && t < nearest && u >= 0.0f && u <= 1.0f) nearest = t;
                        }
                    if (!std::isfinite(nearest)) continue;
                    const Vec2 probe = middle + toward * (0.5f * nearest);
                    if (depth_at(probe) > limit) return probe;
                }
            }
        }
    }
    return std::nullopt;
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
