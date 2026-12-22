#include "scene_ops.h"

#include "image_analysis.h"
#include "manipulate.h"

#include <algorithm>
#include <map>
#include <variant>

namespace {

void take_new_id(const Scene& scene, Shape& shape) { shape_id(shape) = next_scene_entity_id(scene, shape_type_name(shape)); }
void take_new_id(const Scene& scene, Light& light) { light_id(light) = next_scene_entity_id(scene, light_type_name(light)); }

// A copy of a group can keep none of its ids: they are unique in a scene, members' included.
ObjectRef add_group_copy(Scene& scene, const Group& group) {
    Group copy;
    copy.id = next_scene_entity_id(scene, "group");
    copy.transform = group.transform;
    scene.groups.push_back(std::move(copy));
    for (const Shape& s : group.shapes) add_shape(scene, s, scene.groups.back().id);
    for (const Light& l : group.lights) add_light(scene, l, scene.groups.back().id);
    return {ObjectRef::Group, scene.groups.back().id, {}};
}

Vec2 center(const Bounds& b) { return (b.min + b.max) * 0.5f; }

template <class T>
void spell_out(std::vector<T>& per_vertex, size_t n, T fill) {
    if (per_vertex.size() != n) per_vertex.assign(n, fill);
}

} // namespace

std::string material_named(Scene& scene, std::string_view name, const Material& otherwise) {
    return scene.materials.try_emplace(std::string(name), otherwise).first->first;
}

ObjectRef add_shape(Scene& scene, Shape shape, const std::string& into) {
    take_new_id(scene, shape);
    Group* group = into.empty() ? nullptr : find_group(scene, into);
    ObjectRef ref{ObjectRef::Shape, shape_id(shape), group ? into : std::string{}};
    (group ? group->shapes : scene.shapes).push_back(std::move(shape));
    return ref;
}

ObjectRef add_light(Scene& scene, Light light, const std::string& into) {
    take_new_id(scene, light);
    Group* group = into.empty() ? nullptr : find_group(scene, into);
    ObjectRef ref{ObjectRef::Light, light_id(light), group ? into : std::string{}};
    (group ? group->lights : scene.lights).push_back(std::move(light));
    return ref;
}

void remove_objects(Scene& scene, const Selection& selection) {
    for (const ObjectRef& ref : selection.items) {
        Group* owner = ref.group.empty() ? nullptr : find_group(scene, ref.group);
        if (ref.kind == ObjectRef::Shape)
            std::erase_if(owner ? owner->shapes : scene.shapes, [&](const Shape& s) { return shape_id(s) == ref.id; });
        else if (ref.kind == ObjectRef::Light)
            std::erase_if(owner ? owner->lights : scene.lights, [&](const Light& l) { return light_id(l) == ref.id; });
        else
            std::erase_if(scene.groups, [&](const Group& g) { return g.id == ref.id; });
    }
}

Selection duplicate_objects(Scene& scene, const Selection& selection, Vec2 offset) {
    Selection copies;
    for (const ObjectRef& ref : selection.items) {
        const Vec2 local = to_local_direction(placement(scene, ref), offset);
        if (const Shape* shape = shape_at(scene, ref)) {
            Shape copy = *shape;
            translate(copy, local);
            copies.add(add_shape(scene, std::move(copy), ref.group));
        } else if (const Light* light = light_at(scene, ref)) {
            Light copy = *light;
            translate(copy, local);
            copies.add(add_light(scene, std::move(copy), ref.group));
        } else if (const Group* group = group_at(scene, ref)) {
            Group moved = *group;
            moved.transform.translate = moved.transform.translate + offset;
            copies.add(add_group_copy(scene, moved));
        }
    }
    return copies;
}

std::optional<ObjectRef> group_objects(Scene& scene, const Selection& selection) {
    Selection members;
    for (const ObjectRef& ref : selection.items)
        if (ref.kind != ObjectRef::Group && ref.group.empty() && exists(scene, ref)) members.add(ref);
    if (members.items.size() < 2) return std::nullopt;

    Group group;
    group.id = next_scene_entity_id(scene, "group");
    group.transform.translate = center(*selection_bounds(scene, members));
    for (const ObjectRef& ref : members.items) {
        if (const Shape* shape = shape_at(scene, ref)) {
            group.shapes.push_back(*shape);
            translate(group.shapes.back(), -group.transform.translate);
        } else if (const Light* light = light_at(scene, ref)) {
            group.lights.push_back(*light);
            translate(group.lights.back(), -group.transform.translate);
        }
    }
    remove_objects(scene, members);
    scene.groups.push_back(std::move(group));
    return ObjectRef{ObjectRef::Group, scene.groups.back().id, {}};
}

Selection ungroup_objects(Scene& scene, const Selection& selection) {
    Selection freed, groups;
    for (const ObjectRef& ref : selection.items) {
        const Group* group = group_at(scene, ref);
        if (!group) continue;
        // Members keep their ids, which were unique in the scene already.
        for (const Shape& s : group->shapes) {
            freed.add({ObjectRef::Shape, shape_id(s), {}});
            scene.shapes.push_back(transform_shape(s, group->transform));
        }
        for (const Light& l : group->lights) {
            freed.add({ObjectRef::Light, light_id(l), {}});
            scene.lights.push_back(transform_light(l, group->transform));
        }
        groups.add(ref);
    }
    remove_objects(scene, groups);
    return freed;
}

