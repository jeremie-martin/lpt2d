#pragma once

// The objects of a scene as the editor addresses them, and their geometry as
// it is traced: what is drawn over the image, picked, measured and snapped to
// is the outline the tracer meets (outline.h), in world space.

#include "geometry.h"
#include "outline.h"
#include "scene.h"

#include <optional>
#include <string>
#include <vector>

struct ObjectRef {
    enum Kind { Shape, Light, Group } kind = Shape;
    std::string id;
    std::string group; // the group a shape or light is a member of; empty at top level

    bool operator==(const ObjectRef&) const = default;
    explicit operator bool() const { return !id.empty(); }
};

Shape* shape_at(Scene& scene, const ObjectRef& ref);
const Shape* shape_at(const Scene& scene, const ObjectRef& ref);
Light* light_at(Scene& scene, const ObjectRef& ref);
const Light* light_at(const Scene& scene, const ObjectRef& ref);
Group* group_at(Scene& scene, const ObjectRef& ref);
const Group* group_at(const Scene& scene, const ObjectRef& ref);
bool exists(const Scene& scene, const ObjectRef& ref);

// Local-to-world transform of an object: its group's for a member, identity otherwise.
Transform2D placement(const Scene& scene, const ObjectRef& ref);
Vec2 to_local(const Transform2D& t, Vec2 world_point);
Vec2 to_local_direction(const Transform2D& t, Vec2 world_vector);

// The selected objects. The last is the active one, which the Properties panel edits.
struct Selection {
    std::vector<ObjectRef> items;

    bool empty() const { return items.empty(); }
    bool contains(const ObjectRef& ref) const;
    bool includes(const ObjectRef& ref) const; // directly or through its group
    std::string common_group() const; // empty for top-level or cross-group selections
    const ObjectRef* active() const { return items.empty() ? nullptr : &items.back(); }
    void clear() { items.clear(); }
    void set(const ObjectRef& ref) { items.assign(1, ref); }
    void add(const ObjectRef& ref); // selects it, or makes it the active one if it already is
    void remove(const ObjectRef& ref);
    // A click on `ref`: alone it becomes the selection (or the active object of
    // the selection it is part of); `additive` adds or removes it.
    void click(const ObjectRef& ref, bool additive);
    // Forget objects that are no longer in the scene.
    void prune(const Scene& scene);
};

// Members of a selected group are included once.
template <class SceneType, class Fn>
void for_each_selected_shape(SceneType& scene, const Selection& selection, Fn&& fn) {
    for (const ObjectRef& ref : selection.items) {
        if (!ref.group.empty() && selection.contains({ObjectRef::Group, ref.group, {}})) continue;
        if (auto* shape = shape_at(scene, ref)) fn(*shape);
        else if (auto* group = group_at(scene, ref))
            for (auto& member : group->shapes) fn(member);
    }
}

// A shape or light as a polyline in world space. Curved pieces are sampled
// finely enough that the difference cannot be seen or picked.
struct Curve {
    std::vector<std::vector<Vec2>> contours; // one, but for a shape with holes
    bool closed = false; // the last point of each joins its first, and together they enclose an area
};

// A shape as it is traced (trace_shape), as points.
Curve shape_curve(const Traced& traced);
// A light's emitting geometry, including the centre line of a neon.
Curve light_curve(const Light& world_light);
// For picking and drawing, follow a curve even where stretching changes its corners.
Light placed_light(const Light& light, const Transform2D& placed);

float distance(const Curve& curve, Vec2 p);
bool encloses(const Curve& curve, Vec2 p);
std::optional<Bounds> bounds(const Curve& curve);
bool touches(const Curve& curve, const Bounds& rect);

// Calls `on_shape(ref, traced)` and `on_light(ref, world_light)` for every
// shape and light of the scene, members of groups included, each where its
// group puts it: a shape as it is traced there (trace_shape).
template <class OnShape, class OnLight>
void for_each_placed(const Scene& scene, OnShape&& on_shape, OnLight&& on_light) {
    for (const Shape& s : scene.shapes) on_shape(ObjectRef{ObjectRef::Shape, shape_id(s), {}}, trace_shape(s));
    for (const Light& l : scene.lights) on_light(ObjectRef{ObjectRef::Light, light_id(l), {}}, l);
    for (const Group& g : scene.groups) {
        for (const Shape& s : g.shapes)
            on_shape(ObjectRef{ObjectRef::Shape, shape_id(s), g.id}, trace_shape(s, g.transform));
        for (const Light& l : g.lights)
            on_light(ObjectRef{ObjectRef::Light, light_id(l), g.id}, placed_light(l, g.transform));
    }
}

// What a click on an object selects. At top level (`editing_group` empty) a
// member stands for its group; while a group is being edited only its members
// can be selected. Empty if the object cannot be selected.
ObjectRef selectable(const ObjectRef& object, const std::string& editing_group);

// The object under `p`: the one whose outline passes closest within `reach`,
// otherwise the smallest closed shape that encloses `p`.
// Hover and a material drop need the actual member even when a click selects its group.
ObjectRef pick_member(const Scene& scene, Vec2 p, float reach, const std::string& editing_group = {});
inline ObjectRef pick(const Scene& scene, Vec2 p, float reach, const std::string& editing_group = {}) {
    return selectable(pick_member(scene, p, reach, editing_group), editing_group);
}
// Every selectable object that the stroke from `a` to `b` passes within `reach` of: what a drag
// of the eraser takes. Outlines only: a stroke inside a shape does not touch it.
std::vector<ObjectRef> pick_along(const Scene& scene, Vec2 a, Vec2 b, float reach, const std::string& editing_group = {});
// Every selectable object whose outline touches `rect`.
std::vector<ObjectRef> pick_in(const Scene& scene, const Bounds& rect, const std::string& editing_group = {});

// World-space bounding box of an object's traced geometry (of all members, for a group).
std::optional<Bounds> object_bounds(const Scene& scene, const ObjectRef& ref);
std::optional<Bounds> selection_bounds(const Scene& scene, const Selection& selection);
// Bounding box of everything in the scene; a unit box around the origin if it is empty.
Bounds scene_bounds(const Scene& scene);
// The bounds a shot's camera resolves to, as the renderer is given them.
Bounds camera_bounds(const Shot& shot);
// The world rectangle the rendered frame covers: those bounds fitted to the canvas.
Bounds frame_bounds(const Shot& shot);
