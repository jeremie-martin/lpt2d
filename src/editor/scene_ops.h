#pragma once

// Edits of a scene that involve more than one field: adding, removing,
// copying and grouping objects, and what of a scene is shown while objects
// are hidden.

#include "objects.h"
#include "sources.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>

// The id of the library material called `name`, added as `otherwise` if the scene has none.
std::string material_named(Scene& scene, std::string_view name, const Material& otherwise);

// The material field applies to every selected body. Coatings and edges are edited separately.
struct BodyMaterials {
    int count = 0;
    std::string common; // empty when mixed
    bool open = false, coated = false;
    std::map<std::string, bool> worn; // library order, true if also used as a coating or edge
    void include(const Shape& shape);
    const char* conflict(MaterialKind kind) const;
};

// With `only`, check a change of kind on the bodies using that material. Surface uses do not constrain its kind.
BodyMaterials body_materials(const Scene& scene, const Selection& selection, std::string_view only = {});
// All or none. Leave coatings and edges intact, including when the new body would invalidate them.
bool assign_material(Scene& scene, const Selection& selection, const std::string& material);

// N / Shift+N step each selected shape through the materials it can use.
void cycle_materials(Scene& scene, const Selection& selection, int step);

// Replace all uses on selected shapes, including coatings and edges. Return the copy's id,
// or the original id if the selection had no use for it.
std::string separate_material(Scene& scene, const Selection& selection, std::string material);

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

// Path vertices. A path stays one the loader accepts: `settle` opens a path too short to be
// closed and makes the two ends of an open one sharp.
void settle(Path& path);
void insert_vertex(Path& path, int after); // half way to the next
bool can_remove_vertex(const Path& path, const PathContours& boundary, int index, size_t count);
void remove_vertex(Path& path, int index); // unless that leaves too few
void set_corner(Path& path, int index, float radius, bool smooth);

// What the preview leaves out. Never saved: the document is rendered whole by the CLI and on export.
struct Visibility {
    std::set<std::string> hidden;   // ids of shapes, lights and groups
    std::optional<Source> solo;     // the only source left on

    bool filters() const { return !hidden.empty() || solo.has_value(); }
    bool shows(const std::string& id) const { return !hidden.contains(id); }
    void toggle(const std::string& id);
    void prune(const Scene& scene);
};

// Do any of these shapes reach the shot's frame, and can the preview show them there?
enum class FramePresence { Outside, Hidden, Shown };
FramePresence in_frame(const Scene& scene, const Selection& shapes, const Bounds& frame, const Visibility& visibility);

// The scene without what is hidden. With a solo source, no other gives light, nor shows the fill of a lamp.
Scene visible_scene(const Scene& scene, const Visibility& visibility);
