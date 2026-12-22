"""Shape composition helpers — common geometry from primitives."""

from __future__ import annotations

import math
from collections.abc import Sequence
from typing import Literal

from .types import Circle, Ellipse, Path, Segment, Shape, Vertex


def _shape_id(id_prefix: str | None, suffix: str) -> str:
    if id_prefix is None:
        return ""
    return f"{id_prefix}_{suffix}"


def _vertices(
    points: Sequence[Sequence[float | str]], corner_radius: float, smooth: bool, ends: bool
) -> list[Vertex]:
    """Path vertices from points. A point given as (x, y) takes the corner asked for all;
    one given with its own, (x, y, radius) or (x, y, "smooth"), keeps it. With *ends*,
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
    id_prefix: str | None = None,
) -> Path:
    """Closed path through *vertices*.

    A vertex is ``(x, y)``, or carries its own corner: ``(x, y, radius)`` is cut
    by a circle of that radius, ``(x, y, "smooth")`` is one the outline curves
    past. ``corner_radius`` rounds, and ``smooth`` smooths, every vertex given
    as a plain ``(x, y)``.
    """
    return Path(
        id=_shape_id(id_prefix, "body"),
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
    id_prefix: str | None = None,
) -> Path:
    """Open path through *vertices*: lines joined end to end, as one shape.

    Corners as in :func:`polygon`; the two ends have none. With ``smooth`` it
    is one curve from the first point to the last that touches the middle of
    every line between the points in between.
    """
    return Path(
        id=_shape_id(id_prefix, "body"),
        vertices=_vertices(vertices, corner_radius, smooth, ends=True),
        material_id=material_id,
        closed=False,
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
    id_prefix: str | None = None,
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
    return polygon(
        verts, material_id, corner_radius=corner_radius, smooth=smooth, id_prefix=id_prefix
    )


def rectangle(
    center: tuple[float, float],
    width: float,
    height: float,
    material_id: str,
    *,
    corner_radius: float = 0.0,
    id_prefix: str | None = None,
) -> Path:
    """Axis-aligned rectangle centered at *center*."""
    cx, cy = center
    hw, hh = width / 2, height / 2
    return polygon(
        [(cx - hw, cy - hh), (cx - hw, cy + hh), (cx + hw, cy + hh), (cx + hw, cy - hh)],
        material_id,
        corner_radius=corner_radius,
        id_prefix=id_prefix,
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
    id_prefix: str | None = None,
) -> list[Shape]:
    """An arc with thickness: the part of a ring between two angles.

    *radius* is that of the mid-line; the shape spans ``radius - thickness/2``
    to ``radius + thickness/2``. It is one polygon whose curved sides are
    exact circular arcs: their vertices are smooth, placed so that the curve
    between them is the circle (see ``docs/OUTLINES.md``), and the four
    corners of the two flat caps are sharp. ``end_cap_radii`` rounds those
    corners instead: one radius for both caps or ``(start_cap, end_cap)``.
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

    def side(r: float, first: float, turn: float) -> list[list[float]]:
        ends = [[cx + r * math.cos(a), cy + r * math.sin(a)] for a in (first, first + turn)]
        return [ends[0], *_arc_corners(center, r, first, turn), ends[1]]

    outer = side(r_outer, angle_start + sweep, -sweep)  # from the end cap back to the start cap
    inner = side(r_inner, angle_start, sweep)
    steps = len(inner) - 2
    count = 2 * (steps + 2)
    caps = {
        steps + 1: start_cap_radius,
        steps + 2: start_cap_radius,
        0: end_cap_radius,
        count - 1: end_cap_radius,
    }
    return [
        Path(
            id=_shape_id(id_prefix, "sector"),
            vertices=[
                (x, y, caps[i])
                if caps.get(i, 0.0) > 0
                else (x, y)
                if i in caps
                else (x, y, "smooth")
                for i, (x, y) in enumerate(outer + inner)
            ],
            material_id=material_id,
            closed=True,
        )
    ]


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
    id_prefix: str | None = None,
) -> list[Shape]:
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
    return [
        Path(
            id=_shape_id(id_prefix, "body"),
            vertices=[
                (x, y) if i in sharp else (x, y, "smooth") for i, (x, y) in enumerate(vertices)
            ],
            material_id=material_id,
            closed=True,
        )
    ]


