#include "manipulate.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <variant>

namespace {

constexpr float kMinRadius = 0.01f;

Vec2 rotated(Vec2 v, float angle) {
    const float c = std::cos(angle), s = std::sin(angle);
    return {v.x * c - v.y * s, v.x * s + v.y * c};
}

Vec2 about(Vec2 p, Vec2 pivot, float angle, Vec2 factor) {
    const Vec2 d = p - pivot;
    return pivot + rotated({d.x * factor.x, d.y * factor.y}, angle);
}

Vec2 unit_or_x(Vec2 v) { return v.length_sq() > 1e-12f ? v.normalized() : Vec2{1, 0}; }

// Rotate by `angle` and scale by `factor` about `pivot`, then shift by `delta`.
void transform(Shape& shape, Vec2 pivot, Vec2 delta, float angle, Vec2 factor) {
    const auto at = [&](Vec2 p) { return about(p, pivot, angle, factor) + delta; };
    const float size = std::sqrt(std::abs(factor.x * factor.y)); // radii have no direction to stretch in
    std::visit(overloaded{
        [&](Circle& c) { c.center = at(c.center); c.radius = std::max(c.radius * size, kMinRadius); },
        [&](Segment& s) { s.a = at(s.a); s.b = at(s.b); },
        [&](Arc& a) {
            a.center = at(a.center);
            a.radius = std::max(a.radius * size, kMinRadius);
            a.angle_start = normalize_angle(a.angle_start + angle);
        },
        [&](Ellipse& e) {
            e.center = at(e.center);
            e.semi_a = std::max(e.semi_a * size, kMinRadius);
            e.semi_b = std::max(e.semi_b * size, kMinRadius);
            e.rotation += angle;
        },
        [&](Path& p) {
            for (PathVertex& v : p.vertices) {
                v.at = at(v.at);
                v.radius *= size;
            }
        },
    }, shape);
}

void transform(Light& light, Vec2 pivot, Vec2 delta, float angle, Vec2 factor) {
    const auto at = [&](Vec2 p) { return about(p, pivot, angle, factor) + delta; };
    std::visit(overloaded{
        [&](PointLight& l) { l.position = at(l.position); },
        [&](SegmentLight& l) { l.a = at(l.a); l.b = at(l.b); },
        [&](NeonLight& l) {
            const float size = std::sqrt(std::abs(factor.x * factor.y));
            for (PathVertex& v : l.vertices) {
                v.at = at(v.at);
                v.radius *= size;
            }
            l.width *= size;
            l.reach *= size;
        },
        [&](ProjectorLight& l) {
            l.position = at(l.position);
            l.direction = unit_or_x(rotated(l.direction, angle));
            l.source_radius *= std::sqrt(std::abs(factor.x * factor.y));
        },
    }, light);
}

void add_shape_handles(std::vector<Handle>& out, const ObjectRef& ref, const Shape& shape) {
    const auto put = [&](Handle::Kind kind, int index, Vec2 at) { out.push_back({kind, ref, index, at}); };
    std::visit(overloaded{
        [&](const Circle& c) {
            put(Handle::Point, 0, c.center);
            put(Handle::Radius, 0, c.center + Vec2{c.radius, 0});
        },
        [&](const Segment& s) { put(Handle::Point, 0, s.a); put(Handle::Point, 1, s.b); },
        [&](const Arc& a) {
            put(Handle::Point, 0, a.center);
            put(Handle::Radius, 0, arc_mid_point(a));
            put(Handle::Angle, 0, arc_point(a, a.angle_start));
            put(Handle::Angle, 1, arc_point(a, (double)a.angle_start + clamp_arc_sweep(a.sweep)));
        },
        [&](const Ellipse& e) {
            put(Handle::Point, 0, e.center);
            put(Handle::Radius, 0, e.center + rotated({e.semi_a, 0}, e.rotation));
            put(Handle::Radius, 1, e.center + rotated({0, e.semi_b}, e.rotation));
        },
        [&](const Path& p) {
            // A vertex whose corner is cut is off the outline: a control point.
            const PathContours boundary(p);
            for (const auto& contour : boundary.contours)
                for (int i : contour)
                    put(p.vertices[i].sharp() ? Handle::Point : Handle::Control, i, p.vertices[i].at);
        },
    }, shape);
}

void add_light_handles(std::vector<Handle>& out, const ObjectRef& ref, const Light& light, float reach) {
    const auto put = [&](Handle::Kind kind, int index, Vec2 at) { out.push_back({kind, ref, index, at}); };
    std::visit(overloaded{
        [&](const PointLight& l) { put(Handle::Point, 0, l.position); },
        [&](const SegmentLight& l) { put(Handle::Point, 0, l.a); put(Handle::Point, 1, l.b); },
        [&](const NeonLight& l) { add_shape_handles(out, ref, l.path()); },
        [&](const ProjectorLight& l) {
            const Vec2 dir = unit_or_x(l.direction);
            put(Handle::Point, 0, l.position);
            put(Handle::Direction, 0, l.position + dir * reach);
            // On the end of the aperture; held out a little when the aperture is too small to grab.
            put(Handle::Radius, 0, l.position + dir.perp() * std::max(l.source_radius, 0.25f * reach));
        },
    }, light);
}

void drag_shape_handle(Shape& shape, const Handle& h, Vec2 p) {
    std::visit(overloaded{
        [&](Circle& c) {
            if (h.kind == Handle::Radius) c.radius = std::max((p - c.center).length(), kMinRadius);
            else c.center = p;
        },
        [&](Segment& s) { (h.index == 0 ? s.a : s.b) = p; },
        [&](Arc& a) {
            if (h.kind == Handle::Point) {
                a.center = p;
            } else if (h.kind == Handle::Radius) {
                a.radius = std::max((p - a.center).length(), kMinRadius);
            } else {
                const float angle = normalize_angle(std::atan2(p.y - a.center.y, p.x - a.center.x));
                const float sweep = clamp_arc_sweep(a.sweep);
                if (sweep >= TWO_PI) {
                    a.angle_start = angle; // a full turn has one end; it goes where it is put
                } else if (h.index == 0) {
                    a.sweep = clamp_arc_sweep(normalize_angle(normalize_angle(a.angle_start) + sweep - angle)); // the other end stays
                    a.angle_start = angle;
                } else {
                    a.sweep = clamp_arc_sweep(normalize_angle(angle - normalize_angle(a.angle_start)));
                }
            }
        },
        [&](Ellipse& e) {
            if (h.kind == Handle::Point) { e.center = p; return; }
            const Vec2 local = rotated(p - e.center, -e.rotation);
            (h.index == 0 ? e.semi_a : e.semi_b) = std::max(h.index == 0 ? local.x : local.y, kMinRadius);
        },
        [&](Path& path) { move_vertex(path, h.index, p); },
    }, shape);
}

void drag_light_handle(Light& light, const Handle& h, Vec2 p) {
    std::visit(overloaded{
        [&](PointLight& l) { l.position = p; },
        [&](SegmentLight& l) { (h.index == 0 ? l.a : l.b) = p; },
        [&](NeonLight& l) {
            Path path = l.path();
            move_vertex(path, h.index, p);
            l.vertices = std::move(path.vertices);
        },
        [&](ProjectorLight& l) {
            if (h.kind == Handle::Direction) {
                if ((p - l.position).length_sq() > 1e-12f) l.direction = (p - l.position).normalized();
            } else if (h.kind == Handle::Radius) {
                l.source_radius = std::abs((p - l.position).dot(unit_or_x(l.direction).perp()));
            } else {
                l.position = p;
            }
        },
    }, light);
}

float typed_value(const Gesture& g, float otherwise) {
    if (g.typed.empty()) return otherwise;
    char* end = nullptr;
    const float value = std::strtof(g.typed.c_str(), &end);
    return end != g.typed.c_str() ? value : otherwise;
}

} // namespace

