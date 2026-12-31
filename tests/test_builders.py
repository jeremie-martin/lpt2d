"""Shapes made by the builders: their geometry, ids and the options they pass on."""

from __future__ import annotations

import math

import pytest

import _lpt2d
from anim import (
    Segment,
    ball_lens,
    biconvex_lens,
    curve,
    double_slit,
    elliptical_lens,
    function_curve,
    grating,
    hemispherical_lens,
    mirror_block,
    mirror_box,
    plano_convex_lens,
    polygon,
    polyline,
    prism,
    rectangle,
    regular_polygon,
    slit,
    thick_arc,
    thick_segment,
    waveguide,
)


def ring_points(shape, center) -> tuple[list[tuple[float, float]], int]:
    """Points of a shape's curved pieces as (radius, angle) about *center*, and its number of straight ones."""
    pieces, closed = _lpt2d.trace_outline(shape)
    assert closed
    points = []
    for x0, y0, x1, y1, x2, y2, w in pieces:
        if w == 0.0:
            continue
        for u in (0.0, 0.1, 0.3, 0.5, 0.7, 0.9):
            b = ((1 - u) ** 2, 2 * w * u * (1 - u), u**2)
            x = (b[0] * x0 + b[1] * x1 + b[2] * x2) / sum(b) - center[0]
            y = (b[0] * y0 + b[1] * y1 + b[2] * y2) / sum(b) - center[1]
            points.append((math.hypot(x, y), math.atan2(y, x)))
    return points, sum(p[6] == 0.0 for p in pieces)


@pytest.mark.parametrize("caps", [(0.0, 0.0), (0.05, 0.08), (0.0, 0.2), (0.2, 0.2), (0.9, 0.9)])
@pytest.mark.parametrize("sweep", [0.3, 1.5, 4.0])
def test_thick_arc_is_a_ring_with_rounded_corners(caps, sweep):
    """Every curved piece is on one of the two circles, or on a circle of a cap's radius that
    touches the ring's side and its straight end: where the sides end, not before."""
    center, middle, half, first = (1.0, -0.5), 2.0, 0.2, 0.25
    arc = thick_arc(center, middle, 2 * half, first, sweep, "glass", end_cap_radii=caps)
    points, straight = ring_points(arc, center)
    caps = [min(c, half) for c in caps]
    assert straight == sum(c < half for c in caps)  # full caps leave no straight end
    for r, a in points:
        along = math.remainder(a - first - sweep / 2, math.tau) + sweep / 2
        off = min(abs(r - middle - half), abs(r - middle + half))
        for cap, from_end in zip(caps, (along, sweep - along), strict=True):
            if cap == 0.0:
                continue
            for side, rounding in (
                (middle + half, middle + half - cap),
                (middle - half, middle - half + cap),
            ):
                turn = math.asin(cap / rounding)
                if from_end < turn and (r > middle) == (side > middle):
                    d = math.sqrt(
                        r * r + rounding**2 - 2 * r * rounding * math.cos(from_end - turn)
                    )
                    off = abs(d - cap)
        assert off < 3e-6


