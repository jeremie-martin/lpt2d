#include "objects.h"

#include "outline.h"

#include <algorithm>
#include <cmath>
#include <variant>

namespace {

constexpr int kRoundPoints = 128; // around a circle or an ellipse
constexpr int kCurvePoints = 24;  // along one conic piece of an outline (a quarter turn at most)

float segment_distance(Vec2 p, Vec2 a, Vec2 b) {
    const Vec2 ab = b - a;
    const float len2 = ab.length_sq();
    const float t = len2 > 0.0f ? std::clamp((p - a).dot(ab) / len2, 0.0f, 1.0f) : 0.0f;
    return (p - (a + ab * t)).length();
}

bool inside(const Bounds& rect, Vec2 p) {
    return p.x >= rect.min.x && p.x <= rect.max.x && p.y >= rect.min.y && p.y <= rect.max.y;
}

float cross(Vec2 a, Vec2 b) { return a.x * b.y - a.y * b.x; }

bool segments_cross(Vec2 a, Vec2 b, Vec2 c, Vec2 d) {
    const float d1 = cross(b - a, c - a), d2 = cross(b - a, d - a);
    const float d3 = cross(d - c, a - c), d4 = cross(d - c, b - c);
    return ((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0));
}

void grow(std::optional<Bounds>& all, const std::optional<Bounds>& b) {
    if (!b) return;
    if (!all) { all = b; return; }
    all->min = {std::min(all->min.x, b->min.x), std::min(all->min.y, b->min.y)};
    all->max = {std::max(all->max.x, b->max.x), std::max(all->max.y, b->max.y)};
}

template <class Fn>
void for_each_edge(const Curve& curve, Fn&& fn) {
    for (const std::vector<Vec2>& points : curve.contours) {
        const size_t n = points.size();
        for (size_t i = 0; i + 1 < n; ++i) fn(points[i], points[i + 1]);
        if (curve.closed && n > 2) fn(points[n - 1], points[0]);
        if (n == 1) fn(points[0], points[0]);
    }
}

} // namespace

// ─── References ─────────────────────────────────────────────────────────

Group* group_at(Scene& scene, const ObjectRef& ref) {
    return ref.kind == ObjectRef::Group ? find_group(scene, ref.id) : nullptr;
}

Shape* shape_at(Scene& scene, const ObjectRef& ref) {
    if (ref.kind != ObjectRef::Shape) return nullptr;
    if (ref.group.empty()) return find_shape_in(scene.shapes, ref.id);
    Group* g = find_group(scene, ref.group);
    return g ? find_shape_in(g->shapes, ref.id) : nullptr;
}

Light* light_at(Scene& scene, const ObjectRef& ref) {
    if (ref.kind != ObjectRef::Light) return nullptr;
    if (ref.group.empty()) return find_light_in(scene.lights, ref.id);
    Group* g = find_group(scene, ref.group);
    return g ? find_light_in(g->lights, ref.id) : nullptr;
}

const Shape* shape_at(const Scene& scene, const ObjectRef& ref) { return shape_at(const_cast<Scene&>(scene), ref); }
const Light* light_at(const Scene& scene, const ObjectRef& ref) { return light_at(const_cast<Scene&>(scene), ref); }
const Group* group_at(const Scene& scene, const ObjectRef& ref) { return group_at(const_cast<Scene&>(scene), ref); }

bool exists(const Scene& scene, const ObjectRef& ref) {
    return shape_at(scene, ref) || light_at(scene, ref) || group_at(scene, ref);
}

Transform2D placement(const Scene& scene, const ObjectRef& ref) {
    if (ref.kind != ObjectRef::Group && !ref.group.empty())
        if (const Group* g = find_group(scene, ref.group)) return g->transform;
    return {};
}

Vec2 to_local_direction(const Transform2D& t, Vec2 v) {
    const float c = std::cos(-t.rotate), s = std::sin(-t.rotate);
    const Vec2 r{v.x * c - v.y * s, v.x * s + v.y * c};
    return {t.scale.x != 0.0f ? r.x / t.scale.x : 0.0f, t.scale.y != 0.0f ? r.y / t.scale.y : 0.0f};
}

Vec2 to_local(const Transform2D& t, Vec2 p) { return to_local_direction(t, p - t.translate); }

// ─── Selection ──────────────────────────────────────────────────────────

bool Selection::contains(const ObjectRef& ref) const {
    return std::find(items.begin(), items.end(), ref) != items.end();
}

bool Selection::includes(const ObjectRef& ref) const {
    return contains(ref) || (!ref.group.empty() && contains({ObjectRef::Group, ref.group, {}}));
}

std::string Selection::common_group() const {
    if (items.empty()) return {};
    const auto& group = items.front().group;
    for (const auto& ref : items)
        if (ref.group != group) return {};
    return group;
}

void Selection::remove(const ObjectRef& ref) { std::erase(items, ref); }

