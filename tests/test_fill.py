"""The triangles that fill a closed path (docs/FILL_SEMANTICS.md), against the area of its outline."""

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


def rounded(vertices, radii):
    return [(*v, r) if r else v for v, r in zip(vertices, radii, strict=True)]


@pytest.mark.parametrize(
    ("vertices", "expected"),
    [
        (RECTANGLE, 2.0),
        (rounded(RECTANGLE, [0.2] * 4), 2.0 - 4.0 * CUT * 0.2**2),
        # Five corners lose CUT r^2 each and the reflex one gains it.
        (rounded(L_SHAPE, [0.3] * 6), 5.0 - 4.0 * CUT * 0.3**2),
        (
            rounded(L_SHAPE, [0.3, 0.0, 0.2, 0.3, 0.0, 0.1]),
            5.0 - CUT * (0.3**2 + 0.2**2 + 0.1**2) + CUT * 0.3**2,
        ),
        (rounded(L_SHAPE, [0.3] * 6)[::-1], 5.0 - 4.0 * CUT * 0.3**2),
    ],
    ids=["sharp", "rounded", "reflex corner", "a radius per corner", "clockwise"],
)
def test_fill_covers_the_path_as_it_is_traced(vertices, expected) -> None:
    """The triangles a closed path is filled with cover its outline, rounded corners and all, once."""
    path = _lpt2d.Path(vertices=vertices, closed=True, material_id="fill")
    pieces, closed = _lpt2d.trace_outline(path)
    assert closed
    # The outline as the renderer cuts it for the fill: 48 points to a curved piece.
    boundary = []
    for x0, y0, x1, y1, x2, y2, w in pieces:
        for i in range(48 if w else 1):
            u = i / 48
            b = ((1 - u) ** 2, 2 * w * u * (1 - u), u**2) if w else (1.0, 0.0, 0.0)
            boundary.append(
                (
                    (b[0] * x0 + b[1] * x1 + b[2] * x2) / sum(b),
                    (b[0] * y0 + b[1] * y1 + b[2] * y2) / sum(b),
                )
            )
    indices = _lpt2d._triangulate_simple_polygon(boundary)

    if len(vertices) == 6 and len(vertices[3]) == 3:
        assert (1.0, 1.0) not in boundary  # the reflex corner is rounded like the others
    assert len(indices) % 3 == 0
    assert _polygon_area(boundary) == pytest.approx(expected, rel=2e-4)
    assert _triangles_area(boundary, indices) == pytest.approx(expected, rel=2e-4)
