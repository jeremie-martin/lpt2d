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

// ─── Primitive bounds ─────────────────────────────────────────────

Bounds shape_bounds(const Shape& s);
Bounds light_bounds(const Light& l);

// ─── Scene bounds ─────────────────────────────────────────────────

// Of all that is traced and all lights. Auto-fit uses a two-unit square for an empty scene or a single point.
Bounds compute_bounds(const Scene& scene, float padding = 0.05f);

// ─── Transform helpers ───────────────────────────────────────────

// A shape moved into the same kind of shape, for taking it out of a group: exact when the
// scale is even (mirrored or not) and for an ellipse always. Under an uneven scale a circle
// stays a circle and an arc an arc, of the area's scale, and a path keeps its corners; what is
// traced for a shape inside a group is `trace_shape`, which is exact.
Shape transform_shape(const Shape& s, const Transform2D& t);
Light transform_light(const Light& l, const Transform2D& t);

// ─── Interior ────────────────────────────────────────────────────

// Whether `p` lies inside what closed contours enclose together (even-odd rule), and how much
// that is, a hole's contour running the other way than the one around it.
bool contours_contain(const std::vector<std::vector<Vec2>>& contours, Vec2 p);
float contours_area(const std::vector<std::vector<Vec2>>& contours);

// ─── Perimeter ───────────────────────────────────────────────────

float shape_perimeter(const Shape& s);
