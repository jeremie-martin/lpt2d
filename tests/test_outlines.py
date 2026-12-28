"""What a path is traced as (docs/OUTLINES.md): the pieces of its outline, without a ray.

The tracer's part, a ray meeting those pieces, is in test_optics.py.
"""

from __future__ import annotations

import math

import numpy as np
import pytest

import _lpt2d
from anim import Path, Transform2D


def outline(vertices, closed: bool):
    pieces, is_closed = _lpt2d.trace_outline(
        Path(vertices=vertices, closed=closed, material_id="m")
    )
    assert is_closed == closed
    return np.array(pieces, dtype=np.float32).reshape(-1, 7)


def random_path(rng, closed: bool) -> list:
    """Vertices about a ring, so that the path does not cross itself, each with a corner of any kind."""
    count = int(rng.integers(3, 9))
    angles = np.sort(rng.uniform(0.0, 2.0 * math.pi, count))
    radii = rng.uniform(0.3, 1.0, count)
    vertices = []
    for i, (angle, radius) in enumerate(zip(angles, radii, strict=True)):
        x, y = float(radius * math.cos(angle)), float(radius * math.sin(angle))
        corner = rng.choice(["sharp", "round", "smooth"])
        if not closed and i in (0, count - 1):
            corner = "sharp"
        vertices.append(
            (x, y)
            if corner == "sharp"
            else (x, y, "smooth")
            if corner == "smooth"
            else (x, y, float(rng.uniform(0.01, 0.6)))
        )
    if rng.random() < 0.5:
        vertices.reverse()
    return vertices


def cross(a, b) -> float:
    return float(a[0] * b[1] - a[1] * b[0])


def sampled(pieces, per_piece: int = 24) -> np.ndarray:
    u = np.linspace(0.0, 1.0, per_piece)[None, :, None]
    p0, p1, p2, w = (
        pieces[:, None, 0:2],
        pieces[:, None, 2:4],
        pieces[:, None, 4:6],
        pieces[:, None, 6:7],
    )
    straight = (1.0 - u) * p0 + u * p2
    b0, b1, b2 = (1.0 - u) ** 2, 2.0 * u * (1.0 - u) * w, u**2
    curved = (b0 * p0 + b1 * p1 + b2 * p2) / np.where(w > 0.0, b0 + b1 + b2, 1.0)
    return np.where(w > 0.0, curved, straight).reshape(-1, 2)


@pytest.mark.parametrize("closed", [True, False])
def test_the_pieces_of_a_path_meet_end_to_end_and_none_is_a_leftover(closed):
    """Whatever the corners: each piece starts at the very point the one before ends at, and no
    piece is the sliver that two cuts computed differently would leave between them."""
    rng = np.random.default_rng(7)
    for _ in range(2000):
        vertices = random_path(rng, closed)
        pieces = outline(vertices, closed)
        assert len(pieces) >= (2 if closed else 1)
        following = np.roll(pieces, -1, axis=0) if closed else pieces[1:]
        ending = pieces if closed else pieces[:-1]
        assert np.array_equal(ending[:, 4:6], following[:, 0:2]), vertices
        # What rounding leaves is a few 1e-7 long; the shortest piece these paths call for is far longer.
        assert np.linalg.norm(pieces[:, 4:6] - pieces[:, 0:2], axis=1).min() > 2e-6, vertices
        if not closed:
            assert tuple(pieces[0, 0:2]) == tuple(np.float32(vertices[0][:2]))
            assert tuple(pieces[-1, 4:6]) == tuple(np.float32(vertices[-1][:2]))


