#pragma once

#include <optional>
#include <string>
#include <vector>

#include "scene.h"

// ─── Arc geometry helpers ─────────────────────────────────────────

float normalize_angle(float angle);
float clamp_arc_sweep(float sweep);
// The point at an angle from +x, which is a double so that a small step from a large one is not lost.
Vec2 arc_point(const Arc& arc, double angle);
Vec2 arc_mid_point(const Arc& arc);

// ─── Primitive bounds ─────────────────────────────────────────────

Bounds shape_bounds(const Shape& s);
Bounds light_bounds(const Light& l);

// ─── Scene bounds ─────────────────────────────────────────────────

// Of all that is traced and all lights. Auto-fit uses a two-unit square for an empty scene or a single point.
Bounds compute_bounds(const Scene& scene, float padding = 0.05f);
// What a shot's camera frames: its own bounds, or the scene's if it gives none.
Bounds camera_bounds(const Shot& shot);

// ─── Transform helpers ───────────────────────────────────────────

// A shape moved into the same kind of shape, for taking it out of a group: exact when the
// scale is even (mirrored or not) and for an ellipse always. Under an uneven scale a circle
// stays a circle and an arc an arc, of the area's scale, and a path keeps its corners; what is
// traced for a shape inside a group is `trace_shape`, which is exact.
Shape transform_shape(const Shape& s, const Transform2D& t);
Light transform_light(const Light& l, const Transform2D& t);

// ─── Interior ────────────────────────────────────────────────────

// Whether `p` lies inside what closed contours enclose together (even-odd rule).
bool contours_contain(const std::vector<std::vector<Vec2>>& contours, Vec2 p);

// ─── Perimeter ───────────────────────────────────────────────────

float shape_perimeter(const Shape& s);
