"""Shape composition helpers — common geometry from primitives.

A builder of one shape returns that shape, and `id` names it; a builder of several returns
a list of them, named `id_prefix` and what each is: `wall_left`, `wall_top`.
"""

from __future__ import annotations

import math
from collections.abc import Sequence
from typing import Literal

import _lpt2d

from .colors import resolve_color
from .types import (
    Arc,
    Circle,
    ColorSpec,
    Ellipse,
    LightSpectrum,
    NeonLight,
    Path,
    Segment,
    Shape,
    Vertex,
)


def _shape_id(id_prefix: str | None, suffix: str) -> str:
    if id_prefix is None:
        return ""
    return f"{id_prefix}_{suffix}"


def _vertices(
    points: Sequence[Sequence[float | str]], corner_radius: float, smooth: bool, ends: bool
) -> list[Vertex]:
    """Path vertices from points. A point given as (x, y) takes the corner asked for all;
    one given with its own, (x, y, radius) or (x, y, "smooth"), keeps it, and the surface of
    the edge after it if it names one. With *ends*,
    the first and last are the ends of an open path and stay sharp."""
    if corner_radius < 0:
        raise ValueError("corner_radius must be >= 0")
    if smooth and corner_radius > 0:
        raise ValueError("corners are smooth or rounded by corner_radius, not both")
    out: list[Vertex] = []
    for i, point in enumerate(points):
        own = tuple(point)
        if len(own) == 2 and not (ends and i in (0, len(points) - 1)):
            if smooth:
                own = (*own, "smooth")
            elif corner_radius > 0:
                own = (*own, corner_radius)
        out.append(own)
    return out


def polygon(
    vertices: Sequence[Sequence[float | str]],
    material_id: str,
    *,
    corner_radius: float = 0.0,
    smooth: bool = False,
    id: str = "",
) -> Path:
    """Closed path through *vertices*.

    A vertex is ``(x, y)``, or carries its own corner: ``(x, y, radius)`` is cut
    by a circle of that radius, ``(x, y, "smooth")`` is one the outline curves
    past. ``corner_radius`` rounds, and ``smooth`` smooths, every vertex given
    as a plain ``(x, y)``. After its corner (a radius of 0 is a sharp one) a
    vertex can name the surface of the edge that sets out from it:
    ``(x, y, 0.05, "silver")``.
    """
    return Path(
        id=id,
        vertices=_vertices(vertices, corner_radius, smooth, ends=False),
        material_id=material_id,
        closed=True,
    )


def polyline(
    vertices: Sequence[Sequence[float | str]],
    material_id: str,
    *,
    corner_radius: float = 0.0,
    smooth: bool = False,
    id: str = "",
) -> Path:
    """Open path through *vertices*: lines joined end to end, as one shape.

    Corners as in :func:`polygon`; the two ends have none. With ``smooth`` it
    is one curve from the first point to the last that touches the middle of
    every line between the points in between.
    """
    return Path(
        id=id,
        vertices=_vertices(vertices, corner_radius, smooth, ends=True),
        material_id=material_id,
        closed=False,
    )


def neon(
    vertices: Sequence[Sequence[float | str]],
    color: ColorSpec = None,
    *,
    closed: bool = False,
    smooth: bool = False,
    corner_radius: float = 0.0,
    width: float = 0.022,
    intensity: float = 0.4,
    glow: float = 2.5,
    reach: float = 0.45,
    spectrum: LightSpectrum | None = None,
    id: str = "",
) -> NeonLight:
    """A glowing line with corners as in polyline or polygon.

    Intensity is power per unit length. Glow sets the brightness of the white
    line and coloured halo seen on film. Width and reach are world distances.
    """
    if color is not None:
        if spectrum is not None:
            raise ValueError("give either color or spectrum")
        spectrum = LightSpectrum.colored(resolve_color(color))
    return NeonLight(
        id=id,
        vertices=_vertices(vertices, corner_radius, smooth, ends=not closed),
        closed=closed,
        width=width,
        intensity=intensity,
        glow=glow,
        reach=reach,
        spectrum=spectrum,
    )