def test_a_corner_asked_for_all_goes_to_every_vertex_without_its_own():
    square = [(0.0, 0.0), (1.0, 0.0, "smooth"), (1.0, 1.0, 0.5), (0.0, 1.0)]
    assert polygon(square, "glass").vertices == square
    assert polygon(square, "glass", corner_radius=0.25).vertices == [
        (0.0, 0.0, 0.25), (1.0, 0.0, "smooth"), (1.0, 1.0, 0.5), (0.0, 1.0, 0.25),
    ]  # fmt: skip
    assert polygon(square, "glass", smooth=True).vertices == [
        (0.0, 0.0, "smooth"), (1.0, 0.0, "smooth"), (1.0, 1.0, 0.5), (0.0, 1.0, "smooth"),
    ]  # fmt: skip
    # The ends of an open line have no corner.
    line = polyline([(0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)], "glass", corner_radius=0.25)
    assert not line.closed
    assert line.vertices == [(0.0, 0.0), (1.0, 0.0, 0.25), (1.0, 1.0, 0.25), (0.0, 1.0)]
    assert curve([(0.0, 0.0), (1.0, 0.0), (1.0, 1.0)], "glass").vertices == [
        (0.0, 0.0), (1.0, 0.0, "smooth"), (1.0, 1.0),
    ]  # fmt: skip
    assert all(len(v) == 3 for v in curve([(0, 0), (1, 0), (1, 1)], "glass", closed=True).vertices)
    for shape in (
        rectangle((0.0, 0.0), 2.0, 1.0, "glass", corner_radius=0.25),
        regular_polygon((0.0, 0.0), 1.0, 5, "glass", corner_radius=0.25),
        thick_segment((0.0, 0.0), (1.0, 0.0), 0.5, "glass", corner_radius=0.25),
    ):
        assert shape.closed and [v[2] for v in shape.vertices] == [0.25] * len(shape.vertices)
    with pytest.raises(ValueError):
        polygon(square, "glass", corner_radius=-1.0)
    with pytest.raises(ValueError):
        curve([(0.0, 0.0)], "glass")


def outline_points(shape, per_piece=20):
    """Points along the pieces of a shape's outline."""
    pieces, _ = _lpt2d.trace_outline(shape)
    for x0, y0, x1, y1, x2, y2, w in pieces:
        for k in range(per_piece + 1):
            u = k / per_piece
            b = ((1 - u) ** 2, 2 * w * u * (1 - u), u**2) if w else (1 - u, 0.0, u)
            yield (
                (b[0] * x0 + b[1] * x1 + b[2] * x2) / sum(b),
                (b[0] * y0 + b[1] * y1 + b[2] * y2) / sum(b),
            )


def test_an_open_line_with_a_rounded_corner_is_two_lines_and_an_arc():
    line = polyline([(-1.0, 0.0), (0.0, 0.0), (0.0, 1.0)], "glass", corner_radius=0.25)
    pieces, closed = _lpt2d.trace_outline(line)
    assert not closed and [p[6] != 0.0 for p in pieces] == [False, True, False]
    assert pieces[0][:2] == (-1.0, 0.0) and pieces[0][4:6] == (-0.25, 0.0)
    assert pieces[2][:2] == (0.0, 0.25) and pieces[2][4:6] == (0.0, 1.0)
    arc = list(outline_points(line))[21:42]
    assert [math.hypot(x + 0.25, y - 0.25) for x, y in arc] == pytest.approx([0.25] * 21, abs=1e-6)


def test_a_curve_touches_the_middle_of_every_line_between_its_points():
    points = [(0.0, 0.0), (1.0, 0.2), (1.5, 1.0), (0.5, 1.4), (-0.5, 1.0)]
    pieces, closed = _lpt2d.trace_outline(curve(points, "glass"))
    assert not closed and len(pieces) == 3 and all(p[6] != 0.0 for p in pieces)
    # From the first point, past each point between, to the last; pieces meet half way between two.
    assert pieces[0][:2] == points[0] and pieces[-1][4:6] == points[-1]
    for piece, (a, b) in zip(pieces[1:], zip(points[1:], points[2:], strict=False), strict=False):
        assert piece[:2] == pytest.approx(((a[0] + b[0]) / 2, (a[1] + b[1]) / 2), abs=1e-6)
    assert [p[2:4] for p in pieces] == [pytest.approx(v, abs=1e-6) for v in points[1:4]]


