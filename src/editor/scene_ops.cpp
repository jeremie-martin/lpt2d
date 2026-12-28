#include "scene_ops.h"

#include "manipulate.h"

#include <algorithm>
#include <iterator>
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

} // namespace

std::string material_named(Scene& scene, std::string_view name, const Material& otherwise) {
    return scene.materials.try_emplace(std::string(name), otherwise).first->first;
}

const char* BodyMaterials::conflict(MaterialKind kind) const {
    if (open && kind == MaterialKind::Glass) return "Glass needs a closed shape.";
    if (coated && kind != MaterialKind::Glass) return "Only glass can have a coating or edge material.";
    return nullptr;
}

BodyMaterials body_materials(const Scene& scene, const Selection& selection, std::string_view only) {
    BodyMaterials bodies;
    for_each_selected_shape(scene, selection, [&](const Shape& shape) {
        const auto& id = shape_material_id(shape);
        if (!only.empty() && id != only) return;
        if (bodies.count++ == 0) bodies.common = id;
        else if (bodies.common != id) bodies.common.clear();
        bodies.open |= !shape_is_closed(shape);
        for_each_material_id(shape, [&](const std::string& surface) {
            if (&surface == &id) return;
            bodies.coated = true;
            if (std::find(bodies.surfaces.begin(), bodies.surfaces.end(), surface) == bodies.surfaces.end())
                bodies.surfaces.push_back(surface);
        });
    });
    std::erase(bodies.surfaces, bodies.common);
    return bodies;
}

bool assign_material(Scene& scene, const Selection& selection, const std::string& material) {
    const Material* m = find_material(scene, material);
    const BodyMaterials bodies = body_materials(scene, selection);
    if (!m || !bodies.count || bodies.conflict(m->kind)) return false;
    for_each_selected_shape(scene, selection, [&](Shape& shape) { shape_material_id(shape) = material; });
    return true;
}

void cycle_materials(Scene& scene, const Selection& selection, int step) {
    const MaterialMap& library = scene.materials;
    if (library.empty()) return;
    for (const ObjectRef& ref : selection.items)
        if (Shape* shape = shape_at(scene, ref)) {
            const BodyMaterials body = body_materials(scene, {{ref}});
            auto it = library.find(shape_material_id(*shape));
            for (size_t i = 0; i < library.size(); ++i) {
                if (it == library.end()) it = library.begin();
                else if (step > 0) it = std::next(it) == library.end() ? library.begin() : std::next(it);
                else it = it == library.begin() ? std::prev(library.end()) : std::prev(it);
                if (body.conflict(it->second.kind)) continue;
                shape_material_id(*shape) = it->first;
                break;
            }
        }
}

std::string separate_material(Scene& scene, const Selection& selection, std::string material) {
    const Material* original = find_material(scene, material);
    if (!original) return material;
    std::string copy;
    const auto give = [&](Shape& shape) {
        for_each_material_id(shape, [&](std::string& id) {
            if (id != material) return;
            if (copy.empty()) {
                copy = next_scene_material_id(scene, material);
                scene.materials.emplace(copy, *original);
            }
            id = copy;
        });
    };
    for_each_selected_shape(scene, selection, give);
    return copy.empty() ? material : copy;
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
        for_each_material_id(shape, [&](const std::string& id) {
            if (const Material* m = find_material(scene, id)) clip.materials[id] = *m;
        });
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
        for_each_material_id(shape, [&](std::string& id) {
            if (const auto it = name_here.find(id); it != name_here.end()) id = it->second;
        });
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

// ─── Path vertices ──────────────────────────────────────────────────────

void settle(Path& p) {
    if (p.vertices.size() < 3) p.closed = false;
    if (!p.closed && !p.vertices.empty()) {
        p.vertices.front().radius = p.vertices.back().radius = 0.0f;
        p.vertices.front().smooth = p.vertices.back().smooth = false;
    }
}

void insert_vertex(Path& p, int after) {
    const int n = (int)p.vertices.size();
    if (after < 0 || after >= n || (!p.closed && after == n - 1)) return;
    if (PathContours(p).joined[after] != after) return;
    const Vec2 middle = (p.vertices[after].at + p.vertices[(after + 1) % n].at) * 0.5f;
    // The edge is two now, both with its surface.
    PathVertex between{middle};
    between.surface_id = p.vertices[after].surface_id;
    p.vertices.insert(p.vertices.begin() + after + 1, std::move(between));
}

bool can_remove_vertex(const Path& p, const PathContours& boundary, int index, size_t count) {
    if (!p.closed) return count > 2;
    const int n = (int)p.vertices.size(), prev = (index + n - 1) % n;
    return count > 3 && boundary.joined[index] == index && boundary.joined[prev] == prev;
}

void remove_vertex(Path& p, int index) {
    const PathContours boundary(p);
    const auto loop = std::find_if(boundary.contours.begin(), boundary.contours.end(), [&](const auto& contour) {
        return std::find(contour.begin(), contour.end(), index) != contour.end();
    });
    if (loop == boundary.contours.end() || !can_remove_vertex(p, boundary, index, loop->size())) return;
    p.vertices.erase(p.vertices.begin() + index);
    settle(p);
}

void set_corner(Path& p, int index, float radius, bool smooth) {
    if (index < 0 || index >= (int)p.vertices.size()) return;
    p.vertices[index].smooth = smooth;
    p.vertices[index].radius = smooth ? 0.0f : std::max(radius, 0.0f);
    settle(p);
}

// ─── Visibility ─────────────────────────────────────────────────────────

void Visibility::toggle(const std::string& id) {
    if (!hidden.erase(id)) hidden.insert(id);
}

void Visibility::prune(const Scene& scene) {
    std::erase_if(hidden, [&](const std::string& id) {
        return !find_shape(scene, id) && !find_light(scene, id) && !find_group(scene, id);
    });
    if (solo && !exists(scene, *solo)) solo.reset();
}

FramePresence in_frame(const Scene& scene, const Selection& shapes, const Bounds& frame, const Visibility& visibility) {
    FramePresence result = FramePresence::Outside;
    for (const ObjectRef& ref : shapes.items) {
        const Shape* shape = shape_at(scene, ref);
        if (!shape) continue;
        const Curve curve = shape_curve(trace_shape(*shape, placement(scene, ref)));
        // A closed body can cover the frame without any of its outline crossing it.
        if (!touches(curve, frame) && !encloses(curve, frame.min)) continue;
        if (visibility.shows(ref.id) && visibility.shows(ref.group)) return FramePresence::Shown;
        result = FramePresence::Hidden;
    }
    return result;
}

Scene visible_scene(const Scene& scene, const Visibility& v) {
    Scene out;
    out.materials = scene.materials;
    // One source alone is that one and nothing else that shines, nor the painted core of a lamp that is out.
    if (v.solo)
        for (auto& [id, material] : out.materials)
            if (material.emission > 0.0f && !(v.solo->kind == Source::Surface && v.solo->material == id)) material.emission = material.fill = 0.0f;
    if (!v.solo || v.solo->kind == Source::Sky) out.sky = scene.sky;
    const auto keep_shapes = [&](const std::vector<Shape>& from, std::vector<Shape>& to) {
        for (const Shape& s : from)
            if (v.shows(shape_id(s))) to.push_back(s);
    };
    const auto keep_lights = [&](const std::vector<Light>& from, std::vector<Light>& to, const std::string& group) {
        for (const Light& l : from)
            if (v.solo ? *v.solo == Source{Source::Lamp, {ObjectRef::Light, light_id(l), group}, {}} : v.shows(light_id(l)))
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