def regular_polygon(
    center: tuple[float, float],
    radius: float,
    n: int,
    material_id: str,
    rotation: float = 0.0,
    *,
    corner_radius: float = 0.0,
    smooth: bool = False,
    id: str = "",
) -> Path:
    """Regular *n*-sided polygon inscribed in a circle.

    *rotation* offsets the first vertex (radians, 0 = right). With ``smooth``
    it is exactly the circle inscribed in the polygon.
    """
    cx, cy = center
    verts = [
        (
            cx + radius * math.cos(rotation - i * math.tau / n),
            cy + radius * math.sin(rotation - i * math.tau / n),
        )
        for i in range(n)
    ]
    return polygon(verts, material_id, corner_radius=corner_radius, smooth=smooth, id=id)


def rectangle(
    center: tuple[float, float],
    width: float,
    height: float,
    material_id: str,
    *,
    corner_radius: float = 0.0,
    top: str = "",
    right: str = "",
    bottom: str = "",
    left: str = "",
    id: str = "",
) -> Path:
    """Axis-aligned rectangle centered at *center*.

    *top*, *right*, *bottom* and *left* name the material of the surface of a side of a
    block of glass, where that is not the glass itself: ``top="silver"`` is a mirrored top.
    """
    cx, cy = center
    hw, hh = width / 2, height / 2
    corners = [(cx - hw, cy - hh), (cx - hw, cy + hh), (cx + hw, cy + hh), (cx + hw, cy - hh)]
    return polygon(
        [
            (*corner, corner_radius, side) if side else corner
            for corner, side in zip(corners, (left, top, right, bottom), strict=True)
        ],
        material_id,
        corner_radius=corner_radius,
        id=id,
    )


def mirror_box(
    half_w: float,
    half_h: float,
    material_id: str,
    *,
    id_prefix: str | None = None,
) -> list[Segment]:
    """Axis-aligned rectangular enclosure (4 segments, normals face inward)."""
    return [
        Segment(
            id=_shape_id(id_prefix, "bottom"),
            a=[-half_w, -half_h],
            b=[half_w, -half_h],
            material_id=material_id,
        ),
        Segment(
            id=_shape_id(id_prefix, "top"),
            a=[half_w, half_h],
            b=[-half_w, half_h],
            material_id=material_id,
        ),
        Segment(
            id=_shape_id(id_prefix, "left"),
            a=[-half_w, half_h],
            b=[-half_w, -half_h],
            material_id=material_id,
        ),
        Segment(
            id=_shape_id(id_prefix, "right"),
            a=[half_w, -half_h],
            b=[half_w, half_h],
            material_id=material_id,
        ),
    ]