def test_a_waveguide_is_one_band_of_its_width_along_its_line():
    line = [(-1.0, 0.0), (0.0, 0.5), (1.0, 0.0), (1.5, -1.0)]
    band = waveguide(line, 0.2, "glass")
    assert band.closed and len(band.vertices) == 2 * len(line)

    def distance_to_line(x, y):
        best = math.inf
        for (ax, ay), (bx, by) in zip(line, line[1:], strict=False):
            t = ((x - ax) * (bx - ax) + (y - ay) * (by - ay)) / ((bx - ax) ** 2 + (by - ay) ** 2)
            t = min(max(t, 0.0), 1.0)
            best = min(best, math.hypot(x - ax - t * (bx - ax), y - ay - t * (by - ay)))
        return best

    # Every point of its outline but those on the two end caps and in the mitres is half a width away,
    # and none of its long sides is nearer.
    away = [distance_to_line(x, y) for x, y in outline_points(band)]
    assert math.dist(band.vertices[0], line[0]) == pytest.approx(0.1, abs=1e-6)
    assert math.dist(band.vertices[-1], line[0]) == pytest.approx(0.1, abs=1e-6)
    assert sum(abs(d - 0.1) < 1e-6 for d in away) > 0.7 * len(away)
    assert max(away) < 0.1 / math.cos(math.radians(45)) + 1e-6
    with pytest.raises(ValueError):
        waveguide([(0.0, 0.0), (1.0, 0.0), (0.0, 0.0)], 0.2, "glass")


def test_mirror_block_outlines_the_box_with_a_material_per_face():
    faces = mirror_block((1.0, -2.0), 4.0, 2.0, "default", top="top", right="right")
    assert [(f.a, f.b, f.material_id) for f in faces] == [
        ((-1.0, -3.0), (-1.0, -1.0), "default"),
        ((-1.0, -1.0), (3.0, -1.0), "top"),
        ((3.0, -1.0), (3.0, -3.0), "right"),
        ((3.0, -3.0), (-1.0, -3.0), "default"),
    ]
    for width, height in [(0.0, 1.0), (1.0, -1.0)]:
        with pytest.raises(ValueError):
            mirror_block((0.0, 0.0), width, height, "mirror")


@pytest.mark.parametrize(
    ("shapes", "ids"),
    [
        (mirror_box(1.0, 0.5, "m", id_prefix="x"), "x_bottom x_top x_left x_right"),
        (double_slit((0.0, 0.0), 4.0, 0.3, 1.0, "m", id_prefix="x"), "x_barrier_0 x_barrier_1 x_barrier_2"),
        ([biconvex_lens((0.0, 0.0), 0.4, 0.1, 0.8, 0.8, "m", id="x")], "x"),
        ([waveguide([(-1.0, 0.0), (0.0, 0.5), (1.0, 0.0)], 0.2, "m", id="x")], "x"),
        ([curve([[0, 0], [0.5, 1], [1, 0]], "m", id="x")], "x"),
        ([ball_lens((0.0, 0.0), 0.3, "m", id="x")], "x"),
        ([elliptical_lens((0.0, 0.0), 0.3, 0.2, "m", id="x")], "x"),
        ([thick_arc((0.0, 0.0), 1.0, 0.2, 0.0, 1.0, "m", id="x")], "x"),
        ([prism((0.0, 0.0), 0.3, "m", id="x")], "x"),
    ],
    ids=["mirror_box", "double_slit", "biconvex_lens", "waveguide", "curve", "ball", "ellipse", "arc", "prism"],
)  # fmt: skip
def test_a_builder_of_one_shape_names_it_and_one_of_several_names_each_part(shapes, ids):
    assert [s.id for s in shapes] == ids.split()


def test_function_curve_follows_the_function():
    """It passes through the graph where it was sampled and stays close to it between."""
    shape = function_curve(math.sin, (0.0, 2.0 * math.pi), "glass", samples=16)
    on_graph = [v for v in shape.vertices if len(v) == 2]
    assert len(on_graph) == 17
    assert [y for _, y in on_graph] == pytest.approx([math.sin(x) for x, _ in on_graph], abs=1e-6)
    fitted = list(outline_points(shape))
    assert fitted[0] == pytest.approx((0.0, 0.0), abs=1e-6)
    assert fitted[-1] == pytest.approx((2.0 * math.pi, 0.0), abs=1e-5)
    assert max(abs(y - math.sin(x)) for x, y in fitted) < 2e-3


