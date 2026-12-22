"""Shapes made by the builders: their geometry, ids and the options they pass on."""

from __future__ import annotations

import math

import pytest

import _lpt2d
from anim import (
    PolygonJoinMode,
    biconvex_lens,
    double_slit,
    function_curve,
    mirror_block,
    mirror_box,
    path,
    path_from_samples,
    rectangle,
    regular_polygon,
    thick_arc,
    waveguide,
)

AUTO, SHARP, SMOOTH = PolygonJoinMode.auto, PolygonJoinMode.sharp, PolygonJoinMode.smooth


def test_thick_arc_is_a_ring_sector_with_rounded_caps():
    (arc,) = thick_arc((1.0, -0.5), 2.0, 0.4, 0.25, 1.5, "glass", end_cap_radii=(0.05, 0.08))
    last = len(arc.vertices) - 1
    end = last // 2  # outer side first, from the end cap, then back along the inner one
    caps = {end: 0.05, end + 1: 0.05, 0: 0.08, last: 0.08}
    assert arc.corner_radii == pytest.approx([caps.get(i, 0.0) for i in range(last + 1)])
    assert list(arc.join_modes) == [SHARP if i in caps else SMOOTH for i in range(last + 1)]
    # The four cap corners are on the two circles, at the two angles.
    corners = [arc.vertices[i] for i in (0, end, end + 1, last)]
    assert [math.hypot(x - 1.0, y + 0.5) for x, y in corners] == pytest.approx([2.2, 2.2, 1.8, 1.8])
    assert [math.atan2(y + 0.5, x - 1.0) for x, y in corners] == pytest.approx(
        [1.75, 0.25, 0.25, 1.75]
    )


def test_thick_arc_sides_are_circles():
    """Without rounded caps, every curved piece of its outline lies on one of the two circles."""
    (arc,) = thick_arc((1.0, -0.5), 2.0, 0.4, 0.25, 4.0, "glass")
    pieces, closed = _lpt2d.trace_outline(arc)
    curved = [p for p in pieces if p[6] != 0.0]
    assert closed and len(pieces) == len(curved) + 2  # the two caps are the only straight pieces
    for x0, y0, x1, y1, x2, y2, w in curved:
        for u in (0.0, 0.3, 0.5, 0.9, 1.0):
            b = ((1 - u) ** 2, 2 * w * u * (1 - u), u**2)
            x = (b[0] * x0 + b[1] * x1 + b[2] * x2) / sum(b)
            y = (b[0] * y0 + b[1] * y1 + b[2] * y2) / sum(b)
            r = math.hypot(x - 1.0, y + 0.5)
            assert min(abs(r - 1.8), abs(r - 2.2)) < 2e-6


@pytest.mark.parametrize("n", [4, 5])
def test_polygon_builders_pass_corner_options_on(n):
    options = dict(
        corner_radius=0.25, corner_radii=[0.125] * n, join_modes=[SMOOTH] * n, smooth_angle=1.0
    )
    if n == 4:
        shape = rectangle((0.0, 0.0), 2.0, 1.0, "glass", **options)
    else:
        shape = regular_polygon((0.0, 0.0), 1.0, n, "glass", **options)
    assert len(shape.vertices) == n
    assert {k: list(v) if k.startswith(("corner_radii", "join")) else v
            for k in options for v in [getattr(shape, k)]} == options  # fmt: skip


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
        (mirror_box(1.0, 0.5, "m", id_prefix="x"), "bottom top left right"),
        (
            biconvex_lens((0.0, 0.0), 0.4, 0.1, 0.8, 0.8, "m", id_prefix="x"),
            "left_face top_edge right_face bottom_edge",
        ),
        (double_slit((0.0, 0.0), 4.0, 0.3, 1.0, "m", id_prefix="x"), "barrier_0 barrier_1 barrier_2"),
        (waveguide([(-1.0, 0.0), (0.0, 0.5), (1.0, 0.0)], 0.2, "m", id_prefix="x"), "segment_0 segment_1"),
        ([path([[0, 0], [0.5, 1], [1, 0]], "m", id_prefix="x")], "body"),
    ],
    ids=["mirror_box", "biconvex_lens", "double_slit", "waveguide", "path"],
)  # fmt: skip
def test_builders_name_their_parts(shapes, ids):
    assert [s.id for s in shapes] == [f"x_{part}" for part in ids.split()]


@pytest.mark.parametrize("points", [[[0, 0]], [[0, 0], [1, 1]], [[0, 0]] * 4])
def test_path_needs_whole_bezier_pieces(points):
    with pytest.raises(ValueError):
        path(points, "glass")


def curve(shape, per_piece=20):
    """Points along the quadratic pieces of a path."""
    p = shape.points
    for i in range(0, len(p) - 2, 2):
        for k in range(per_piece + 1):
            t = k / per_piece
            w = ((1 - t) ** 2, 2 * t * (1 - t), t * t)
            yield tuple(sum(w[j] * p[i + j][axis] for j in range(3)) for axis in (0, 1))


def test_function_curve_follows_the_function():
    fitted = list(curve(function_curve(math.sin, (0.0, math.pi), "glass", samples=33)))
    assert fitted[0] == pytest.approx((0.0, 0.0), abs=1e-6)
    assert fitted[-1] == pytest.approx((math.pi, 0.0), abs=1e-6)
    assert max(abs(y - math.sin(x)) for x, y in fitted) < 0.01


@pytest.mark.parametrize("n", [2, 3, 4, 9])
def test_path_from_samples_starts_and_ends_on_the_samples(n):
    samples = [(float(i), float(i % 2)) for i in range(n)]
    fitted = path_from_samples(samples, "glass").points
    assert len(fitted) % 2 == 1
    assert (fitted[0], fitted[-1]) == (samples[0], samples[-1])
