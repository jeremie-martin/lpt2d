#pragma once

// Where the outlines of a scene's shapes run along one another.
//
// Two bodies that touch share a stretch of outline, and a ray that arrives there meets one
// interface, not two. The outlines are cut where the stretch begins and ends, so that the part
// they share is a piece of each of them, and of those one is traced for all (trace.comp,
// "Contacts"). Which stretches are shared is settled here, once for a scene and before any ray:
// the tracer compares no distances.

#include "outline.h"

#include <cstdint>
#include <vector>

// A piece of one of the shapes; of a circle or an ellipse, which has no pieces, the whole of it.
struct TouchingPiece {
    uint32_t shape = 0, piece = 0;
    bool reversed = false; // runs the other way than the first of its contact
};

// The pieces that lie on one another, two at least.
using Contact = std::vector<TouchingPiece>;

// Make one point of the ends of pieces of different shapes that are one to rounding, cut the outlines where a stretch
// two of them share begins or ends, and return the stretches. A circle or an ellipse that part of
// an outline runs along becomes an outline itself. Shapes that share nothing are left as they are
// but for ends made one.
//
// Points are one point, and lines one line, when they are no further apart than the rounding of
// floats of the two shapes' own coordinates leaves points that were meant to be: some 1e-6 of the
// largest of them. What else is in the scene has no part in it. This is between shapes only. A shape has the points and the lines its path says, and a slit in it is one
// however narrow.
std::vector<Contact> find_contacts(std::vector<Traced>& shapes);
