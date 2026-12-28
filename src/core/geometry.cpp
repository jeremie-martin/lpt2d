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
                          [](const Ellipse& e) {
                              float cr = std::cos(e.rotation), sr = std::sin(e.rotation);
                              float hx = std::sqrt(e.semi_a * e.semi_a * cr * cr + e.semi_b * e.semi_b * sr * sr);
                              float hy = std::sqrt(e.semi_a * e.semi_a * sr * sr + e.semi_b * e.semi_b * cr * cr);
                              return Bounds{e.center - Vec2{hx, hy}, e.center + Vec2{hx, hy}};
                          },
                          [](const Path& path) {
                              return trace_outline(path).bounds();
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
                          [](const NeonLight& light) { return trace_outline(light.path()).bounds(); },
                          [](const ProjectorLight& light) {
                              if (light.source == ProjectorSource::Ball) {
                                  float r = light.source_radius;
                                  return Bounds{
                                      {light.position.x - r, light.position.y - r},
                                      {light.position.x + r, light.position.y + r},
                                  };
                              }
                              const Vec2 dir = light.direction.normalized();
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

    const auto expand_by = [&](Bounds b) {
        if (!(b.min.x <= b.max.x)) return; // nothing of it is left to trace
        expand(b.min);
        expand(b.max);
    };
    for (const auto& shape : scene.shapes)
        expand_by(traced_bounds(trace_shape(shape)));

    for (const auto& light : scene.lights)
        expand_by(light_bounds(light));

    for (const auto& group : scene.groups) {
        for (const auto& shape : group.shapes)
            expand_by(traced_bounds(trace_shape(shape, group.transform)));
        for (const auto& light : group.lights) {
            if (const auto* neon = std::get_if<NeonLight>(&light))
                expand_by(traced_bounds(trace_shape(neon->path(), group.transform)));
            else
                expand_by(light_bounds(transform_light(light, group.transform)));
        }
    }

    if (lo.x > hi.x) return {{-1, -1}, {1, 1}};
    // A point has no extent to pad. Give it the empty scene's view, centred on the point.
    if (lo == hi && padding > 0) return {lo - Vec2{1, 1}, hi + Vec2{1, 1}};
    Vec2 size = hi - lo;
    float pad = std::max(size.x, size.y) * padding;
    return {lo - Vec2{pad, pad}, hi + Vec2{pad, pad}};
}

// ─── Transform helpers ───────────────────────────────────────────

Shape transform_shape(const Shape& s, const Transform2D& t) {
    if (t.is_identity()) return s;
    float uniform_scale = std::sqrt(std::abs(t.scale.x * t.scale.y));
    return std::visit(overloaded{
        [&](const Circle& c) -> Shape {
            Circle r = c;
            r.center = t.apply(c.center);
            r.radius = c.radius * uniform_scale;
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
            r.radius = a.radius * uniform_scale;
            r.sweep = clamp_arc_sweep(a.sweep);
            // Where its first end goes; mirrored, it is the other end that the arc now starts from.
            const bool mirrored = t.scale.x * t.scale.y < 0.0f;
            const float from = a.angle_start + (mirrored ? r.sweep : 0.0f);
            const Vec2 d = t.apply_direction({std::cos(from), std::sin(from)});
            r.angle_start = normalize_angle(std::atan2(d.y, d.x));
            return r;
        },
        [&](const Ellipse& e) -> Shape {
            return transform_ellipse_affine(e, t);
        },
        [&](const Path& p) -> Shape {
            Path r = p;
            for (PathVertex& v : r.vertices) {
                v.at = t.apply(v.at);
                v.radius *= uniform_scale;
            }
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
        [&](const NeonLight& neon) -> Light {
            NeonLight r = neon;
            const float size = std::sqrt(std::abs(t.scale.x * t.scale.y));
            r.width *= size;
            r.reach *= size;
            for (PathVertex& v : r.vertices) {
                v.at = t.apply(v.at);
                v.radius *= size;
            }
            return r;
        },
        [&](const ProjectorLight& pl) -> Light {
            ProjectorLight r = pl;
            r.position = t.apply(pl.position);
            // The beam is what lies between its two edges, and those are
            // directions like any other: an even scale leaves the angle
            // between them as it is, an uneven one opens or closes it. A beam
            // wider than half a turn is followed by the edges of what it leaves out.
            const Vec2 direction = std::isnormal(pl.direction.length_sq()) ? pl.direction : pl.direction.normalized();
            r.direction = t.apply_direction(direction);
            if (std::abs(t.scale.x) != std::abs(t.scale.y) && pl.spread > 0.0f && pl.spread < TWO_PI) {
                const float axis = std::atan2(pl.direction.y, pl.direction.x);
                const bool wide = pl.spread > PI;
                const float half = 0.5f * (wide ? TWO_PI - pl.spread : pl.spread);
                const float middle = wide ? axis + PI : axis;
                const Vec2 one = t.apply_direction({std::cos(middle + half), std::sin(middle + half)}).normalized();
                const Vec2 other = t.apply_direction({std::cos(middle - half), std::sin(middle - half)}).normalized();
                const float between = std::atan2(std::abs(one.x * other.y - one.y * other.x), one.dot(other));
                Vec2 bisector = one + other;
                // Opposite edges (half a turn, which stays half a turn) have no sum: the middle is then
                // square to them, on the side the old middle went to.
                if (bisector.length_sq() <= 1e-12f) {
                    const Vec2 square{-one.y, one.x};
                    const Vec2 went = t.apply_direction({std::cos(middle), std::sin(middle)});
                    bisector = square.dot(went) >= 0.0f ? square : -square;
                }
                r.direction = wide ? -bisector : bisector;
                r.spread = wide ? TWO_PI - between : between;
            }
            // The aperture lies across the beam, and is scaled as that direction is.
            const Vec2 across = t.apply_direction(direction.perp());
            r.source_radius = pl.source_radius * across.length() / std::max(direction.length(), 1e-30f);
            return r;
        },
    }, l);
}

// ─── Interior ────────────────────────────────────────────────────

bool contours_contain(const std::vector<std::vector<Vec2>>& contours, Vec2 p) {
    bool inside = false;
    for (const std::vector<Vec2>& points : contours)
        for (size_t i = 0, j = points.size() - 1; i < points.size(); j = i++) {
            const Vec2 a = points[i], b = points[j];
            if ((a.y > p.y) != (b.y > p.y) && p.x < a.x + (b.x - a.x) * (p.y - a.y) / (b.y - a.y))
                inside = !inside;
        }
    return inside;
}

float contours_area(const std::vector<std::vector<Vec2>>& contours) {
    double twice = 0.0;
    for (const std::vector<Vec2>& points : contours) twice += signed_area2(points, [](Vec2 p) { return p; });
    return (float)(0.5 * std::abs(twice));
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