// ─── Handles ────────────────────────────────────────────────────────────

std::vector<Handle> handles_of(const Scene& scene, const Selection& selection, float reach) {
    std::vector<Handle> out;
    for (const ObjectRef& ref : selection.items) {
        const Transform2D t = placement(scene, ref);
        if (const Shape* shape = shape_at(scene, ref))
            add_shape_handles(out, ref, transform_shape(*shape, t));
        else if (const Light* light = light_at(scene, ref))
            add_light_handles(out, ref, transform_light(*light, t), reach);
        else if (const Group* group = group_at(scene, ref))
            out.push_back({Handle::Origin, ref, 0, group->transform.translate});
    }
    return out;
}

int pick_handle(std::span<const Handle> handles, Vec2 p, float reach) {
    int best = -1;
    for (int i = 0; i < (int)handles.size(); ++i)
        if (const float d = (p - handles[i].position).length(); d < reach) {
            reach = d;
            best = i;
        }
    return best;
}

void move_vertex(Path& path, int index, Vec2 to) {
    if (index < 0 || index >= (int)path.vertices.size()) return;
    const PathContours boundary(path);
    if (boundary.joined[index] < 0) return;
    for (size_t i = 0; i < path.vertices.size(); ++i)
        if (boundary.joined[i] == boundary.joined[index]) path.vertices[i].at = to;
}