def thick_arc(
    center: tuple[float, float],
    radius: float,
    thickness: float,
    angle_start: float,
    sweep: float,
    material_id: str,
    *,
    end_cap_radii: float | tuple[float, float] = 0.0,
    id: str = "",
) -> Path:
    """An arc with thickness: the part of a ring between two angles.

    *radius* is that of the mid-line; the shape spans ``radius - thickness/2``
    to ``radius + thickness/2``. It is one polygon whose curved sides are
    exact circular arcs: their vertices are smooth, placed so that the curve
    between them is the circle (see ``docs/OUTLINES.md``), and the four
    corners of the two flat caps are sharp. ``end_cap_radii`` rounds those
    corners: one radius for both caps or ``(start_cap, end_cap)``, at most
    half the thickness. A rounded corner is an arc that touches the side and
    the cap, and the side is the circle up to it.
    """
    if thickness <= 0:
        raise ValueError("thickness must be positive")
    sweep = max(0.0, min(sweep, math.tau))
    if sweep <= 0:
        raise ValueError("sweep must be positive")

    cx, cy = center
    r_inner = radius - thickness / 2
    r_outer = radius + thickness / 2
    if r_inner <= 0:
        raise ValueError("thickness is too large for the given radius")

    if isinstance(end_cap_radii, Sequence) and not isinstance(end_cap_radii, (str, bytes)):
        if len(end_cap_radii) != 2:
            raise ValueError("end_cap_radii must be a float or a 2-tuple")
        start_cap_radius = float(end_cap_radii[0])
        end_cap_radius = float(end_cap_radii[1])
    else:
        start_cap_radius = float(end_cap_radii)
        end_cap_radius = float(end_cap_radii)
    if start_cap_radius < 0.0 or end_cap_radius < 0.0:
        raise ValueError("end_cap_radii must be non-negative")

    # A cap's rounding stays inside its half of the thickness, and the two share the inner side.
    room = sweep / 2 if start_cap_radius and end_cap_radius else sweep
    share = math.sin(min(room, math.pi / 2))
    widest = min(thickness / 2, r_inner * share / (1 - share) if share < 1 else math.inf)
    start_cap_radius = min(start_cap_radius, widest)
    end_cap_radius = min(end_cap_radius, widest)

    stop = angle_start + sweep
    # All the way round it ends where it starts, on the very same points: the two ends then cancel,
    # as an edge gone along twice does, and there is no seam.
    end = angle_start if sweep == math.tau else stop
    outline = [
        *_cap(center, r_inner, r_outer, end, 1.0, end_cap_radius),
        *_arc_side(center, r_outer, stop, angle_start, end_cap_radius, start_cap_radius, -1.0),
        *reversed(_cap(center, r_inner, r_outer, angle_start, -1.0, start_cap_radius)),
        *_arc_side(center, r_inner, angle_start, stop, start_cap_radius, end_cap_radius, 1.0),
    ]
    return Path(id=id, vertices=outline, material_id=material_id, closed=True)


def _cap_turn(radius: float, cap: float, side: float) -> float:
    """The angle a cap's rounding takes from a side of the ring (-1 the outer one, 1 the inner one):
    its circle touches that side from inside the ring, and the straight end of the ring."""
    return math.asin(min(1.0, cap / (radius + side * cap)))


def _arc_side(
    center: tuple[float, float], radius: float, first: float, last: float,
    first_cap: float, last_cap: float, side: float,
) -> list[Vertex]:  # fmt: skip
    """The smooth vertices of a side of a ring, between the points where its caps' roundings end."""
    turn = math.copysign(1.0, last - first)
    first += turn * _cap_turn(radius, first_cap, side)
    last -= turn * _cap_turn(radius, last_cap, side)
    if abs(last - first) < 1e-9 or (last - first) * turn < 0:
        return []
    return [(x, y, "smooth") for x, y in _arc_corners(center, radius, first, last - first)]


