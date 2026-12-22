#pragma once

// Edits of a scene that involve more than one field: adding, removing,
// copying and grouping objects, and what of a scene is shown while objects
// are hidden.

#include "objects.h"

#include <optional>
#include <set>
#include <string>
#include <string_view>

// The id of the library material called `name`, added as `otherwise` if the scene has none.
std::string material_named(Scene& scene, std::string_view name, const Material& otherwise);

// Add an object under a new id: at top level, or to the group `into`.
ObjectRef add_shape(Scene& scene, Shape shape, const std::string& into = {});
ObjectRef add_light(Scene& scene, Light light, const std::string& into = {});

void remove_objects(Scene& scene, const Selection& selection);
// Copies of the selected objects, shifted by `offset`; returns the copies.
Selection duplicate_objects(Scene& scene, const Selection& selection, Vec2 offset);

// Gather the selected top-level shapes and lights (two or more) into a new
// group whose origin is the middle of their bounds.
std::optional<ObjectRef> group_objects(Scene& scene, const Selection& selection);
// Dissolve the selected groups: their members stay where they are, at top level.
Selection ungroup_objects(Scene& scene, const Selection& selection);

struct Clipboard {
    std::vector<Shape> shapes;
    std::vector<Light> lights;
    std::vector<Group> groups;
    MaterialMap materials; // those the shapes are bound to
    Vec2 center;           // of what was copied, in world space

    bool empty() const { return shapes.empty() && lights.empty() && groups.empty(); }
};

// Members of a group are copied as top-level objects, where they are in the world.
Clipboard copy_objects(const Scene& scene, const Selection& selection);
// Paste at top level, centred on `at`. A material the scene lacks is added;
// one it has under the same name but with other values is added under a new name.
Selection paste_objects(Scene& scene, const Clipboard& clipboard, Vec2 at);

// Polygon vertices carry `corner_radii` and `join_modes` entries; these keep them in step.
void insert_vertex(Polygon& polygon, int after);
void remove_vertex(Polygon& polygon, int index);
// Give vertex `index` its own radius or join mode, spelling out the per-vertex list if there is none yet.
void set_corner_radius(Polygon& polygon, int index, float radius);
void set_join_mode(Polygon& polygon, int index, PolygonJoinMode mode);

// What the preview leaves out. Never saved: the document is rendered whole by the CLI and on export.
struct Visibility {
    std::set<std::string> hidden;   // ids of shapes, lights and groups
    std::optional<ObjectRef> solo;  // the only light left on

    bool filters() const { return !hidden.empty() || solo.has_value(); }
    bool shows(const std::string& id) const { return !hidden.contains(id); }
    void toggle(const std::string& id);
    void prune(const Scene& scene);
};

// The scene without what is hidden. With a solo light, no other light and no surface emits.
Scene visible_scene(const Scene& scene, const Visibility& visibility);

// The `normalize_ref` at which NormalizeMode::Fixed shows a finished frame as
// NormalizeMode::Max does. `accumulated_max` is the largest value in the
// accumulation buffer (Renderer::compute_current_max, RenderResult::max_hdr)
// after `rays_traced` rays in a `width` x `height` image of `camera`. Fixed
// divides its reference by the image's pixels per world unit, and what has
// accumulated grows with the rays traced.
float fixed_reference(float accumulated_max, const Bounds& camera, int width, int height,
                      int64_t rays_traced, int64_t rays_of_frame);
