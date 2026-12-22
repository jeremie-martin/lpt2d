"""The triangles that fill a polygon (docs/FILL_SEMANTICS.md), against the area of its outline."""

from __future__ import annotations

import math

import pytest

import _lpt2d


def _polygon_area(vertices: list[tuple[float, float]]) -> float:
    area2 = 0.0
    for i, a in enumerate(vertices):
        b = vertices[(i + 1) % len(vertices)]
        area2 += a[0] * b[1] - b[0] * a[1]
    return abs(area2) * 0.5


def _triangles_area(vertices: list[tuple[float, float]], indices: list[int]) -> float:
    total = 0.0
    for i in range(0, len(indices), 3):
        a = vertices[indices[i]]
        b = vertices[indices[i + 1]]
        c = vertices[indices[i + 2]]
        total += abs(a[0] * (b[1] - c[1]) + b[0] * (c[1] - a[1]) + c[0] * (a[1] - b[1])) * 0.5
    return total


L_SHAPE = [
    (0.0, 0.0),
    (0.0, 3.0),
    (1.0, 3.0),
    (1.0, 1.0),
    (3.0, 1.0),
    (3.0, 0.0),
]  # area 5, reflex at (1, 1)
CUT = 1.0 - math.pi / 4.0  # what a quarter circle of radius 1 leaves of its unit square


RECTANGLE = [(0.0, 0.0), (2.0, 0.0), (2.0, 1.0), (0.0, 1.0)]


@pytest.mark.parametrize(
    ("vertices", "fields", "expected"),
    [
        (RECTANGLE, {}, 2.0),
        (RECTANGLE, {"corner_radius": 0.2}, 2.0 - 4.0 * CUT * 0.2**2),
        # Five corners lose CUT r^2 each and the reflex one gains it.
        (L_SHAPE, {"corner_radius": 0.3}, 5.0 - 4.0 * CUT * 0.3**2),
        (
            L_SHAPE,
            {"corner_radius": 0.4, "corner_radii": [0.3, 0.0, 0.2, 0.3, 0.0, 0.1]},
            5.0 - CUT * (0.3**2 + 0.2**2 + 0.1**2) + CUT * 0.3**2,
        ),
        (L_SHAPE[::-1], {"corner_radius": 0.3}, 5.0 - 4.0 * CUT * 0.3**2),
    ],
    ids=["sharp", "rounded", "reflex corner", "a radius per corner", "clockwise"],
)
def test_fill_covers_the_polygon_as_it_is_traced(vertices, fields, expected) -> None:
    """The triangles a polygon is filled with cover its outline, rounded corners and all, once."""
    polygon = _lpt2d.Polygon(vertices=vertices, material_id="fill", **fields)

    boundary = _lpt2d._polygon_fill_boundary(polygon, arc_segments=48)
    indices = _lpt2d._triangulate_simple_polygon(boundary)

    if fields and vertices is not RECTANGLE:
        assert (1.0, 1.0) not in boundary  # the reflex corner is rounded like the others
    assert len(indices) % 3 == 0
    assert _polygon_area(boundary) == pytest.approx(expected, rel=2e-4)
    assert _triangles_area(boundary, indices) == pytest.approx(expected, rel=2e-4)