def on_outline(pieces, u):
    """The point at u of each piece of an outline, and whether the piece is curved."""
    for x0, y0, x1, y1, x2, y2, w in pieces:
        if w == 0.0:
            yield (x0 + u * (x2 - x0), y0 + u * (y2 - y0)), False
        else:
            b = ((1 - u) ** 2, 2 * w * u * (1 - u), u**2)
            yield (
                (
                    (b[0] * x0 + b[1] * x1 + b[2] * x2) / sum(b),
                    (b[0] * y0 + b[1] * y1 + b[2] * y2) / sum(b),
                ),
                True,
            )


@pytest.mark.parametrize(
    ("lens", "left", "right", "straight", "height"),
    [
        # Faces of radius 0.8 and 0.5 with vertices at -0.05 and 0.05, a top and a bottom edge.
        (biconvex_lens((0.2, -0.1), 0.4, 0.1, 0.8, 0.5, "glass"), (0.95, 0.8), (-0.25, 0.5), 2, 0.4),
        # The faces meet at the edge: no straight piece at all.
        (biconvex_lens((0.2, -0.1), 0.6, 2.0 * (0.5 - 0.4), 0.5, 0.5, "glass"), (0.6, 0.5), (-0.2, 0.5), 0, 0.6),
        (plano_convex_lens((0.2, -0.1), 0.4, 0.1, 0.5, "glass"), None, (-0.25, 0.5), 3, 0.4),
        (plano_convex_lens((0.2, -0.1), 0.4, 0.1, 0.5, "glass", curved_side="left"), (0.65, 0.5), None, 3, 0.4),
        (hemispherical_lens((0.2, -0.1), 0.3, "glass"), None, (0.05, 0.3), 1, 0.6),
    ],
    ids=["biconvex", "pointed", "plano_convex", "convex_plano", "hemisphere"],
)  # fmt: skip
def test_a_lens_is_one_closed_shape_whose_curved_faces_are_circles(
    lens, left, right, straight, height
):
    """Each face given as (x of its centre, radius), None for a flat one. The lens is centred on
    (0.2, -0.1): every curved piece lies on the circle of the face on its side, flat pieces are the
    edges and the flat face, the faces stand at the thickness asked for on the axis, and the lens
    is as high as its aperture."""
    pieces, closed = _lpt2d.trace_outline(lens)
    assert closed
    assert sum(1 for _, curved in on_outline(pieces, 0.5) if not curved) == straight
    faces = [face for face in (left, right) if face is not None]
    for u in (0.0, 0.3, 0.5, 0.9, 1.0):
        for (x, y), curved in on_outline(pieces, u):
            if curved:
                assert min(abs(math.hypot(x - c, y + 0.1) - r) for c, r in faces) < 2e-6
    xs = [x for u in (0.0, 0.5, 1.0) for (x, y), _ in on_outline(pieces, u)]
    ys = [y for u in (0.0, 1.0) for (x, y), _ in on_outline(pieces, u)]
    for face, x in ((left, min(xs)), (right, max(xs))):
        if face is not None:
            assert x == pytest.approx(face[0] + math.copysign(face[1], x - 0.2), abs=2e-6)
    assert (min(ys) + 0.1, max(ys) + 0.1) == pytest.approx((-height / 2, height / 2), abs=2e-6)


def test_lens_faces_that_cannot_be_built_are_refused():
    with pytest.raises(ValueError, match="semi-aperture"):
        biconvex_lens((0.0, 0.0), 1.0, 0.2, 0.4, 0.4, "glass")
    with pytest.raises(ValueError, match="closes before the edge"):
        biconvex_lens((0.0, 0.0), 0.6, 0.1, 0.5, 0.5, "glass")
    with pytest.raises(ValueError, match="curved_side"):
        plano_convex_lens((0.0, 0.0), 0.4, 0.1, 0.5, "glass", curved_side="top")


