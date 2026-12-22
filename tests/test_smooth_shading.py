"""Smooth and sharp corners of a polygon, on a curved mirror.

A thick arc is a polygon whose curved sides are smooth corners: it reflects a
beam exactly as the circle it is. The same vertices with sharp corners are a
few flat mirrors, and send the beam back in one direction each.
"""

from __future__ import annotations

import math

import numpy as np
import pytest
from _render import headings, make_shot, paths

from anim import PolygonJoinMode, ProjectorLight, opaque_mirror, thick_arc

RADIUS, THICKNESS = 0.5, 0.15


def reflect(side: str, sharp: bool = False) -> tuple[np.ndarray, np.ndarray]:
    """Directions a beam is reflected in, and those a true circle would give at the same points."""
    (arc,) = thick_arc((0.0, 0.0), RADIUS, THICKNESS, math.pi / 2, math.pi, "mirror")
    if sharp:
        arc.join_modes = [PolygonJoinMode.sharp] * len(arc.vertices)
    x, dx, r = {
        "concave": (0.9, -1.0, RADIUS - THICKNESS / 2),
        "convex": (-0.9, 1.0, RADIUS + THICKNESS / 2),
    }[side]
    beam = ProjectorLight(
        id="beam", position=[x, 0.0], direction=[dx, 0.0], source_radius=0.2, spread=0.0
    )
    s = paths(make_shot([arc], [beam], {"mirror": opaque_mirror(1.0)}, depth=2), 20_000)
    reflected = s[np.abs(s[:, 0] - x) > 1e-5]
    assert len(reflected) == 20_000
    if not sharp:  # every ray was turned back on the circle itself
        assert np.hypot(reflected[:, 0], reflected[:, 1]) == pytest.approx(r, abs=2e-6)
    ny = reflected[:, 1] / r
    nx = -np.sqrt(1.0 - ny * ny)
    return headings(reflected), np.stack([dx - 2 * dx * nx * nx, -2 * dx * nx * ny], axis=1)


def error_degrees(actual: np.ndarray, expected: np.ndarray) -> np.ndarray:
    return np.degrees(np.arccos(np.clip((actual * expected).sum(axis=1), -1.0, 1.0)))


@pytest.mark.parametrize("side", ["concave", "convex"])
def test_thick_arc_reflects_as_its_circle(side):
    assert error_degrees(*reflect(side)).max() < 0.002


@pytest.mark.parametrize("side", ["concave", "convex"])
def test_sharp_corners_reflect_in_one_direction_per_facet(side):
    actual, expected = reflect(side, sharp=True)
    assert error_degrees(actual, expected).mean() > 0.5
    assert len(np.unique(np.round(actual, 3), axis=0)) <= 12