def test_each_corner_is_cut_as_its_vertex_says():
    """A rounded corner is a circle of its radius, or of the largest that reaches half way along
    its shorter edge; a smooth one touches both edges and reaches as far as its neighbours leave."""
    rng = np.random.default_rng(11)
    rounded = clamped = smooth = 0
    for _ in range(1000):
        vertices = random_path(rng, True)
        points = np.array([v[:2] for v in vertices], dtype=np.float64)
        x, y = points[:, 0], points[:, 1]
        if np.sum(x * np.roll(y, -1) - np.roll(x, -1) * y) < 0.0:
            vertices, points = vertices[::-1], points[::-1]  # the outline runs counter-clockwise
        pieces = outline(vertices, True).astype(np.float64)
        curved = pieces[pieces[:, 6] > 0.0]
        cut = [i for i, v in enumerate(vertices) if len(v) == 3]
        assert len(curved) == len(cut)
        for piece, i in zip(curved, cut, strict=True):
            vertex, before, after = points[i], points[i - 1], points[(i + 1) % len(points)]
            assert np.allclose(piece[2:4], vertex, atol=1e-6)
            to_start, to_end = piece[0:2] - vertex, piece[4:6] - vertex
            # On the two edges: the piece leaves along one and arrives along the other.
            assert (
                abs(cross(to_start, before - vertex)) < 1e-5
                and np.dot(to_start, before - vertex) > 0.0
            )
            assert (
                abs(cross(to_end, after - vertex)) < 1e-5 and np.dot(to_end, after - vertex) > 0.0
            )
            edge_before, edge_after = (
                np.linalg.norm(before - vertex),
                np.linalg.norm(after - vertex),
            )
            angle = math.acos(np.dot(before - vertex, after - vertex) / (edge_before * edge_after))
            assert piece[6] == pytest.approx(math.sin(0.5 * angle), abs=1e-5)
            reach_start, reach_end = np.linalg.norm(to_start), np.linalg.norm(to_end)
            if vertices[i][2] == "smooth":
                smooth += 1
                for reach, edge, other in ((reach_start, edge_before, vertices[i - 1]),
                                           (reach_end, edge_after, vertices[(i + 1) % len(vertices)])):  # fmt: skip
                    if len(other) == 2:
                        assert reach == pytest.approx(edge, abs=1e-5)
                    elif other[2] == "smooth":
                        assert reach == pytest.approx(0.5 * edge, abs=1e-5)
                    else:
                        assert 0.5 * edge - 1e-5 <= reach < edge
            else:
                assert reach_start == pytest.approx(reach_end, abs=1e-5)
                limit = 0.5 * min(edge_before, edge_after)
                touching = vertices[i][2] / math.tan(
                    0.5 * angle
                )  # where a circle of the radius touches
                if touching <= limit:
                    rounded += 1
                    assert reach_start == pytest.approx(touching, abs=1e-5)
                else:
                    clamped += 1
                    assert reach_start == pytest.approx(limit, abs=1e-5)
    assert min(rounded, clamped, smooth) > 200


def test_a_smooth_vertex_on_a_straight_line_changes_nothing_suddenly():
    """A curve whose points come into line, as in an animation, stays the curve it was tending to:
    the vertex in line is still smooth, and its neighbours still share their edges with it."""

    def curve(lift: float) -> np.ndarray:
        return sampled(
            outline(
                [(0, 0), (1, 0, "smooth"), (2, lift, "smooth"), (3, 1, "smooth"), (4, 1)], False
            ),
            200,
        )

    def apart(a: np.ndarray, b: np.ndarray) -> float:
        return float(np.linalg.norm(a[:, None, :] - b[None, :, :], axis=2).min(axis=1).max())

    in_line, almost = curve(0.0), curve(0.004)
    assert apart(in_line, almost) < 0.01
    assert apart(almost, in_line) < 0.01


@pytest.mark.parametrize(
    "vertices",
    [
        [(0, 0), (1, 0), (1, 0), (1, 1), (0, 1)],  # a vertex twice
        [(0, 0), (1, 0, 0.2), (1, 0, 0.2), (1, 1, "smooth"), (0, 1)],
        [(0, 0), (1, 0, "smooth"), (0, 0, "smooth"), (1, 1), (0, 1)],  # there and back
        [(0, 0), (2, 0, 5.0), (2, 0.1, 5.0), (0, 0.1, 5.0)],  # radii far larger than the edges
        [(0, 0), (1, 0, "smooth"), (0.5, 1, "smooth")],  # no straight part and no sharp corner
    ],
)
def test_awkward_paths_are_still_whole_outlines(vertices):
    for closed in (True, False):
        given = [
            v[:2] if not closed and i in (0, len(vertices) - 1) else v
            for i, v in enumerate(vertices)
        ]
        pieces = outline(given, closed)
        assert np.all(np.isfinite(pieces))
        following = np.roll(pieces, -1, axis=0) if closed else pieces[1:]
        assert np.array_equal((pieces if closed else pieces[:-1])[:, 4:6], following[:, 0:2])
        assert np.all(np.any(pieces[:, 0:2] != pieces[:, 4:6], axis=1))