def _cap(
    center: tuple[float, float], r_inner: float, r_outer: float, angle: float, turn: float, cap: float
) -> list[Vertex]:  # fmt: skip
    """The end of a ring at *angle*, from its inner side to its outer one. The ring lies on the
    other side of *turn* (1: the end at the larger angle). Where the rounding meets a side both
    have the same tangent, so the vertex there, sharp by name, makes no corner."""
    cx, cy = center
    if cap <= 0:
        return [
            (cx + r * math.cos(angle), cy + r * math.sin(angle)) for r in (r_inner, r_outer)
        ]  # fmt: skip
    out: list[Vertex] = []
    for r, side in ((r_inner, 1.0), (r_outer, -1.0)):
        phi = _cap_turn(r, cap, side)
        at = angle - turn * phi
        middle = (cx + (r + side * cap) * math.cos(at), cy + (r + side * cap) * math.sin(at))
        touches_side = at + (math.pi if side > 0 else 0.0)
        touches_end = angle + turn * math.pi / 2
        sweep = math.remainder(touches_end - touches_side, math.tau)
        arc = arc_vertices(middle, cap, touches_side, sweep)
        out += arc if side > 0 else arc[::-1]
    if math.dist(out[len(out) // 2 - 1][:2], out[len(out) // 2][:2]) < 1e-9 * r_outer:
        del out[len(out) // 2]  # the two roundings meet: no straight part is left
    return out


def _arc_corners(
    center: tuple[float, float], radius: float, first: float, sweep: float
) -> list[list[float]]:
    """The smooth corners of a polygon between which its outline is a circular arc.

    The arc starts at angle *first* and turns by *sweep* (either way); the two
    ends themselves are not returned. An arc in equal parts is the smooth curve
    through its ends whose corners are where the tangents at the ends of each
    part meet (see ``docs/OUTLINES.md``).
    """
    cx, cy = center
    steps = max(1, math.ceil(abs(sweep) / (math.pi / 4)))
    part = sweep / steps
    reach = radius / math.cos(part / 2)
    return [
        [cx + reach * math.cos(first + (i + 0.5) * part), cy + reach * math.sin(first + (i + 0.5) * part)]
        for i in range(steps)
    ]  # fmt: skip


def arc_vertices(
    center: tuple[float, float], radius: float, angle_start: float, sweep: float
) -> list[Vertex]:
    """The vertices of a path that is a circular arc: its two ends, sharp, and between them
    smooth vertices placed so that the curve is the circle exactly.

    The arc starts at *angle_start* and turns by *sweep*, counter-clockwise if positive. Joined
    with other vertices they make a closed shape with a circular side, such as a lens.
    """
    cx, cy = center
    ends = [
        (cx + radius * math.cos(a), cy + radius * math.sin(a))
        for a in (angle_start, angle_start + sweep)
    ]
    between = [(x, y, "smooth") for x, y in _arc_corners(center, radius, angle_start, sweep)]
    return [ends[0], *between, ends[1]]


def _build_lens(
    center: tuple[float, float],
    aperture: float,
    center_thickness: float,
    left_radius: float | None,
    right_radius: float | None,
    material_id: str,
    *,
    id: str = "",
) -> Path:
    """A lens as one closed path. A face with a radius is convex, an exact circular arc; without, flat.

    The outline runs up the left face, along the top edge if the faces do not
    meet there, down the right face and back along the bottom edge.
    """
    cx, cy = center
    half = aperture * 0.5
    if aperture <= 0 or center_thickness <= 0:
        raise ValueError("aperture and center_thickness must be positive")

    def face(radius: float | None, side: float) -> tuple[float, list[list[float]]]:
        """The x at which the face on *side* (-1 left, +1 right) reaches the edge, and its corners going up."""
        vertex = cx + side * center_thickness * 0.5
        if radius is None:
            return vertex, []
        if radius < half:
            raise ValueError("convex face radius must be at least the lens semi-aperture")
        theta = math.asin(half / radius)
        middle = vertex - side * radius
        towards = 0.0 if side > 0 else math.pi  # the angle of the vertex about the face's centre
        corners = _arc_corners((middle, cy), radius, towards - side * theta, side * 2.0 * theta)
        return middle + side * radius * math.cos(theta), corners

    left_x, left = face(left_radius, -1.0)
    right_x, right = face(right_radius, 1.0)
    if left_x - right_x > 1e-9:
        raise ValueError("lens aperture closes before the edge; adjust thickness or curvature")
    pointed = right_x - left_x <= 1e-9  # the faces meet at the edge: one corner there, not two

    vertices = [[left_x, cy - half], *left, [left_x, cy + half]]
    sharp = [0, len(vertices) - 1]
    if not pointed:
        vertices.append([right_x, cy + half])
        sharp.append(len(vertices) - 1)
    vertices.extend(reversed(right))
    if not pointed:
        vertices.append([right_x, cy - half])
        sharp.append(len(vertices) - 1)
    return Path(
        id=id,
        vertices=[(x, y) if i in sharp else (x, y, "smooth") for i, (x, y) in enumerate(vertices)],
        material_id=material_id,
        closed=True,
    )


def biconvex_lens(
    center: tuple[float, float],
    aperture: float,
    center_thickness: float,
    left_radius: float,
    right_radius: float,
    material_id: str,
    *,
    id: str = "",
) -> Path:
    """Biconvex lens: one closed shape with two convex circular faces.

    *aperture* is the full clear aperture (height in this 2D cross-section).
    *center_thickness* is the lens thickness on the optical axis.
    """
    return _build_lens(
        center, aperture, center_thickness, left_radius, right_radius, material_id,
        id=id,
    )  # fmt: skip


def plano_convex_lens(
    center: tuple[float, float],
    aperture: float,
    center_thickness: float,
    radius: float,
    material_id: str,
    curved_side: Literal["left", "right"] = "right",
    *,
    id: str = "",
) -> Path:
    """Plano-convex lens: one closed shape with a flat face and a convex circular one."""
    if curved_side not in ("left", "right"):
        raise ValueError("curved_side must be 'left' or 'right'")
    return _build_lens(
        center,
        aperture,
        center_thickness,
        radius if curved_side == "left" else None,
        radius if curved_side == "right" else None,
        material_id,
        id=id,
    )


def hemispherical_lens(
    center: tuple[float, float],
    radius: float,
    material_id: str,
    curved_side: Literal["left", "right"] = "right",
    *,
    id: str = "",
) -> Path:
    """Hemispherical lens: a plano-convex lens whose curved face is a semicircle."""
    return plano_convex_lens(
        center=center,
        aperture=2.0 * radius,
        center_thickness=radius,
        radius=radius,
        material_id=material_id,
        curved_side=curved_side,
        id=id,
    )


def ball_lens(
    center: tuple[float, float],
    radius: float,
    material_id: str,
    *,
    id: str = "",
) -> Circle:
    """Ball lens: a circle."""
    cx, cy = center
    return Circle(id=id, center=(cx, cy), radius=radius, material_id=material_id)


# ─── Thick shapes ───────────────────────────────────────────────────────


def thick_segment(
    a: tuple[float, float],
    b: tuple[float, float],
    thickness: float,
    material_id: str,
    *,
    corner_radius: float = 0.0,
    id: str = "",
) -> Path:
    """Segment with physical width: a rectangle.

    The rectangle is centered on the line from *a* to *b*, with total width
    *thickness* perpendicular to the segment direction.
    """
    ax, ay = a
    bx, by = b
    dx, dy = bx - ax, by - ay
    length = math.hypot(dx, dy)
    if length < 1e-10:
        raise ValueError("thick_segment endpoints must be distinct")
    nx, ny = -dy / length * thickness / 2, dx / length * thickness / 2
    return polygon(
        [(ax + nx, ay + ny), (bx + nx, by + ny), (bx - nx, by - ny), (ax - nx, ay - ny)],
        material_id,
        corner_radius=corner_radius,
        id=id,
    )


def tube(
    line: Shape | Sequence[Sequence[float | str]],
    thickness: float,
    material_id: str,
    *,
    closed: bool = False,
    corner_radius: float = 0.0,
    smooth: bool = False,
    left: str = "",
    right: str = "",
    id: str = "",
) -> Path:
    """A bar of constant *thickness* along a line, as one closed path: an S, a spiral, a heart, a letter.

    *line* is points, with corners as in :func:`polyline` (:func:`polygon` if *closed*), or any
    shape: a curve, an arc, a circle. Its own material and surfaces do not matter. The outline is at half the
    thickness from the line everywhere, to 1e-4 of the thickness: the sides are smooth where the
    line is, a corner is round outside and sharp inside, an end is a half circle.

    Along a closed line the bar is a ring, with a hole in it. It is one shape still, so that glass
    fills the ring, a mirror reflects outside and in the hole, and light shines both ways.

    *left* and *right* name the material of the surface of a side of a bar of glass, where that is
    not the glass itself, as one goes along the line: ``left="silver"``. Round an end it gives way
    to the glass. A closed line, including one that repeats its first point at the end,
    runs counter-clockwise. Its left is always the side of the hole.

    A line that bends on a radius of half the thickness or less, that comes within a thickness of
    itself, or that is too short between two corners has no such outline: ValueError says where. So
    it does where single precision is too coarse: for a bar thinner than some 1/1000 of its distance
    from the origin, or whose inner side turns on a smaller radius than that.
    """
    if not isinstance(line, (Path, Segment, Arc, Circle, Ellipse)):
        if closed:
            line = polygon(line, material_id, corner_radius=corner_radius, smooth=smooth)
        else:
            line = polyline(line, material_id, corner_radius=corner_radius, smooth=smooth)
    elif closed or smooth or corner_radius:
        raise ValueError("a line given as a shape has its own corners and is closed or not itself")
    made = _lpt2d.tube(line, thickness, left, right)
    made.id, made.material_id = id, material_id
    return made


# ─── Enhanced builders ──────────────────────────────────────────────────


def prism(
    center: tuple[float, float],
    size: float,
    material_id: str,
    rotation: float = math.pi / 2,
    *,
    corner_radius: float = 0.0,
    id: str = "",
) -> Path:
    """Equilateral triangular prism (2D cross-section).

    Convenience wrapper around :func:`regular_polygon` with *n=3*.
    """
    return regular_polygon(
        center,
        size,
        3,
        material_id,
        rotation=rotation,
        corner_radius=corner_radius,
        id=id,
    )


def mirror_block(
    center: tuple[float, float],
    width: float,
    height: float,
    material_id: str,
    *,
    id_prefix: str | None = None,
    top: str | None = None,
    right: str | None = None,
    bottom: str | None = None,
    left: str | None = None,
) -> list[Segment]:
    """Rectangle convenience builder with per-face material overrides.

    The returned segments follow the same clockwise boundary order as
    :func:`rectangle`: left, top, right, bottom. This keeps outward normals
    coherent for solid-block use while still allowing face-specific materials.
    """
    if width <= 0:
        raise ValueError("width must be positive")
    if height <= 0:
        raise ValueError("height must be positive")

    verts = [v[:2] for v in rectangle(center, width, height, material_id).vertices]
    face_materials = [
        left if left is not None else material_id,
        top if top is not None else material_id,
        right if right is not None else material_id,
        bottom if bottom is not None else material_id,
    ]
    face_ids = ["left", "top", "right", "bottom"]
    return [
        Segment(
            id=_shape_id(id_prefix, face_ids[i]),
            a=list(verts[i]),
            b=list(verts[(i + 1) % len(verts)]),
            material_id=face_materials[i],
        )
        for i in range(len(verts))
    ]


def elliptical_lens(
    center: tuple[float, float],
    semi_a: float,
    semi_b: float,
    material_id: str,
    rotation: float = 0.0,
    *,
    id: str = "",
) -> Ellipse:
    """Elliptical lens: an ellipse."""
    cx, cy = center
    return Ellipse(
        id=id,
        center=(cx, cy),
        semi_a=semi_a,
        semi_b=semi_b,
        rotation=rotation,
        material_id=material_id,
    )


def slit(
    center: tuple[float, float],
    width: float,
    gap: float,
    material_id: str,
    thickness: float = 0.0,
    *,
    id_prefix: str | None = None,
) -> list[Shape]:
    """Barrier with a centered opening.

    *width* is the total barrier extent, *gap* is the opening width.
    If *thickness* > 0, uses :func:`thick_segment` (rectangles); otherwise bare Segments.
    """
    cx, cy = center
    hw, hg = width / 2, gap / 2
    if thickness > 0:
        left = thick_segment((cx - hw, cy), (cx - hg, cy), thickness, material_id)
        right = thick_segment((cx + hg, cy), (cx + hw, cy), thickness, material_id)
        left.id = _shape_id(id_prefix, "left")
        right.id = _shape_id(id_prefix, "right")
        return [left, right]
    return [
        Segment(
            id=_shape_id(id_prefix, "left"),
            a=[cx - hw, cy],
            b=[cx - hg, cy],
            material_id=material_id,
        ),
        Segment(
            id=_shape_id(id_prefix, "right"),
            a=[cx + hg, cy],
            b=[cx + hw, cy],
            material_id=material_id,
        ),
    ]


def double_slit(
    center: tuple[float, float],
    width: float,
    gap: float,
    separation: float,
    material_id: str,
    thickness: float = 0.0,
    *,
    id_prefix: str | None = None,
) -> list[Shape]:
    """Classic double-slit barrier.

    Two gaps of *gap* width, separated by *separation* (center-to-center).
    """
    cx, cy = center
    hw, hg, hs = width / 2, gap / 2, separation / 2
    edges = [cx - hw, cx - hs - hg, cx - hs + hg, cx + hs - hg, cx + hs + hg, cx + hw]
    shapes: list[Shape] = []
    for i in range(0, len(edges), 2):
        a_x, b_x = edges[i], edges[i + 1]
        if b_x - a_x > 1e-6:
            if thickness > 0:
                shape = thick_segment((a_x, cy), (b_x, cy), thickness, material_id)
            else:
                shape = Segment(a=[a_x, cy], b=[b_x, cy], material_id=material_id)
            shape.id = _shape_id(id_prefix, f"barrier_{len(shapes)}")
            shapes.append(shape)
    return shapes


def grating(
    center: tuple[float, float],
    n: int,
    spacing: float,
    gap: float,
    width: float,
    material_id: str,
    thickness: float = 0.0,
    *,
    id_prefix: str | None = None,
) -> list[Shape]:
    """Diffraction grating: *n* evenly-spaced slits."""
    cx, cy = center
    slit_centers = [cx + (i - (n - 1) / 2) * spacing for i in range(n)]
    hg = gap / 2
    hw = width / 2
    edges: list[float] = [cx - hw]
    for sc in slit_centers:
        edges.append(sc - hg)
        edges.append(sc + hg)
    edges.append(cx + hw)
    shapes: list[Shape] = []
    for i in range(0, len(edges), 2):
        a_x, b_x = edges[i], edges[i + 1]
        if b_x - a_x > 1e-6:
            if thickness > 0:
                shape = thick_segment((a_x, cy), (b_x, cy), thickness, material_id)
            else:
                shape = Segment(a=[a_x, cy], b=[b_x, cy], material_id=material_id)
            shape.id = _shape_id(id_prefix, f"barrier_{len(shapes)}")
            shapes.append(shape)
    return shapes


def waveguide(
    points: Sequence[tuple[float, float]],
    width: float,
    material_id: str,
    *,
    corner_radius: float = 0.0,
    id: str = "",
) -> Path:
    """A band of *width* along the line through *points*: one closed path.

    Its two sides run parallel to the line, half the width away, and meet at
    each bend in a mitre. ``corner_radius`` rounds the bends: the line turns
    on a circle of that radius and the two sides on circles about the same
    centre, so the band keeps its width through the bend. Where the radius is
    no more than half the width, the inner side keeps its sharp corner.
    """
    if len(points) < 2:
        raise ValueError("waveguide needs at least 2 points")
    if width <= 0:
        raise ValueError("width must be positive")
    normals = []
    for (ax, ay), (bx, by) in zip(points, points[1:], strict=False):
        length = math.hypot(bx - ax, by - ay)
        if length < 1e-10:
            raise ValueError("waveguide points must be distinct")
        normals.append((-(by - ay) / length, (bx - ax) / length))
    if corner_radius < 0:
        raise ValueError("corner_radius must be >= 0")
    left: list[Vertex] = []
    right: list[Vertex] = []
    for i, (x, y) in enumerate(points):
        n1, n2 = normals[max(i - 1, 0)], normals[min(i, len(normals) - 1)]
        # The point both sides' offsets pass through: along n1 + n2, far enough to be
        # half a width from each line.
        facing = 1.0 + n1[0] * n2[0] + n1[1] * n2[1]
        if facing < 1e-6:
            raise ValueError("waveguide cannot turn straight back on itself")
        ox, oy = (n1[0] + n2[0]) / facing * width / 2, (n1[1] + n2[1]) / facing * width / 2
        # The side inside the bend turns on a smaller circle than the line, the other on a larger.
        turn = n1[0] * n2[1] - n1[1] * n2[0]  # positive: towards the left side
        bends = corner_radius > 0 and abs(turn) > 1e-9
        for side, sign in ((left, 1.0), (right, -1.0)):
            radius = corner_radius - math.copysign(width / 2, turn) * sign if bends else 0.0
            at = (x + sign * ox, y + sign * oy)
            side.append((*at, radius) if radius > 0 else at)
    outline = left + right[::-1]
    return Path(id=id, vertices=outline, material_id=material_id, closed=True)


# ─── Curves ──────────────────────────────────────────────────────


def curve(
    points: Sequence[Sequence[float]],
    material_id: str,
    *,
    closed: bool = False,
    id: str = "",
) -> Path:
    """A smooth curve past *points*.

    Open, it runs from the first point to the last and touches the middle of
    every line between the points in between; closed, it touches the middle of
    every side of the polygon they make.
    """
    if len(points) < (3 if closed else 2):
        raise ValueError("a curve needs at least 2 points, 3 when closed")
    return Path(
        id=id,
        vertices=_vertices(points, 0.0, True, ends=not closed),
        material_id=material_id,
        closed=closed,
    )


def function_curve(
    fn,
    x_range: tuple[float, float],
    material_id: str,
    *,
    samples: int = 64,
    id: str = "",
) -> Path:
    """The graph of ``fn`` over *x_range* as a smooth curve.

    The curve passes through the graph at ``samples + 1`` evenly spaced places,
    in the direction the graph has there: between two of them it curves past
    the point where their tangents meet.
    """
    if samples < 1:
        raise ValueError("samples must be >= 1")
    x0, x1 = x_range
    h = (x1 - x0) * 1e-6
    xs = [x0 + (x1 - x0) * i / samples for i in range(samples + 1)]
    ys = [fn(x) for x in xs]
    # The slope at each place, from two values a little to either side and, at the two ends
    # of the range, from inside it: the function is never asked for a value outside.
    slopes = [
        (fn(min(x + h, x1)) - fn(max(x - h, x0))) / (min(x + h, x1) - max(x - h, x0)) for x in xs
    ]
    vertices: list[Vertex] = [(xs[0], ys[0])]
    for i in range(samples):
        if abs(slopes[i + 1] - slopes[i]) > 1e-9:  # else straight from one to the next
            x = (ys[i + 1] - ys[i] + slopes[i] * xs[i] - slopes[i + 1] * xs[i + 1]) / (
                slopes[i] - slopes[i + 1]
            )
            if xs[i] < x < xs[i + 1]:  # not across an inflection, where the tangents meet elsewhere
                vertices.append((x, ys[i] + slopes[i] * (x - xs[i]), "smooth"))
        vertices.append((xs[i + 1], ys[i + 1]))
    return Path(id=id, vertices=vertices, material_id=material_id, closed=False)
