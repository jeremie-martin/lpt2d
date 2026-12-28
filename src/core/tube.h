#pragma once

// A bar of constant thickness along a line, as one closed path.
//
// The bar is every point within half the thickness of the line, so its outline is the points
// at exactly that distance: two sides that run beside the line, a half circle about each end, and
// about a corner of the line an arc on the outside and one point on the inside, where the two
// sides meet. The sides of a curve are not conic arcs, which is what a path is traced as: they
// are fitted by as many as it takes to be within kTubeTolerance, each starting in the direction
// the one before it ends in, so where the line is smooth so is the bar. The side of a circular
// arc is a circular arc, and is one exactly.
//
// Along a closed line the bar is a ring. It is one path all the same: round the outside, across to
// the inside, round it the other way, and back across the same cut, which is no surface
// (trace_outline).

#include "scene.h"

#include <optional>
#include <string>

// How far the outline may be from half a thickness from the line, as a share of the thickness.
inline constexpr float kTubeTolerance = 1e-4f;
// How far its direction may be from that of the line beside it, in radians.
inline constexpr float kTubeTurnTolerance = 1e-3f;

// `line` is any shape: what counts is the line it is traced as. The path has its id and material.
// Nothing, and why in `error`, where there is no such bar: the line bends tighter than half the
// thickness, or comes within a thickness of itself.
std::optional<Path> tube(const Shape& line, float thickness, std::string* error = nullptr);
