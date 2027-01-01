# Outlines

What a shape is traced as, and what happens where its pieces meet. The code is
`src/core/outline.*` (building outlines) and the "Outlines" part of
`src/shaders/trace_scene.glsl` (meeting them with a ray).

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

- A closed path can go round the outside, along a cut to a hole, round the
  hole, either way, and back along the cut. Two edges with exactly the same
  endpoints in opposite order form a cut. `PathContours` leaves both out
  **before rounding**, so the two arms of a corner always belong to the same
  contour. The copy of the point that starts a contour edge gives its corner
  and surface. Rays, emission, fill and picking all follow those contours.
- The editor shows one handle per contour point. Moving a point moves its
  copies together. Insertions split only contour edges. The endpoints of a
  cut can be moved and rounded but cannot be deleted. When editing the raw
  vertices, keep the copies exactly together. Even a tiny gap opens the cut.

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
- A line that ends where it starts also counts as closed. A ring runs
  counter-clockwise whatever the order of the points.
- Along a closed line the bar is a ring, one path with a cut. Two shapes would
  not do: glass has no material that takes glass away, a fill would cover the
  hole, and the inner outline would shine into the bar.
- The two sides of a bar of glass can have surfaces of their own (`left` and
  `right`, along the line; of a ring, the hole's and the outside). At an open
  end a side's gives way to the glass along the first quarter of the half circle.
- There is no bar, and it says where, when the line bends on a radius of half
  the thickness or less, comes within a thickness of itself, or is too short
  between two corners. Nor is there one where single precision cannot hold it to
  the tolerance: a bar thinner than some 1/1000 of its distance from the origin,
  or whose inner side turns on a radius smaller than that. A line that crosses
  itself (an 8) is so refused, and one that branches (a T) is two bars: of one
  glass they are one body, and bars that glow show brighter where they overlap,
  as fills add.
## From One Surface To Another

The edges of a block of glass can have different surfaces
([AUTHORED.md](AUTHORED.md), "Surfaces"). An edge has its own from end to end.
On the curve that cuts a corner between two of them, a ray that arrives takes
the second surface with the probability

    x^2 (3 - 2 x)

and otherwise the first. `x` is how far along the curve the place is, from 0 to
1, and is exactly this. The curve of a corner is an arc of a circle stretched
evenly: of the circle that touches two edges of one length with the corner's
angle between them, stretched until those edges are the corner's own. `x` is
the share of that arc's angle that is behind. Where the two edges are cut
equally far from the vertex, as at every rounded corner, nothing is stretched
and it is the share of the arc and of its turn. At a smooth corner with
unequal edges it is neither: the curve turns fastest near the shorter edge,
and `x` does not follow that.

As the corner opens the curve tends to a straight piece, and `x` to the root of

    2 a x (1 - x) + x^2 = p

at the share `p` of its length, `a` being the share before the vertex. That is
what a corner whose edges are in line has, so nothing jumps there.

`x` follows from `u` and `w`, or from `p` and `a`, alone (`second_share` in
`trace.comp`). The curve is an exact mixture of the two surfaces, and:

- it sets out and arrives level, so nothing starts or stops where the corner
  does. A mirror that ended at a point of a curve would throw a fan of light
  with a hard edge from there;
- it is the same whichever way the path is written, and in a mirrored group;
- stretched by a group, the curve has at each point what was there before.

A sharp corner has no curve: the surfaces meet at the vertex. Two edges of one
surface make a corner of it, at no cost.

## Where Bodies Touch

Two bodies that touch along a line share it: a cemented lens, blocks side by
side, a body let into another flush with its side, a block that lies on a
mirror. A ray meets one interface there, between what is on the one side and
what is on the other, and there is no film of air between them. It does not
matter which body comes first in the scene, or at what angle the ray arrives.

When the scene is uploaded (`src/core/contacts.*`) the outlines are cut where
the shared stretch begins and ends, one piece of it is traced for all of them,
and that piece bounds all of their insides. This holds for straight pieces, for
arcs of one curve, and for circles and ellipses, against each other and against
an arc. Lines are one line when they are no further apart than rounding can
put them, 1e-6 of the size of the scene: a gap between bodies narrower than
that is no gap. A slit within one shape is a slit however narrow.
The tracer itself compares no distances.

Each body has a surface there. The ray meets one of them:

- one that nothing goes through (mirror, diffuse, absorber) if there is one,
  and of several the one of the body on the ray's own side. So of a silvered
  block against a black one, each looks from within as it does alone;
- else a splitter; of several the one with the greatest `reflectance`;
- else glass, with the greatest `roughness`. Between two of one index there is
  no surface.

When these rules tie, the smaller body comes first, with open shapes last.
For equal areas the brighter coating comes first, then the optical properties
of the surfaces and the part of a corner they cover. Overlapping glass bodies
of equal area use the higher refractive index, then the optical coefficients
of the glass to break a tie. Material names and scene order have no say.

It is a rule for one surface and leaves out what several would do together: a
splitter against black should still reflect its share, and two splitters more
than one.

A surface shines unless one that nothing goes through covers it.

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
uploaded, and are then treated as a joint like any other. Where they share more
than a point, see "Where Bodies Touch".

### Finding candidate pieces

The tracer has to find the nearest hit and count crossings of each glass
boundary all the way to infinity. Stopping at the first opaque surface would
leave it unsure which glass the ray is in. The order of tests matters too.
Two pieces can tie at a joint.

Each crossing toggles a bit for the glass region it bounds. At a contact,
each layer that bounds a region toggles its own bit. The smallest enclosing
region has the lowest set bit. Up to 32 regions the tracer keeps the bits
in a single word. Above that, up to 1,024 regions, a summary word marks
which of the 32 words contain set bits. The lowest set bit of the summary
selects the first nonempty word. Starting a new search clears only the
summary. An unmarked word counts as zero, including on its first toggle.

For larger scenes, `GPUScene::ray_index` groups **lines** by slope and
intercept. This is separate from the line space used to draw light. The
index is built from world geometry on upload and stays valid across changes
of view. The renderer keeps the index and its four primitive buffers
when the next upload produces byte-identical arrays, even across a camera
move or a change of lamps. It compares the packed records after resolving
contacts and transforms. [Animation](SEED_MODE.md#what-carries-over-between-frames)
can also keep the prepared geometry itself when only the lamps or view change.
The cells contain indices into the original four arrays.
A lookup replaces the search for candidates. The same intersection, tie
and crossing rules apply to those candidates.

Take coordinates relative to the centre of the scene geometry. On a
shallow line write `y = mx + b`. On a steep line exchange x and y so the
slope is always in [−1, 1]. Both directions along a line use the same
cell. The intersection tests decide which hits are ahead.

For a fixed slope, the projection `y − mx` has its extrema at the vertices
of a segment or triangle. The control triangle encloses a conic because its
weights are positive. Across a slope bin of half-width `d`, a vertex's
projection changes by at most `d |x|` from the bin centre. A disk of radius
`r` adds `r sqrt(1 + m²)` on either side of its centre, using the largest
absolute slope in the bin. An ellipse fits in the disk of its longer
semi-axis. Each primitive goes into every intercept bin its padded interval
touches. Extra candidates cost time but cannot create a hit on their own.

For each slope interval the CPU records where each primitive enters and
leaves the sequence of intercept bins. A running count for each kind gives
the list lengths. The CPU fills the lists in original traversal order.
Each cell has four 32-bit offsets in circle, segment, conic, ellipse
order. Each offset counts 16-bit indices from the start of the directory.
Two indices share a word, low half first, with no padding between lists.
The next offset ends the previous list. A final cell
lists everything for origins so distant that cancellation in the intercept
could exceed the padding.

The standard grid has 32 × 128 cells per orientation, or 64 × 256 from
512 primitives, with an 8 MiB budget. Render sessions tracing at least
500,000 rays try twice as many slopes and intercepts with a 24 MiB budget.
The shorter lists can repay the extra preparation over many bounces.
The editor preview uses the standard grid to limit preparation time.

If the finer grid exceeds its budget or its bins are too narrow for the
rounding allowance, the renderer tries the standard grid. It uses direct
search below 32 or above 8,192 primitives, if neither grid fits, or if
the indexed shader fails to compile.
That search tests short outlines directly. At 32 pieces of a kind it splits
the outline into runs of eight and tests their bounding circles first.
Both layouts share one buffer binding.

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

Of a block of glass with another surface it is the surface that shines, by its
`emission` and in its `emission_spectrum`, and the inside does not show that
light. Round a corner between two surfaces each shines by the share there is of
it.