void Selection::add(const ObjectRef& ref) {
    // Selecting wearers can span groups. Never apply a gesture to a member twice.
    if (ref.kind == ObjectRef::Group)
        std::erase_if(items, [&](const ObjectRef& item) { return item.group == ref.id; });
    else if (!ref.group.empty())
        remove({ObjectRef::Group, ref.group, {}});
    remove(ref);
    items.push_back(ref);
}

void Selection::click(const ObjectRef& ref, bool additive) {
    if (!ref) {
        if (!additive) clear();
    } else if (additive && contains(ref)) {
        remove(ref);
    } else if (additive || contains(ref)) {
        add(ref);
    } else {
        set(ref);
    }
}

void Selection::prune(const Scene& scene) {
    std::erase_if(items, [&](const ObjectRef& ref) { return !exists(scene, ref); });
}

// ─── Curves ─────────────────────────────────────────────────────────────

Curve shape_curve(const Traced& traced) {
    return std::visit(overloaded{
        [](const Circle& c) {
            Curve curve{{{}}, true};
            for (int i = 0; i < kRoundPoints; ++i) {
                const float a = TWO_PI * (float)i / kRoundPoints;
                curve.contours[0].push_back(c.center + Vec2{std::cos(a), std::sin(a)} * c.radius);
            }
            return curve;
        },
        [](const Ellipse& e) {
            Curve curve{{{}}, true};
            const float cr = std::cos(e.rotation), sr = std::sin(e.rotation);
            for (int i = 0; i < kRoundPoints; ++i) {
                const float a = TWO_PI * (float)i / kRoundPoints;
                const float x = e.semi_a * std::cos(a), y = e.semi_b * std::sin(a);
                curve.contours[0].push_back(e.center + Vec2{x * cr - y * sr, x * sr + y * cr});
            }
            return curve;
        },
        [](const Outline& outline) { return Curve{outline.flatten(kCurvePoints), outline.closed}; },
    }, traced);
}

Light placed_light(const Light& light, const Transform2D& placed) {
    Light world = transform_light(light, placed);
    auto* neon = std::get_if<NeonLight>(&world);
    if (!neon || std::abs(placed.scale.x) == std::abs(placed.scale.y)) return world;

    // An uneven scale stretches a rounded corner into an ellipse. Keep the
    // authored vertices for handles, but pick and draw the transformed arcs.
    const Traced line = trace_shape(std::get<NeonLight>(light).path(), placed);
    neon->vertices.clear();
    for (const auto& contour : std::get<Outline>(line).flatten(kCurvePoints)) {
        const bool cut = !neon->vertices.empty();
        if (cut) neon->vertices.push_back(neon->vertices.front());
        for (Vec2 p : contour) neon->vertices.push_back({p});
        if (cut) neon->vertices.push_back({contour.front()});
    }
    return world;
}

Curve light_curve(const Light& light) {
    return std::visit(overloaded{
        [](const PointLight& l) { return Curve{{{l.position}}, false}; },
        [](const SegmentLight& l) { return Curve{{{l.a, l.b}}, false}; },
        [](const NeonLight& l) { return shape_curve(trace_outline(l.path())); },
        [](const ProjectorLight& l) {
            if (!(l.source_radius > 0.0f)) return Curve{{{l.position}}, false};
            if (l.source == ProjectorSource::Ball) return shape_curve(Circle{{}, l.position, l.source_radius, {}});
            const Vec2 across = l.direction.normalized().perp() * l.source_radius;
            return Curve{{{l.position - across, l.position + across}}, false};
        },
    }, light);
}

float distance(const Curve& curve, Vec2 p) {
    float best = std::numeric_limits<float>::max();
    for_each_edge(curve, [&](Vec2 a, Vec2 b) { best = std::min(best, segment_distance(p, a, b)); });
    return best;
}

bool encloses(const Curve& curve, Vec2 p) { return curve.closed && contours_contain(curve.contours, p); }

std::optional<Bounds> bounds(const Curve& curve) {
    std::optional<Bounds> all;
    for (const std::vector<Vec2>& points : curve.contours)
        for (Vec2 p : points) grow(all, Bounds{p, p});
    return all;
}

bool touches(const Curve& curve, const Bounds& rect) {
    for (const std::vector<Vec2>& points : curve.contours)
        for (Vec2 p : points)
            if (inside(rect, p)) return true;
    const Vec2 corners[4] = {rect.min, {rect.max.x, rect.min.y}, rect.max, {rect.min.x, rect.max.y}};
    bool hit = false;
    for_each_edge(curve, [&](Vec2 a, Vec2 b) {
        for (int i = 0; i < 4 && !hit; ++i) hit = segments_cross(a, b, corners[i], corners[(i + 1) % 4]);
    });
    return hit;
}

// ─── Picking ────────────────────────────────────────────────────────────

ObjectRef selectable(const ObjectRef& object, const std::string& editing_group) {
    if (editing_group.empty())
        return object.group.empty() ? object : ObjectRef{ObjectRef::Group, object.group, {}};
    return object.group == editing_group ? object : ObjectRef{};
}