def test_a_group_scaled_unevenly_holds_the_stretched_outline():
    """Stretching is done to the outline, not to the vertices before their corners are cut: a
    rounded corner becomes the arc of an ellipse, and every point of the shape moves as the
    transform says."""
    path = Path(
        vertices=[(0, 0), (1, 0, 0.3), (1, 1, "smooth"), (0, 1, 0.2)], closed=True, material_id="m"
    )
    transform = Transform2D(translate=(0.5, -0.25), rotate=0.6, scale=(2.0, 0.5))
    plain = sampled(np.array(_lpt2d.trace_outline(path)[0], dtype=np.float32))
    moved = sampled(np.array(_lpt2d.trace_outline(path, transform)[0], dtype=np.float32))
    stretched = plain * np.array([2.0, 0.5])
    c, s = math.cos(0.6), math.sin(0.6)
    expected = stretched @ np.array([[c, s], [-s, c]]) + np.array([0.5, -0.25])
    assert np.abs(moved - expected).max() < 1e-5


def test_each_piece_has_the_surfaces_of_its_edges_whichever_way_the_path_is_written():
    """An edge names its surface at the vertex it sets out from; the curve that cuts a corner goes
    from the surface of the edge before it to that of the edge after it."""
    ring = [(0, 0), (4, 0, 0.5, "a"), (4, 2, "smooth", "b"), (0, 2, 0.3), (-1, 1, 0.0, "c")]
    back = [(0, 0, 0.0, "c"), (-1, 1), (0, 2, 0.3, "b"), (4, 2, "smooth", "a"), (4, 0, 0.5)]
    forth, written_back = (Path(vertices=v, closed=True, material_id="m") for v in (ring, back))

    def described(path, placed):
        pieces = np.array(_lpt2d.trace_outline(path, placed)[0], dtype=np.float32)
        surfaces = _lpt2d.outline_surfaces(path, placed)
        first = np.lexsort(pieces[:, :2].T)[0]  # an outline can start anywhere
        return np.roll(pieces, -first, axis=0), surfaces[first:] + surfaces[:first]

    here = Transform2D()
    assert _lpt2d.outline_surfaces(forth, here) == [
        ("", ""), ("", "a"), ("a", "b"), ("b", ""), ("", ""), ("c", "c"),
    ]  # fmt: skip
    for placed in (here, Transform2D(scale=(-2.0, 1.0))):
        (pieces, surfaces), (others, other_surfaces) = (
            described(path, placed) for path in (forth, written_back)
        )
        np.testing.assert_allclose(pieces, others, atol=1e-6)
        assert surfaces == other_surfaces
    # Where the edges beside a smooth corner are in line, its curve is straight and still goes from
    # the one surface to the other.
    flat = Path(
        vertices=[(0, 0), (1, 0, "smooth", "a"), (2, 0), (1, 1)], closed=True, material_id="m"
    )
    assert _lpt2d.outline_surfaces(flat)[0] == ("", "a")
    # Mirrored, the outline is gone round the other way, and so is every corner.
    assert _lpt2d.outline_surfaces(forth, Transform2D(scale=(-2.0, 1.0))) == [
        pair[::-1] for pair in reversed(_lpt2d.outline_surfaces(forth, here))
    ]


def test_a_path_far_from_the_origin_runs_the_same_way():
    """Its inside is on the left of every piece wherever it stands: what its edges shine to is there."""
    for far in (0.0, 100_000.0):
        square = [(far, far), (far + 1, far), (far + 1, far + 1, 0.0, "top"), (far, far + 1)]
        for vertices in (square, [square[i][:2] for i in (3, 2, 1, 0)]):
            pieces = outline(vertices, True)
            middle = pieces[:, [0, 1]].mean(axis=0)
            for p in pieces:
                assert cross(p[4:6] - p[0:2], middle - p[0:2]) > 0.0


def test_a_mirrored_outline_still_runs_counter_clockwise():
    path = Path(
        vertices=[(0, 0), (1, 0, 0.3), (1, 1, "smooth"), (0, 1)], closed=True, material_id="m"
    )
    pieces, closed = _lpt2d.trace_outline(path, Transform2D(scale=(-1.5, 1.5)))
    pieces = np.array(pieces, dtype=np.float32)
    assert closed and np.array_equal(pieces[:, 4:6], np.roll(pieces, -1, axis=0)[:, 0:2])
    points = sampled(pieces)
    following = np.roll(points, -1, axis=0)
    assert np.sum(points[:, 0] * following[:, 1] - following[:, 0] * points[:, 1]) > 0.0
