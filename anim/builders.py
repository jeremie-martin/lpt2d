"""Shape composition helpers — common geometry from primitives."""

from __future__ import annotations

import math
from collections.abc import Sequence
from typing import Literal

from .types import Circle, Ellipse, Path, Polygon, PolygonJoinMode, Segment, Shape


def _shape_id(id_prefix: str | None, suffix: str) -> str:
    if id_prefix is None:
        return ""
    return f"{id_prefix}_{suffix}"


def polygon(
    vertices: list[list[float]],
    material_id: str,
    *,
    corner_radius: float = 0.0,
    corner_radii: Sequence[float] | None = None,
    join_modes: Sequence[PolygonJoinMode | str] | None = None,
    smooth_angle: float = 0.0,
    id_prefix: str | None = None,
) -> Polygon:
    """Closed polygon from a list of [x, y] vertices.

    ``corner_radius`` rounds every corner with a circular arc, ``corner_radii``
    each corner with its own. ``join_modes`` says per vertex whether the corner
    is ``sharp``, ``smooth`` (curved from edge to edge) or ``auto``: smooth
    when the edges turn by no more than ``smooth_angle`` radians.
    """
    return Polygon(
        id=_shape_id(id_prefix, "body"),
        vertices=[list(v) for v in vertices],
        material_id=material_id,
        corner_radius=corner_radius,
        corner_radii=[] if corner_radii is None else list(corner_radii),
        join_modes=[] if join_modes is None else list(join_modes),
        smooth_angle=smooth_angle,
    )


def regular_polygon(
    center: tuple[float, float],
    radius: float,
    n: int,
    material_id: str,
    rotation: float = 0.0,
    *,
    corner_radius: float = 0.0,
    corner_radii: Sequence[float] | None = None,
    join_modes: Sequence[PolygonJoinMode | str] | None = None,
    smooth_angle: float = 0.0,
    id_prefix: str | None = None,
) -> Polygon:
    """Regular *n*-sided polygon inscribed in a circle.

    *rotation* offsets the first vertex (radians, 0 = right). Polygon corner
    Corner options forward to :func:`polygon`.
    """
    cx, cy = center
    verts = [
        [
            cx + radius * math.cos(rotation - i * math.tau / n),
            cy + radius * math.sin(rotation - i * math.tau / n),
        ]
        for i in range(n)
    ]
    return polygon(
        verts,
        material_id,
        corner_radius=corner_radius,
        corner_radii=corner_radii,
        join_modes=join_modes,
        smooth_angle=smooth_angle,
        id_prefix=id_prefix,
    )