Clipboard copy_objects(const Scene& scene, const Selection& selection) {
    Clipboard clip;
    const auto keep_material = [&](const Shape& shape) {
        const std::string& id = shape_material_id(shape);
        if (const Material* m = find_material(scene, id)) clip.materials[id] = *m;
    };
    for (const ObjectRef& ref : selection.items) {
        const Transform2D t = placement(scene, ref);
        if (const Shape* shape = shape_at(scene, ref)) {
            clip.shapes.push_back(transform_shape(*shape, t));
            keep_material(*shape);
        } else if (const Light* light = light_at(scene, ref)) {
            clip.lights.push_back(transform_light(*light, t));
        } else if (const Group* group = group_at(scene, ref)) {
            clip.groups.push_back(*group);
            for (const Shape& s : group->shapes) keep_material(s);
        }
    }
    if (const auto all = selection_bounds(scene, selection)) clip.center = center(*all);
    return clip;
}

Selection paste_objects(Scene& scene, const Clipboard& clip, Vec2 at) {
    // The name each copied material goes by in this scene.
    std::map<std::string, std::string> name_here;
    for (const auto& [id, material] : clip.materials) {
        const Material* mine = find_material(scene, id);
        const std::string name = !mine || *mine == material ? id : next_scene_material_id(scene, id);
        scene.materials.try_emplace(name, material);
        name_here[id] = name;
    }
    const auto rebind = [&](Shape& shape) {
        if (const auto it = name_here.find(shape_material_id(shape)); it != name_here.end())
            shape_material_id(shape) = it->second;
    };

    Selection pasted;
    const Vec2 offset = at - clip.center;
    for (Shape shape : clip.shapes) {
        rebind(shape);
        translate(shape, offset);
        pasted.add(add_shape(scene, std::move(shape)));
    }
    for (Light light : clip.lights) {
        translate(light, offset);
        pasted.add(add_light(scene, std::move(light)));
    }
    for (Group group : clip.groups) {
        for (Shape& shape : group.shapes) rebind(shape);
        group.transform.translate = group.transform.translate + offset;
        pasted.add(add_group_copy(scene, group));
    }
    return pasted;
}

// ─── Polygon vertices ───────────────────────────────────────────────────

void insert_vertex(Polygon& p, int after) {
    const int n = (int)p.vertices.size();
    if (after < 0 || after >= n) return;
    const Vec2 middle = (p.vertices[after] + p.vertices[(after + 1) % n]) * 0.5f;
    p.vertices.insert(p.vertices.begin() + after + 1, middle);
    if (!p.corner_radii.empty()) p.corner_radii.insert(p.corner_radii.begin() + after + 1, 0.0f);
    if (!p.join_modes.empty()) p.join_modes.insert(p.join_modes.begin() + after + 1, PolygonJoinMode::Auto);
}

void remove_vertex(Polygon& p, int index) {
    if (index < 0 || index >= (int)p.vertices.size() || p.vertices.size() <= 3) return;
    p.vertices.erase(p.vertices.begin() + index);
    if (!p.corner_radii.empty()) p.corner_radii.erase(p.corner_radii.begin() + index);
    if (!p.join_modes.empty()) p.join_modes.erase(p.join_modes.begin() + index);
}

void set_corner_radius(Polygon& p, int index, float radius) {
    if (index < 0 || index >= (int)p.vertices.size()) return;
    spell_out(p.corner_radii, p.vertices.size(), p.corner_radius);
    p.corner_radii[index] = std::max(radius, 0.0f);
}

void set_join_mode(Polygon& p, int index, PolygonJoinMode mode) {
    if (index < 0 || index >= (int)p.vertices.size()) return;
    spell_out(p.join_modes, p.vertices.size(), PolygonJoinMode::Auto);
    p.join_modes[index] = mode;
    if (std::all_of(p.join_modes.begin(), p.join_modes.end(), [](PolygonJoinMode m) { return m == PolygonJoinMode::Auto; }))
        p.join_modes.clear(); // all auto is what an empty list says
}

// ─── Visibility ─────────────────────────────────────────────────────────

void Visibility::toggle(const std::string& id) {
    if (!hidden.erase(id)) hidden.insert(id);
}

void Visibility::prune(const Scene& scene) {
    std::erase_if(hidden, [&](const std::string& id) {
        return !find_shape(scene, id) && !find_light(scene, id) && !find_group(scene, id);
    });
    if (solo && !light_at(scene, *solo)) solo.reset();
}

Scene visible_scene(const Scene& scene, const Visibility& v) {
    Scene out;
    out.materials = scene.materials;
    if (v.solo)
        for (auto& [id, material] : out.materials) material.emission = 0.0f;
    const auto keep_shapes = [&](const std::vector<Shape>& from, std::vector<Shape>& to) {
        for (const Shape& s : from)
            if (v.shows(shape_id(s))) to.push_back(s);
    };
    const auto keep_lights = [&](const std::vector<Light>& from, std::vector<Light>& to, const std::string& group) {
        for (const Light& l : from)
            if (v.solo ? *v.solo == ObjectRef{ObjectRef::Light, light_id(l), group} : v.shows(light_id(l)))
                to.push_back(l);
    };
    keep_shapes(scene.shapes, out.shapes);
    keep_lights(scene.lights, out.lights, {});
    for (const Group& g : scene.groups) {
        if (!v.shows(g.id)) continue;
        Group kept;
        kept.id = g.id;
        kept.transform = g.transform;
        keep_shapes(g.shapes, kept.shapes);
        keep_lights(g.lights, kept.lights, g.id);
        out.groups.push_back(std::move(kept));
    }
    return out;
}

float fixed_reference(float accumulated_max, const Bounds& camera, int width, int height,
                      int64_t rays_traced, int64_t rays_of_frame) {
    if (rays_traced <= 0) return 0.0f;
    const float pixels_per_unit = viewport_xform(camera, width, height).scale;
    return accumulated_max * pixels_per_unit * (float)((double)rays_of_frame / (double)rays_traced);
}
