"""Join modes of a polygon, on a thick arc of flat facets used as a mirror.

With sharp joins the mirror is a set of flat pieces, and a parallel beam comes
back in as many directions as it has facets. With smooth joins it reflects as
the curve it approximates: every ray leaves as from a circle through its hit
point.
"""

from __future__ import annotations

import math

import numpy as np
import pytest
from _render import headings, make_shot, paths

from anim import PolygonJoinMode, ProjectorLight, opaque_mirror, thick_arc

RADIUS, THICKNESS = 0.5, 0.15


def reflect(side: str, joins: str) -> tuple[np.ndarray, np.ndarray]:
    """Directions a beam is reflected in, and those a true circle would give at the same points."""
    (arc,) = thick_arc(
        (0.0, 0.0), RADIUS, THICKNESS, math.pi / 2, math.pi, "mirror", smooth_angle=1.0
    )
    if joins != "auto":  # auto: what thick_arc sets, smooth along the curve and sharp at the caps
        arc.join_modes = [PolygonJoinMode[joins]] * len(arc.vertices)
    x, dx, r = {
        "concave": (0.9, -1.0, RADIUS - THICKNESS / 2),
        "convex": (-0.9, 1.0, RADIUS + THICKNESS / 2),
    }[side]
    beam = ProjectorLight(id="beam", position=[x, 0.0], direction=[dx, 0.0], source_radius=0.2, spread=0.0)
    s = paths(make_shot([arc], [beam], {"mirror": opaque_mirror(1.0)}, depth=2), 20_000)
    reflected = s[np.abs(s[:, 0] - x) > 1e-5]
    assert len(reflected) == 20_000
    ny = reflected[:, 1] / r
    nx = -np.sqrt(1.0 - ny * ny)
    return headings(reflected), np.stack([dx - 2 * dx * nx * nx, -2 * dx * nx * ny], axis=1)


def error_degrees(actual: np.ndarray, expected: np.ndarray) -> np.ndarray:
    return np.degrees(np.arccos(np.clip((actual * expected).sum(axis=1), -1.0, 1.0)))


@pytest.mark.parametrize("side", ["concave", "convex"])
@pytest.mark.parametrize("joins", ["smooth", "auto"])
def test_smooth_joins_reflect_like_the_curve(side, joins):
    # The odd ray that lands on a vertex may touch the next facet; hence not the maximum.
    assert np.percentile(error_degrees(*reflect(side, joins)), 99.9) < 0.05


@pytest.mark.parametrize("side", ["concave", "convex"])
def test_sharp_joins_reflect_in_one_direction_per_facet(side):
    actual, expected = reflect(side, "sharp")
    assert error_degrees(actual, expected).mean() > 0.5
    _, counts = np.unique(np.round(actual, 3), axis=0, return_counts=True)
    assert np.sort(counts)[-40:].sum() > 0.99 * len(actual)
