"""The fill of a closed path as it is drawn (docs/FILL_SEMANTICS.md), against its outline."""

from __future__ import annotations

import math

import numpy as np
import pytest
from _render import make_shot, pixels, render, shown, unshown

import _lpt2d
from anim import Camera2D, Circle, Look, Path, SegmentLight, curve, diffuse, glass, mirror

LOOK = Look(exposure=0.0)  # a fill is then the light it shows as
DITHER = 1.6  # how far a pixel may be from its level: up to 1 by the dither, a half by rounding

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
# Seven teeth 0.2 wide and 2.2 high on a bar 3 by 0.4: no point of it sees all the others.
COMB = [(0.0, 0.0), (3.0, 0.0), (3.0, 0.4)] + [
    point
    for i in reversed(range(7))
    for x in [0.1 + 0.4 * i]
    for point in [(x + 0.2, 0.4), (x + 0.2, 2.6), (x, 2.6), (x, 0.4)]
] + [(0.0, 0.4)]  # fmt: skip
# Ground under a wavy line, as a smooth curve past forty points: thousands of short sides.
WAVE = curve(
    [(3.0 * i / 40, 1.6 + 0.6 * math.sin(7.0 * i / 40) + 0.3 * math.sin(31.0 * i / 40)) for i in range(41)]
    + [(3.0, 0.0), (0.0, 0.0)],
    "fill",
    closed=True,
    id="wave",
)  # fmt: skip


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
        (COMB, 3.0 * 0.4 + 7 * 0.2 * 2.2),
        (WAVE, None),
    ],
    ids=["sharp", "rounded", "reflex corner", "a radius per corner", "clockwise", "comb", "wave"],
)
def test_a_closed_path_is_filled_inside_its_outline_once_and_nowhere_else(
    vertices, expected
) -> None:
    """Every pixel inside the outline that is traced shows the fill, none more than it, and every
    pixel outside shows nothing; what the pixels hold in all is the area of the outline."""
    path = (
        vertices
        if isinstance(vertices, Path)
        else Path(id="p", vertices=vertices, closed=True, material_id="fill")
    )
    shot = make_shot(
        [path],
        [],
        {"fill": diffuse(0.5, fill=0.4)},
        rays=0,
        size=(200, 200),
        exposure=0.0,
    )
    shot.camera = Camera2D(bounds=[-0.5, -0.5, 3.5, 3.5])
    drawn = pixels(render(shot))[..., 0].astype(float)
    full = shown(np.full(3, 0.4), LOOK)[0]

    # The outline as it is traced, its curved pieces as 48 straight ones.
    pieces, closed = _lpt2d.trace_outline(path)
    assert closed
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
    boundary = np.array(boundary)
    after = np.roll(boundary, -1, axis=0)
    area = 0.5 * abs(np.sum(boundary[:, 0] * after[:, 1] - after[:, 0] * boundary[:, 1]))
    if expected is not None:
        assert area == pytest.approx(expected, rel=2e-4)

    # Which pixel centres the outline holds: those a line to the right leaves through an odd number of sides.
    centres = -0.5 + 4.0 * (np.arange(200) + 0.5) / 200
    x, y = np.meshgrid(centres, centres[::-1])
    inside = np.zeros(x.shape, bool)
    for (ax, ay), (bx, by) in zip(boundary, after, strict=True):
        if ay != by:
            inside ^= ((ay > y) != (by > y)) & (x < ax + (y - ay) * (bx - ax) / (by - ay))

    # The pixels the outline passes through, and their neighbours: there a pixel is part filled.
    edge = np.zeros(x.shape, bool)
    for a, b in zip(boundary, after, strict=True):
        steps = np.linspace(0.0, 1.0, 2 + int(np.hypot(*(b - a)) / 0.005))[:, None]
        column, row = ((a + steps * (b - a) + [0.5, -3.5]) * [50.0, -50.0]).astype(int).T
        edge[np.clip(row, 0, 199), np.clip(column, 0, 199)] = True
    grown = np.pad(edge, 1, constant_values=False)
    edge = np.logical_or.reduce(
        [grown[1 + dy : 201 + dy, 1 + dx : 201 + dx] for dy in (-1, 0, 1) for dx in (-1, 0, 1)]
    )

    assert drawn.max() <= full + DITHER
    assert (np.abs(drawn[inside & ~edge] - full) <= DITHER).all()
    assert (drawn[~inside & ~edge] == 0).all()
    assert (inside & ~edge).sum() > 0.3 * inside.sum()  # enough of it is judged
    assert unshown(drawn, LOOK).sum() / 0.4 * (4.0 / 200) ** 2 == pytest.approx(area, rel=3e-3)


def test_a_body_is_filled_by_its_material_and_not_by_its_surface() -> None:
    def drawn(**surface):
        disc = Circle(id="disc", radius=0.5, material_id="body", **surface)
        materials = {"body": glass(1.5, fill=0.2), "coat": mirror(1.0, fill=0.4)}
        return pixels(render(make_shot([disc], [], materials, rays=0, exposure=0.0)))

    np.testing.assert_array_equal(drawn(surface_id="coat"), drawn())


