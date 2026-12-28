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

// Both are proved of every bar, all along the outline as it is traced and in single precision, and so
// is that it nowhere meets itself.
// How far the outline may be from half a thickness from the line, as a share of the thickness.
inline constexpr float kTubeTolerance = 1e-4f;
// How far its direction may be from that of the line beside it, in radians; about a corner that turns
// by less than 0.1, a tenth of that turn.
inline constexpr float kTubeTurnTolerance = 1e-3f;

// The surfaces of a bar's two sides where they are not its material's own (PathVertex): on the left and
// on the right as one goes along the line. A closed line goes counter-clockwise, so that its left is
// the side of the hole. Round an end the one side's gives way to the material's own, and that to the other's.
struct TubeSurfaces {
    std::string left, right;
};

// `line` is any shape: what counts is the line it is traced as. The path has its id and material, but
// not its surfaces.
// Nothing, and why in `error`, where there is no such bar: the line bends tighter than half the
// thickness, comes within a thickness of itself, or is too short beside a corner; or floats are too
// coarse, where it lies, for the two tolerances above.
std::optional<Path> tube(const Shape& line, float thickness, const TubeSurfaces& surfaces = {}, std::string* error = nullptr);
