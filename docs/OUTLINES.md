# Outlines

What a shape is traced as, and what happens where its pieces meet. The code is
`src/core/outline.*` (building outlines) and the "Outlines" part of
`src/shaders/trace.comp` (meeting them with a ray).

## One Kind Of Piece

A circle and an ellipse are traced as themselves. Every other shape (segment,
arc, path) is an **outline**: a chain of pieces, each either straight or an
arc of a conic, in which each piece starts at the very point where the one
before it ends.

A conic arc is a rational quadratic Bezier curve: it runs from `p0` to `p2`,
leaves `p0` towards `p1`, arrives at `p2` from `p1`, and the weight `w` on `p1`
says which conic. The sine of half the angle at `p1` is the one used: with
`p1` equally far from both ends it is an exact circular arc, otherwise the arc
of an ellipse. So a rounded corner, an `Arc` and the curve past a smooth vertex
are the same piece.

`_lpt2d.trace_outline(shape)` returns the pieces of any shape.

## Paths And Their Corners

A `Path` is the one shape made of joined lines: an outline through `vertices`,
open or `closed`. A segment's worth of polyline, a polygon, a prism, a lens, a
freehand curve and a waveguide are all paths. A closed path with three
vertices or more has an inside, which glass fills.

Each vertex says how the outline passes it:

| Vertex | Corner |
|---|---|
| `[x, y]` | **sharp**: the outline turns at the vertex |
| `[x, y, radius]` | **rounded**: cut by a circular arc of that radius that touches both edges |
| `[x, y, "smooth"]` | **smooth**: the outline curves past the vertex, touching both edges |

- A **rounded** corner is cut where a circle of its radius touches both edges,
  or by the largest circle that reaches no further than half way along the
  shorter edge. Corners that point inwards are rounded like those that point
  outwards.
- A **smooth** corner is cut by the conic that touches both edges, as far
  along each as the corner at its other end leaves free: all the way to a
  sharp corner or to the end of an open path, up to the arc of a rounded
  corner, and half way to another smooth one. The vertex is then a control
  point, off the outline.
- So smooth vertices in a row are one curve with no straight part, which
  touches the middle of every edge between them: a freehand curve is its
  points, the first and last sharp and the rest smooth. A closed path whose
  vertices are all smooth is one closed curve, and a regular polygon of them
  is exactly its inscribed circle.
- Between two sharp vertices, smooth ones placed where the tangents of a
  circle's equal parts meet give that circle exactly. `builders.thick_arc`
  and the lens builders make their curved sides this way, so a ring sector or
  a lens is one closed path.
- The two ends of an open path are not corners and are always sharp.
- A turn is traced as a curve however slight (down to 1e-5 radians, the rounding
  of the vertices): in a mirror, facets in its place would be stripes in the light.
- A smooth vertex whose two edges are in one line stays smooth: the curve
  there is the straight piece it tends to, and the vertices next to it share
  their edges with it as before. Nothing jumps when the points of a curve
  come into line.

- A closed path that goes along a straight edge and later back along the very
  same one (the same two points, bit for bit) has nothing between the two, and
  both are left out: rays do not meet them, and they do not shine. This is how
  one path has a hole: round the outside, along a cut to the hole, round it
  the other way, and back along the cut. The inside is the ring, for glass, a
  fill, emission, bounds and picking alike, each hole a contour of its own
  (`Outline::contours`). Moving one end of the cut and not its double opens it,
  however little: two points of one shape are never taken for one, as the ends
  of two shapes that differ by rounding are (`join_ends`).

All of this is geometry. What rays hit, the fill, the perimeter and the light
of an emissive shape all follow the same outline; there are no shading normals
that differ from the surface.

## Bars Along A Line

`tube(line, thickness)` (`src/core/tube.*`, `anim.tube`) is every point within
half the thickness of a line, as one closed path. The line is what any shape is
traced as.

- Its outline is within 1e-4 of the thickness of being half the thickness from
  the line, within 1e-3 radians of the line's direction beside it, and nowhere
  meets itself. This is proved, of every bar and all along it, on the outline
  as it is traced, in single precision (`prove` in `tube.cpp`).
- The offset of a conic arc is not a conic, so a side is as many arcs as that
  takes: about ten to a bend. The offset of a circular arc is one, and exact.
- Where the line is smooth, each arc leaves in the direction the one before it
  arrives in, to the rounding of the vertices, so a mirror shows no joint. That
  is 2e-5 radians for a bar 0.1 thick at 1 from the origin; it grows as the
  arcs get shorter and the place farther, and is never above 2e-3.
- At a corner of the line the outside is an arc about it and the inside a sharp
  corner; an open line ends in half circles. About a corner that turns by less
  than 0.1 radians the direction is within a tenth of that turn.
- Along a closed line the bar is a ring, one path with a cut. Two shapes would
  not do: glass has no material that takes glass away, a fill would cover the
  hole, and the inner outline would shine into the bar.
- There is no bar, and it says where, when the line bends on a radius of half
  the thickness or less, comes within a thickness of itself, or is too short
  between two corners. Nor is there one where single precision cannot hold it to
  the tolerance: a bar thinner than some 1/1000 of its distance from the origin,
  or whose inner side turns on a radius smaller than that. A line that crosses itself (an 8) is so refused, and
  one that branches (a T) is two bars: of one glass they are one body, and
  bars that glow show brighter where they overlap, as fills add.

## In A Group

A group's transform is applied to what is traced, not to the fields of the
shape (`trace_shape`). Moved, turned, mirrored or scaled evenly, a shape is
the same shape elsewhere. Scaled unevenly, it is the stretched shape exactly:
a circle becomes an ellipse, and the arcs of an outline (an `Arc`, a rounded
or a smooth corner) become arcs of ellipses, which a conic arc holds without
change to its weight. What is traced, what is filled, the bounds of the scene
and what the editor picks are this one thing.

Taking a shape out of a group (`transform_shape`) gives a shape of the same
kind, which is exact for an even scale and for an ellipse; an arc or a path
taken out of an unevenly scaled group keeps its kind and its corners.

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
(two mirrors that meet in a corner, say) are made the same point when the scene is
uploaded, and are then treated as a joint like any other.

A ray is tried against every piece of a short outline. One of 32 pieces or more
is cut into runs of eight, each with a circle around it, and the pieces of a
run are tried only by a ray that crosses its circle (`GPURun` in
`trace.comp`). This changes no path; a frame with long curves in it takes a
fifth to a third less time on an Iris Xe, and down to a quarter of the time on
an RTX 4090.

`tests/test_optics.py` holds the checks: a lamp inside closed mirrors of every
kind loses no ray in six million bounces; smooth regular polygons and rounded
corners, of closed paths and of open ones, are circles to float precision.

## Shining Surfaces

A shape whose material has `emission > 0` shines from its outline itself:
every point of it equally (power `emission` per unit length), in proportion to
the cosine of the angle to the normal (Lambert), to the outside of a closed
shape and to both sides of an open one. Its rays start on the surface and
leave it like any ray that has just been there. What the inside of a closed one
shows is in [FILL_SEMANTICS.md](FILL_SEMANTICS.md).