@pytest.mark.parametrize("thickness", [0.0, 0.05])
@pytest.mark.parametrize(
    ("barrier", "openings"),
    [
        (lambda t: slit((0.5, 0.0), 4.0, 0.3, "wall", t), [(0.35, 0.65)]),
        (lambda t: double_slit((0.5, 0.0), 4.0, 0.3, 1.0, "wall", t), [(-0.15, 0.15), (0.85, 1.15)]),
        (lambda t: grating((0.5, 0.0), 3, 0.5, 0.1, 4.0, "wall", t), [(-0.05, 0.05), (0.45, 0.55), (0.95, 1.05)]),
    ],
    ids=["slit", "double_slit", "grating"],
)  # fmt: skip
def test_barriers_cover_their_width_but_for_their_openings(barrier, openings, thickness):
    """Along the barrier's line, from x = -1.5 to 2.5, the parts leave open exactly the openings."""
    spans = []
    for part in barrier(thickness):
        pieces, _ = _lpt2d.trace_outline(part)
        xs = [x for p in pieces for x in (p[0], p[4])]
        ys = [y for p in pieces for y in (p[1], p[5])]
        assert max(ys) - min(ys) == pytest.approx(thickness, abs=1e-6)
        spans.append((min(xs), max(xs)))
    spans.sort()
    assert spans[0][0] == pytest.approx(-1.5) and spans[-1][1] == pytest.approx(2.5)
    gaps = [(a[1], b[0]) for a, b in zip(spans, spans[1:], strict=False)]
    assert [x for gap in gaps for x in gap] == pytest.approx(
        [x for gap in openings for x in gap], abs=1e-6
    )


def test_a_barrier_is_the_same_at_any_size():
    small = double_slit((0.0, 0.0), 1e-6, 1e-7, 3e-7, "m")
    large = double_slit((0.0, 0.0), 1.0, 0.1, 0.3, "m")
    assert [part.id for part in small] == [part.id for part in large] and len(small) == 3
    for a, b in zip(small, large, strict=True):
        assert isinstance(a, Segment) and isinstance(b, Segment)
        assert (1e6 * a.a[0], 1e6 * a.b[0]) == pytest.approx((b.a[0], b.b[0]))
    # Openings at both ends leave no bar there.
    assert len(grating((0.0, 0.0), 3, 0.5, 0.1, 1.1, "m")) == 2
    with pytest.raises(ValueError, match="apart from each other"):
        double_slit((0.0, 0.0), 1.0, 0.3, 0.2, "m")
    with pytest.raises(ValueError, match="apart from each other"):
        slit((0.0, 0.0), 1.0, 1.5, "m")


def test_a_rounded_waveguide_keeps_its_width_through_a_bend():
    """The two sides turn about one centre: the inner on a circle half a width smaller than the
    line's, the outer on one half a width larger."""
    band = waveguide([(0, 0), (2, 0), (2, 2)], 0.2, "glass", corner_radius=0.5)
    corners = sorted(v[2] for v in band.vertices if len(v) == 3)
    assert corners == pytest.approx([0.4, 0.6])
    pieces, closed = _lpt2d.trace_outline(band)
    arcs = [p for p in pieces if p[6] > 0.0]
    assert closed and len(arcs) == 2
    for x0, y0, _, _, x2, y2, _ in arcs:  # both arcs are about (1.5, 0.5)
        assert math.hypot(x0 - 1.5, y0 - 0.5) == pytest.approx(
            math.hypot(x2 - 1.5, y2 - 0.5), abs=1e-6
        )
    assert sorted(math.hypot(a[0] - 1.5, a[1] - 0.5) for a in arcs) == pytest.approx(
        [0.4, 0.6], abs=1e-6
    )
    # A bend tighter than half the width leaves the inner side its sharp corner.
    tight = waveguide([(0, 0), (2, 0), (2, 2)], 0.2, "glass", corner_radius=0.05)
    assert [v[2] for v in tight.vertices if len(v) == 3] == pytest.approx([0.15])


def test_function_curve_asks_for_no_value_outside_its_range():
    graph = function_curve(math.sqrt, (0.0, 1.0), "glass", samples=8)
    assert graph.vertices[0] == (0.0, 0.0) and graph.vertices[-1] == (1.0, 1.0)


def test_a_corner_for_all_is_one_kind():
    with pytest.raises(ValueError, match="smooth or rounded"):
        polygon([(0, 0), (1, 0), (0, 1)], "glass", corner_radius=0.1, smooth=True)
