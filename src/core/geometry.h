#pragma once

#include <optional>
#include <string>
#include <vector>

#include "scene.h"

// ─── Arc geometry helpers ─────────────────────────────────────────

float normalize_angle(float angle);
float clamp_arc_sweep(float sweep);
float arc_end_angle(const Arc& arc);
float arc_mid_angle(const Arc& arc);
Vec2 arc_point(const Arc& arc, float angle);
Vec2 arc_start_point(const Arc& arc);
Vec2 arc_end_point(const Arc& arc);
Vec2 arc_mid_point(const Arc& arc);
bool angle_in_arc(float angle, const Arc& arc);
Bounds arc_bounds(const Arc& arc);

// ─── Polygon fill ───────────────────────────────────────────────

// The polygon as it is traced (outline.h), its curved corners as `arc_segments` points each.
std::vector<Vec2> polygon_fill_boundary(const Polygon& poly, int arc_segments = 8);
std::vector<uint32_t> triangulate_simple_polygon(const std::vector<Vec2>& vertices);

// ─── Path fitting ──────────────────────────────────────────────

Path fit_path_from_samples(const std::vector<Vec2>& samples, std::string material_id, bool closed = false);

// ─── Primitive bounds ─────────────────────────────────────────────

Bounds shape_bounds(const Shape& s);
Bounds light_bounds(const Light& l);

// ─── Scene bounds ─────────────────────────────────────────────────

Bounds compute_bounds(const Scene& scene, float padding = 0.05f);

// ─── Transform helpers ───────────────────────────────────────────

Shape transform_shape(const Shape& s, const Transform2D& t);
Light transform_light(const Light& l, const Transform2D& t);

// ─── Interior ────────────────────────────────────────────────────

// The boundary of a shape that encloses an area, as it is traced, as a closed
// polyline; empty for shapes that do not (segments, arcs, single curves, open paths).
std::vector<Vec2> shape_outline(const Shape& s);
// Whether `p` lies inside the area a closed outline encloses (even-odd rule).
bool outline_contains(const std::vector<Vec2>& outline, Vec2 p);
float outline_area(const std::vector<Vec2>& outline);

// ─── Media ───────────────────────────────────────────────────────

// How many media a ray can be inside at once (MEDIA in trace.comp). Deeper than
// that the tracer forgets the outermost one, and from where the ray leaves the
// others it is traced as if it were in empty space, then as if it were in that
// medium for the rest of its path.
inline constexpr int kMaxMediaNesting = 8;

// A point where more than `limit` closed shapes of a material that bounds a
// medium overlap, if there is one. Shapes are taken as shape_outline gives
// them. Media bounded by open primitives (a lens of two arcs, a prism of
// three segments) are not counted.
std::optional<Vec2> media_nested_deeper_than(const Scene& scene, int limit = kMaxMediaNesting);

// ─── Perimeter ───────────────────────────────────────────────────

float shape_perimeter(const Shape& s);