def biconvex_lens(
    center: tuple[float, float],
    aperture: float,
    center_thickness: float,
    left_radius: float,
    right_radius: float,
    material_id: str,
    *,
    id_prefix: str | None = None,
) -> list[Shape]:
    """Biconvex lens: one closed shape with two convex circular faces.

    *aperture* is the full clear aperture (height in this 2D cross-section).
    *center_thickness* is the lens thickness on the optical axis.
    """
    return _build_lens(
        center, aperture, center_thickness, left_radius, right_radius, material_id,
        id_prefix=id_prefix,
    )  # fmt: skip


def plano_convex_lens(
    center: tuple[float, float],
    aperture: float,
    center_thickness: float,
    radius: float,
    material_id: str,
    curved_side: Literal["left", "right"] = "right",
    *,
    id_prefix: str | None = None,
) -> list[Shape]:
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
        id_prefix=id_prefix,
    )


def hemispherical_lens(
    center: tuple[float, float],
    radius: float,
    material_id: str,
    curved_side: Literal["left", "right"] = "right",
    *,
    id_prefix: str | None = None,
) -> list[Shape]:
    """Hemispherical lens: a plano-convex lens whose curved face is a semicircle."""
    return plano_convex_lens(
        center=center,
        aperture=2.0 * radius,
        center_thickness=radius,
        radius=radius,
        material_id=material_id,
        curved_side=curved_side,
        id_prefix=id_prefix,
    )


def ball_lens(
    center: tuple[float, float],
    radius: float,
    material_id: str,
    *,
    id_prefix: str | None = None,
) -> list[Circle]:
    """Ball lens represented by its actual circular boundary."""
    cx, cy = center
    return [
        Circle(
            id=_shape_id(id_prefix, "body"), center=[cx, cy], radius=radius, material_id=material_id
        )
    ]


# ─── Thick shapes ───────────────────────────────────────────────────────


def thick_segment(
    a: tuple[float, float],
    b: tuple[float, float],
    thickness: float,
    material_id: str,
    *,
    corner_radius: float = 0.0,
    id_prefix: str | None = None,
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
        id_prefix=id_prefix,
    )


# ─── Enhanced builders ──────────────────────────────────────────────────


def prism(
    center: tuple[float, float],
    size: float,
    material_id: str,
    rotation: float = math.pi / 2,
    *,
    corner_radius: float = 0.0,
    id_prefix: str | None = None,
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
        id_prefix=id_prefix,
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
    id_prefix: str | None = None,
) -> list[Ellipse]:
    """Elliptical lens — single Ellipse shape."""
    cx, cy = center
    return [
        Ellipse(
            id=_shape_id(id_prefix, "body"),
            center=[cx, cy],
            semi_a=semi_a,
            semi_b=semi_b,
            rotation=rotation,
            material_id=material_id,
        )
    ]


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
    id_prefix: str | None = None,
) -> list[Shape]:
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
    return [
        Path(
            id=_shape_id(id_prefix, "body"), vertices=outline, material_id=material_id, closed=True
        )
    ]


# ─── Curves ──────────────────────────────────────────────────────


def curve(
    points: Sequence[Sequence[float]],
    material_id: str,
    *,
    closed: bool = False,
    id_prefix: str | None = None,
) -> Path:
    """A smooth curve past *points*.

    Open, it runs from the first point to the last and touches the middle of
    every line between the points in between; closed, it touches the middle of
    every side of the polygon they make.
    """
    if len(points) < (3 if closed else 2):
        raise ValueError("a curve needs at least 2 points, 3 when closed")
    return Path(
        id=_shape_id(id_prefix, "body"),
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
    id_prefix: str | None = None,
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
    return Path(
        id=_shape_id(id_prefix, "body"), vertices=vertices, material_id=material_id, closed=False
    )