ObjectRef pick_member(const Scene& scene, Vec2 p, float reach, const std::string& editing_group) {
    ObjectRef near, around;
    float near_distance = reach;
    double around_area = std::numeric_limits<double>::max();
    for_each_placed(scene,
        [&](const ObjectRef& object, const Traced& shape) {
            if (!editing_group.empty() && object.group != editing_group) return;
            const Curve curve = shape_curve(shape);
            if (const float d = distance(curve, p); d < near_distance) {
                near_distance = d;
                near = object;
            }
            if (encloses(curve, p))
                if (const double area = traced_area(shape); area < around_area) {
                    around_area = area;
                    around = object;
                }
        },
        [&](const ObjectRef& object, const Light& light) {
            if (!editing_group.empty() && object.group != editing_group) return;
            // A projector is also picked at its position, which may lie off its aperture's outline.
            float d = distance(light_curve(light), p);
            if (const auto* projector = std::get_if<ProjectorLight>(&light))
                d = std::min(d, (p - projector->position).length());
            if (const auto* neon = std::get_if<NeonLight>(&light))
                d = std::max(0.0f, d - 0.5f * neon->width);
            if (d < near_distance) {
                near_distance = d;
                near = object;
            }
        });
    return near ? near : around;
}

std::vector<ObjectRef> pick_along(const Scene& scene, Vec2 a, Vec2 b, float reach, const std::string& editing_group) {
    std::vector<ObjectRef> found;
    const auto near = [&](Vec2 p, Vec2 q) {
        return segments_cross(a, b, p, q) || std::min({segment_distance(a, p, q), segment_distance(b, p, q),
                                                       segment_distance(p, a, b), segment_distance(q, a, b)}) < reach;
    };
    const auto consider = [&](const ObjectRef& object, const Curve& curve) {
        const ObjectRef ref = selectable(object, editing_group);
        if (!ref || std::find(found.begin(), found.end(), ref) != found.end()) return;
        bool hit = false;
        for_each_edge(curve, [&](Vec2 p, Vec2 q) { hit = hit || near(p, q); });
        if (hit) found.push_back(ref);
    };
    for_each_placed(scene,
        [&](const ObjectRef& object, const Traced& shape) { consider(object, shape_curve(shape)); },
        [&](const ObjectRef& object, const Light& light) { consider(object, light_curve(light)); });
    return found;
}

std::vector<ObjectRef> pick_in(const Scene& scene, const Bounds& rect, const std::string& editing_group) {
    std::vector<ObjectRef> found;
    const auto consider = [&](const ObjectRef& object, const Curve& curve) {
        const ObjectRef ref = selectable(object, editing_group);
        if (ref && touches(curve, rect) && std::find(found.begin(), found.end(), ref) == found.end())
            found.push_back(ref);
    };
    for_each_placed(scene,
        [&](const ObjectRef& object, const Traced& shape) { consider(object, shape_curve(shape)); },
        [&](const ObjectRef& object, const Light& light) { consider(object, light_curve(light)); });
    return found;
}

// ─── Bounds ─────────────────────────────────────────────────────────────

std::optional<Bounds> object_bounds(const Scene& scene, const ObjectRef& ref) {
    std::optional<Bounds> all;
    const bool whole_group = ref.kind == ObjectRef::Group;
    const auto mine = [&](const ObjectRef& object) { return whole_group ? object.group == ref.id : object == ref; };
    for_each_placed(scene,
        [&](const ObjectRef& object, const Traced& shape) { if (mine(object)) grow(all, bounds(shape_curve(shape))); },
        [&](const ObjectRef& object, const Light& light) { if (mine(object)) grow(all, bounds(light_curve(light))); });
    return all;
}

std::optional<Bounds> selection_bounds(const Scene& scene, const Selection& selection) {
    std::optional<Bounds> all;
    for (const ObjectRef& ref : selection.items) grow(all, object_bounds(scene, ref));
    return all;
}

Bounds scene_bounds(const Scene& scene) {
    std::optional<Bounds> all;
    for_each_placed(scene,
        [&](const ObjectRef&, const Traced& shape) { grow(all, bounds(shape_curve(shape))); },
        [&](const ObjectRef&, const Light& light) { grow(all, bounds(light_curve(light))); });
    return all.value_or(Bounds{{-1, -1}, {1, 1}});
}

Bounds camera_bounds(const Shot& shot) {
    // The fallback is the renderer's own (RenderSession::render_shot), so that the frame is the one it renders.
    return shot.camera.resolve(shot.canvas.aspect(), compute_bounds(shot.scene));
}

Bounds frame_bounds(const Shot& shot) {
    const Bounds camera = camera_bounds(shot);
    const ViewportXform fit = viewport_xform(camera, shot.canvas.width, shot.canvas.height);
    const Vec2 origin = camera.min - Vec2{fit.offset_x, fit.offset_y} / fit.scale;
    return {origin, origin + Vec2{(float)shot.canvas.width, (float)shot.canvas.height} / fit.scale};
}
