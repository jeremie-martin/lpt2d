# Outline Join Semantics

A join is where two edges of a polygon meet. Three different things can be
wanted there, and the engine keeps them apart:

- **sharp**: the shading normal jumps. The edge is optically hard.
- **smooth**: the shading normal is continuous. The boundary is still made of
  straight edges, but light is reflected and refracted as if it were one
  curved surface. This changes shading only.
- **rounded**: the corner is replaced by an arc. This changes the shape
  itself, and with it what rays hit, the fill and the perimeter.

The shading normal is not cosmetic here: it decides where a ray goes after a
hit. `tests/test_smooth_shading.py` checks both sides of this on a thick arc
used as a mirror: with smooth joins each ray leaves as from a true circle,
with sharp joins a beam comes back in one direction per facet.

## Controls

| Field | Effect |
|---|---|
| `join_modes` | One of `auto`, `sharp`, `smooth` per vertex; all `auto` when empty |
| `smooth_angle` | Threshold in radians for `auto` joins; 0 turns `auto` smoothing off |
| `corner_radius` | Radius of the arc put at every convex corner |
| `corner_radii` | The same per vertex, in place of `corner_radius` |

- `auto` smooths a join when the normals of its two edges differ by no more
  than `smooth_angle`. Only the angle counts: convex and concave joins are
  treated alike.
- `sharp` and `smooth` override `auto`, whatever the angle. A `smooth` join
  falls back to flat only where no sensible common normal exists (edges that
  fold back on themselves).
- A rounded corner is an arc between two straight edges whose normals stay
  flat, whatever its join mode.

So a square stays sharp under a moderate `smooth_angle`, since its normals
differ by 90 degrees; a finely segmented curve becomes smooth; and a blade can
have smooth flanks, hard serrations and one rounded tip in a single polygon.
`builders.thick_arc` is the worked example: the curved chains are `auto`, the
four cap joins are `sharp`, and `end_cap_radii` rounds the caps separately.

Python and JSON examples are in [AUTHORED.md](AUTHORED.md).

## Rules For Changes

- Author intent decides, not how finely an outline was cut into segments.
- Shading rules never pretend that geometry is round; geometry that is round
  is made of arcs.
- Joins apply to polygons only today. If closed outlines mixing lines, arcs
  and curves are added, the same three concepts should carry over.
