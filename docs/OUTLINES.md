# Outlines

What a shape is traced as, and what happens where its pieces meet. The code is
`src/core/outline.*` (building outlines) and the "Outlines" part of
`src/shaders/trace.comp` (meeting them with a ray).

## One Kind Of Piece

A circle and an ellipse are traced as themselves. Every other shape (segment,
arc, curve, polygon, path) is an **outline**: a chain of pieces, each either
straight or an arc of a conic, in which each piece starts at the very point
where the one before it ends.

A conic arc is a rational quadratic Bezier curve: it runs from `p0` to `p2`,
leaves `p0` towards `p1`, arrives at `p2` from `p1`, and the weight `w` on `p1`
says which conic. Weight 1 is the ordinary quadratic Bezier curve of a path (a
parabola); the sine of half the angle at `p1`, with `p1` equally far from both
ends, is an exact circular arc. So a rounded corner, an `Arc` and a curve of a
`Path` are the same piece, and so is the cut of a smooth corner.

`_lpt2d.trace_outline(shape)` returns the pieces of any shape.

## Polygon Corners

| Field | Effect |
|---|---|
| `corner_radius` | Every corner is cut by a circular arc of this radius that touches both edges |
| `corner_radii` | The same per vertex, in place of `corner_radius` |
| `join_modes` | `auto`, `sharp` or `smooth` per vertex; all `auto` when empty |
| `smooth_angle` | An `auto` corner is smooth when its edges turn by no more than this (radians); 0 = never |

- A **sharp** corner is the vertex itself.
- A **rounded** corner (radius > 0) is cut where a circle of that radius
  touches both edges, or by the largest circle that reaches no further than
  half way along the shorter edge. Corners that point inwards are rounded like
  those that point outwards.
- A **smooth** corner is cut from the middle of one edge to the middle of the
  next by the conic that touches both there. A polygon whose corners are all
  smooth has no straight part left: it is one curve, and a regular one is
  exactly its inscribed circle. Between two sharp corners, smooth corners
  placed where the tangents of a circle's equal parts meet give that circle
  exactly: `builders.thick_arc` and the lens builders make their curved sides
  this way, so a ring sector or a lens is one closed polygon.

All three are geometry. What rays hit, the fill, the perimeter and the light
of an emissive shape all follow the same outline; there are no shading normals
that differ from the surface.

## Where Pieces Meet

Whether a ray's line crosses a piece is decided by which side of the line the
piece's end points lie on. Two pieces that meet share an end point bit for
bit, so they agree about it: a ray through a joint crosses exactly one of
them. There is no gap to slip through, no overlap to hit twice, and no
tolerance.

A ray that has just left a piece starts on it. Rounding can put its origin a
hair to either side of the neighbouring piece, so nothing is concluded from
where the origin fell: the sides of the ray's line on which the left piece's
ends lie follow from the ray having crossed that piece, and whether a
neighbour is met ahead or behind follows from the directions of the two
pieces at the joint when rounding leaves it open.

Ends of pieces of *different* shapes that land within rounding of each other
(the two arcs of a lens, say) are made the same point when the scene is
uploaded, and are then treated as a joint like any other.

`tests/test_optics.py` holds the checks: a lamp inside closed mirrors of every
kind loses no ray in six million bounces; smooth regular polygons and rounded
corners are circles to float precision.

## Shining Surfaces

A shape whose material has `emission > 0` shines from its outline itself:
every point of it equally (power `emission` per unit length), in proportion to
the cosine of the angle to the normal (Lambert), to the outside of a closed
shape and to both sides of an open one. Its rays start on the surface and
leave it like any ray that has just been there.