def test_fills_of_shapes_that_overlap_add_up() -> None:
    """Two outlines and a circle, each over part of the others: every pixel holds the fill of
    each shape it is in, once. One outline's count of turns is not left for the next."""
    shapes = [
        Path(id="l", vertices=rounded(L_SHAPE, [0.3] * 6), closed=True, material_id="fill"),
        Path(id="comb", vertices=COMB, closed=True, material_id="fill"),
        Circle(id="disc", center=[1.2, 1.2], radius=1.0, material_id="fill"),
    ]
    one = diffuse(0.5, fill=0.2)
    together = make_shot(shapes, [], {"fill": one}, rays=0, size=(200, 200), exposure=0.0)
    together.camera = Camera2D(bounds=[-0.5, -0.5, 3.5, 3.5])
    drawn = unshown(pixels(render(together))[..., 0], LOOK)
    alone = np.zeros_like(drawn)
    for shape in shapes:
        shot = make_shot([shape], [], {"fill": one}, rays=0, size=(200, 200), exposure=0.0)
        shot.camera = Camera2D(bounds=[-0.5, -0.5, 3.5, 3.5])
        alone += unshown(pixels(render(shot))[..., 0], LOOK)
    assert drawn.max() > 0.59  # somewhere all three
    # Near 0.6 a level is 0.004 of light, and the dither moves each of the four images by up to 1.5.
    assert np.abs(drawn - alone).max() <= 0.02


def test_a_plate_with_two_holes_is_filled_beside_them_only() -> None:
    """Both holes are reached from one corner of the plate: what is filled is the plate less the
    two, 98 of its 100 squares."""
    corners = [(0, 0), (1, 1), (1, 2), (2, 2), (2, 1), (1, 1), (0, 0), (4, 1), (4, 2), (5, 2), (5, 1), (4, 1),
               (0, 0), (10, 0), (10, 10), (0, 10)]  # fmt: skip
    plate = Path(
        "m", id="plate", vertices=[(x / 5 - 1, y / 5 - 1) for x, y in corners], closed=True
    )
    shot = make_shot([plate], [], {"m": diffuse(0.5)}, size=(200, 200))
    session = _lpt2d.RenderSession(200, 200)
    try:
        inside = np.array(session.region(shot.to_cpp(), shape="plate")).reshape(200, 200) > 0
    finally:
        session.close()
    expected = np.ones((200, 200), dtype=bool)
    for x in (1, 4):  # pictures are top row first
        expected[200 - 40 : 200 - 20, 20 * x : 20 * x + 20] = False
    assert (inside == expected).all()


@pytest.mark.parametrize(
    "corners",
    [
        # Round the hole the same way as round the outside.
        [(-0.9, -0.9), (0.9, -0.9), (0.9, 0.9), (-0.9, 0.9), (-0.9, -0.9),
         (-0.4, -0.4), (0.5, -0.4), (0.5, 0.5), (-0.4, 0.5), (-0.4, -0.4)],
        # A star of five points: the middle is gone round twice.
        [(0.9 * np.sin(0.8 * np.pi * i), 0.9 * np.cos(0.8 * np.pi * i)) for i in range(5)],
    ],
    ids=["hole", "star"],
)  # fmt: skip
def test_the_inside_of_a_path_is_where_a_ray_is_inside_it(corners) -> None:
    """Glass is what a straight line enters and leaves: what a path goes round twice is outside it,
    in the picture's fill and regions as for the light."""
    glass_star = Path("m", id="shape", vertices=corners, closed=True)
    lamp = SegmentLight(id="lamp", a=[-0.99, -0.99], b=[-0.99, 0.99])
    shot = make_shot(
        [glass_star], [lamp], {"m": glass(1.0, absorption=2.0)}, size=(200, 200), rays=1000
    )
    session = _lpt2d.RenderSession(200, 200)
    try:
        inside = np.array(session.region(shot.to_cpp(), shape="shape")).reshape(200, 200)[::-1] > 0
        paths = np.array(session.trace_paths(shot.to_cpp(), 20_000)).reshape(-1, 12)
    finally:
        session.close()
    # Light fades along a piece of a ray exactly where that is inside.
    middle = (paths[:, 0:2] + paths[:, 2:4]) / 2
    seen = (np.abs(middle) < 0.98).all(axis=1) & (
        np.linalg.norm(paths[:, 2:4] - paths[:, 0:2], axis=1) > 0.05
    )
    column, row = ((middle[seen] + 1.0) * 100).astype(int).T
    fades = paths[seen, 7] < 0.999 * paths[seen, 4]
    assert 0.2 < fades.mean() < 0.8
    assert (inside[row, column] == fades).mean() > 0.98  # but for pixels on an edge
