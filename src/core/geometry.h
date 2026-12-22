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
float point_arc_distance(Vec2 p, const Arc& arc);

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

// ─── Scene diagnostics ───────────────────────────────────────────

std::vector<std::string> diagnose_scene(const Scene& scene);

// ─── Transform helpers ───────────────────────────────────────────

Shape transform_shape(const Shape& s, const Transform2D& t);
Light transform_light(const Light& l, const Transform2D& t);

// ─── Centroid ────────────────────────────────────────────────────

Vec2 shape_centroid(const Shape& s);
Vec2 light_centroid(const Light& l);

// ─── Interior ────────────────────────────────────────────────────

// The boundary of a shape that encloses an area, as it is traced, as a closed
// polyline; empty for shapes that do not (segments, arcs, single curves, open paths).
std::vector<Vec2> shape_outline(const Shape& s);
// Whether `p` lies inside the area a closed outline encloses (even-odd rule).
bool outline_contains(const std::vector<Vec2>& outline, Vec2 p);
float outline_area(const std::vector<Vec2>& outline);

// ─── Perimeter ───────────────────────────────────────────────────

float shape_perimeter(const Shape& s);