void drag_handle(Scene& scene, const Handle& handle, Vec2 to) {
    const Vec2 p = to_local(placement(scene, handle.object), to);
    if (Shape* shape = shape_at(scene, handle.object))
        drag_shape_handle(*shape, handle, p);
    else if (Light* light = light_at(scene, handle.object))
        drag_light_handle(*light, handle, p);
    else if (Group* group = group_at(scene, handle.object))
        group->transform.translate = to;
}

// ─── Gestures ───────────────────────────────────────────────────────────

GestureValue gesture_value(const Gesture& g, Vec2 pointer, bool stepped) {
    GestureValue value;
    switch (g.kind) {
    case Gesture::Move: {
        value.delta = pointer - g.start;
        if (g.only_x) value.delta.y = 0;
        if (g.only_y) value.delta.x = 0;
        if (!g.typed.empty()) {
            const float d = typed_value(g, 0.0f);
            value.delta = g.only_x ? Vec2{d, 0} : g.only_y ? Vec2{0, d} : Vec2{d, d};
        }
        break;
    }
    case Gesture::Rotate: {
        const Vec2 from = g.start - g.pivot, to = pointer - g.pivot;
        float angle = std::atan2(to.y, to.x) - std::atan2(from.y, from.x);
        if (stepped) angle = std::round(angle / (PI / 36.0f)) * (PI / 36.0f);
        value.angle = g.typed.empty() ? angle : typed_value(g, 0.0f) * PI / 180.0f;
        break;
    }
    case Gesture::Scale: {
        const float from = (g.start - g.pivot).length();
        float f = from > 1e-6f ? (pointer - g.pivot).length() / from : 1.0f;
        if (stepped) f = std::round(f * 10.0f) / 10.0f;
        f = std::max(typed_value(g, f), 0.01f);
        value.factor = {g.only_y ? 1.0f : f, g.only_x ? 1.0f : f};
        break;
    }
    case Gesture::None: break;
    }
    return value;
}

void apply_gesture(Scene& scene, const Gesture& g, const Selection& selection, const GestureValue& v) {
    for (const ObjectRef& ref : selection.items) {
        // A member is transformed in its group's coordinates.
        const Transform2D t = placement(g.before, ref);
        const Vec2 pivot = to_local(t, g.pivot), delta = to_local_direction(t, v.delta);
        if (const Shape* from = shape_at(g.before, ref)) {
            if (Shape* shape = shape_at(scene, ref)) {
                *shape = *from;
                transform(*shape, pivot, delta, v.angle, v.factor);
            }
        } else if (const Light* from = light_at(g.before, ref)) {
            if (Light* light = light_at(scene, ref)) {
                *light = *from;
                transform(*light, pivot, delta, v.angle, v.factor);
            }
        } else if (const Group* from = group_at(g.before, ref)) {
            if (Group* group = group_at(scene, ref)) {
                group->transform.translate = about(from->transform.translate, g.pivot, v.angle, v.factor) + v.delta;
                group->transform.rotate = from->transform.rotate + v.angle;
                group->transform.scale = {from->transform.scale.x * v.factor.x, from->transform.scale.y * v.factor.y};
            }
        }
    }
}

void translate(Shape& shape, Vec2 delta) { transform(shape, {0, 0}, delta, 0.0f, {1, 1}); }
void translate(Light& light, Vec2 delta) { transform(light, {0, 0}, delta, 0.0f, {1, 1}); }

// ─── Alignment ──────────────────────────────────────────────────────────

Vec2 align(const Bounds& moving, std::span<const Bounds> others, float reach, std::vector<AlignGuide>* guides) {
    struct Best { float shift = 0.0f, gap; bool found = false; AlignGuide guide; };
    Best best[2] = {{0.0f, reach, false, {}}, {0.0f, reach, false, {}}}; // x (vertical guides), y
    const auto lines = [](const Bounds& b, int axis) {
        const float lo = axis ? b.min.y : b.min.x, hi = axis ? b.max.y : b.max.x;
        return std::array<float, 3>{lo, 0.5f * (lo + hi), hi};
    };
    for (const Bounds& other : others)
        for (int axis = 0; axis < 2; ++axis)
            for (float mine : lines(moving, axis))
                for (float theirs : lines(other, axis)) {
                    const float gap = std::abs(theirs - mine);
                    if (gap > best[axis].gap) continue;
                    // The guide spans both objects along the other axis.
                    const float from = axis ? std::min(moving.min.x, other.min.x) : std::min(moving.min.y, other.min.y);
                    const float to = axis ? std::max(moving.max.x, other.max.x) : std::max(moving.max.y, other.max.y);
                    best[axis] = {theirs - mine, gap, true, {axis == 0, theirs, from, to}};
                }
    if (guides)
        for (const Best& b : best)
            if (b.found) guides->push_back(b.guide);
    return {best[0].shift, best[1].shift};
}