def rectangle(
    center: tuple[float, float],
    width: float,
    height: float,
    material_id: str,
    *,
    corner_radius: float = 0.0,
    corner_radii: Sequence[float] | None = None,
    join_modes: Sequence[PolygonJoinMode | str] | None = None,
    smooth_angle: float = 0.0,
    id_prefix: str | None = None,
) -> Polygon:
    """Axis-aligned rectangle centered at *center*.

    Corner options forward to :func:`polygon`.
    """
    cx, cy = center
    hw, hh = width / 2, height / 2
    return polygon(
        [[cx - hw, cy - hh], [cx - hw, cy + hh], [cx + hw, cy + hh], [cx + hw, cy - hh]],
        material_id,
        corner_radius=corner_radius,
        corner_radii=corner_radii,
        join_modes=join_modes,
        smooth_angle=smooth_angle,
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
    exact circular arcs: their vertices are smooth corners placed so that the
    curve between them is the circle (see ``docs/OUTLINES.md``), and the four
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
        Polygon(
            id=_shape_id(id_prefix, "sector"),
            vertices=outer + inner,
            material_id=material_id,
            corner_radii=[caps.get(i, 0.0) for i in range(count)] if any(caps.values()) else [],
            join_modes=[
                PolygonJoinMode.sharp if i in caps else PolygonJoinMode.smooth for i in range(count)
            ],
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
    """A lens as one polygon. A face with a radius is convex, an exact circular arc; without, flat.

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
        Polygon(
            id=_shape_id(id_prefix, "body"),
            vertices=vertices,
            material_id=material_id,
            join_modes=[
                PolygonJoinMode.sharp if i in sharp else PolygonJoinMode.smooth
                for i in range(len(vertices))
            ],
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
) -> Polygon:
    """Segment with physical width — creates a rectangle Polygon.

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
    return Polygon(
        id=_shape_id(id_prefix, "body"),
        vertices=[
            [ax + nx, ay + ny],
            [bx + nx, by + ny],
            [bx - nx, by - ny],
            [ax - nx, ay - ny],
        ],
        material_id=material_id,
        corner_radius=corner_radius,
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
) -> Polygon:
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

    verts = rectangle(center, width, height, material_id).vertices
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
    If *thickness* > 0, uses :func:`thick_segment` (Polygons); otherwise bare Segments.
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
    points: list[tuple[float, float]],
    width: float,
    material_id: str,
    *,
    id_prefix: str | None = None,
) -> list[Polygon]:
    """Chain of thick segments following a path."""
    shapes = [
        thick_segment(points[i], points[i + 1], width, material_id) for i in range(len(points) - 1)
    ]
    for i, shape in enumerate(shapes):
        shape.id = _shape_id(id_prefix, f"segment_{i}")
    return shapes


# ─── Path builders ───────────────────────────────────────────────


def path(
    points: list[list[float]],
    material_id: str,
    *,
    closed: bool = False,
    id_prefix: str | None = None,
) -> Path:
    """Quadratic Bezier chain from explicit control points.

    *points* must have 2N+1 entries for N Bezier segments.
    Even-indexed points are on-curve, odd-indexed are control points.
    """
    if len(points) < 3 or len(points) % 2 == 0:
        raise ValueError("points must have 2N+1 entries (N >= 1)")
    return Path(
        id=_shape_id(id_prefix, "body"),
        points=[list(p) for p in points],
        material_id=material_id,
        closed=closed,
    )


def path_from_samples(
    points: Sequence[Sequence[float]],
    material_id: str,
    *,
    closed: bool = False,
    id_prefix: str | None = None,
) -> Path:
    """Fit a smooth quadratic Bezier chain through sample points.

    Uses B-spline midpoint method: original samples become control points,
    midpoints between consecutive samples become on-curve points.
    C1 continuous at interior joints.
    """
    import numpy as np

    pts = np.asarray(points, dtype=float)
    n = len(pts)
    if n < 2:
        raise ValueError("need at least 2 sample points")
    if n == 2:
        mid = ((pts[0] + pts[1]) / 2).tolist()
        chain = [pts[0].tolist(), mid, pts[1].tolist()]
        return Path(
            id=_shape_id(id_prefix, "body"),
            points=chain,
            material_id=material_id,
            closed=closed,
        )

    # B-spline midpoint: samples are control points,
    # midpoints between consecutive samples are on-curve.
    # First and last on-curve points are clamped to first/last samples.
    chain: list[list[float]] = [pts[0].tolist()]  # first on-curve
    chain.append(pts[1].tolist())  # first control
    for i in range(1, n - 2):
        chain.append(((pts[i] + pts[i + 1]) / 2).tolist())  # on-curve midpoint
        chain.append(pts[i + 1].tolist())  # control
    chain.append(pts[n - 1].tolist())  # last on-curve

    return Path(
        id=_shape_id(id_prefix, "body"),
        points=chain,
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
    """Arbitrary f(x) as a smooth Bezier chain.

    *fn* — callable ``float -> float``.
    """
    import numpy as np

    xs = np.linspace(x_range[0], x_range[1], samples)
    ys = np.array([fn(x) for x in xs])
    pts = np.column_stack([xs, ys]).tolist()
    return path_from_samples(pts, material_id, id_prefix=id_prefix)
