"""How much light there is, and where it goes.

The laws a single ray obeys are checked in `test_optics.py`. Here are the
properties of all the rays together: lights add up, the amount of light does
not depend on how it is sampled, walls take their share at each bounce, and
sources shine the way their shape says.
"""

from __future__ import annotations

import math

import numpy as np
import pytest
from _render import flux, headings, light, make_shot, paths

from anim import (
    Arc,
    Circle,
    Ellipse,
    Group,
    PointLight,
    ProjectorLight,
    Segment,
    SegmentLight,
    Transform2D,
    absorber,
    diffuse,
    emissive,
    glass,
    mirror_box,
    opaque_mirror,
    polygon,
    rectangle,
)

GLASS = {"glass": glass(1.5)}
LENS = Circle(id="lens", center=[0.0, 0.0], radius=0.3, material_id="glass")
ABOVE = PointLight(id="above", position=[0.0, 0.6], intensity=1.0)
BELOW = PointLight(id="below", position=[0.0, -0.6], intensity=2.0)


def test_lights_add_up():
    """Two lights together give the sum of each alone, pixel by pixel: adding one dims no other."""
    together, above, below = (
        light(make_shot([LENS], lights, GLASS, rays=1_000_000))
        for lights in ([ABOVE, BELOW], [ABOVE], [BELOW])
    )
    assert np.abs(together - above - below).sum() < 0.02 * together.sum()  # what is left is noise
    assert below.mean() == pytest.approx(2.0 * above.mean(), rel=1e-3)


@pytest.mark.parametrize("line_space", [True, False])
def test_amount_of_light_does_not_depend_on_the_ray_count(line_space):
    """Twenty times the rays is the same light, however they are drawn. (Sums kept in 16-bit floats
    lost the smallest additions and grew darker as rays piled up: half of the light at 200 000 rays
    drawn as quads. That mode is gone.)"""
    few, many = (
        light(make_shot([LENS], [ABOVE], GLASS, rays=n), line_space=line_space).mean()
        for n in (50_000, 1_000_000)
    )
    assert few == pytest.approx(many, rel=2e-3)


def test_image_does_not_depend_on_the_resolution():
    """A finer render averaged down is the coarse one: the light in a place, not in a pixel."""
    coarse, fine = (
        light(make_shot([LENS], [ABOVE], GLASS, rays=1_000_000, size=(n, n))) for n in (120, 480)
    )
    # `read_light` holds length per pixel area, so it does not change with the resolution.
    averaged = fine.reshape(120, 4, 120, 4, 3).mean(axis=(1, 3))
    assert averaged.mean() == pytest.approx(coarse.mean(), rel=1e-3)
    assert np.abs(averaged - coarse).sum() < 0.05 * coarse.sum()


@pytest.mark.parametrize("wall", [opaque_mirror(0.9), diffuse(0.7)], ids=["mirror", "diffuse"])
def test_walls_keep_their_albedo_at_each_bounce(wall):
    """In a closed room the k-th piece of a path carries albedo ** k on average."""
    depth, rays = 10, 100_000
    room = mirror_box(0.9, 0.9, "wall", id_prefix="room")
    lamp = PointLight(id="lamp", position=[0.1, 0.05])
    s = paths(make_shot(room, [lamp], {"wall": wall}, depth=depth), rays)
    expected = (1.0 - wall.albedo**depth) / (1.0 - wall.albedo)
    assert np.abs(s[:, 2:4]).max() < 0.9 + 1e-5  # nothing leaves the room
    assert flux(s).sum() / rays == pytest.approx(expected, rel=0.01)


def test_point_light_shines_evenly_in_all_directions():
    s = paths(make_shot([], [ABOVE]), 100_000)
    angles = np.arctan2(*headings(s).T[::-1])
    counts, _ = np.histogram(angles, bins=36, range=(-math.pi, math.pi))
    assert counts == pytest.approx(np.full(36, len(s) / 36), rel=0.02)


GLOWING = {"glowing": emissive(2.0, absorber())}


@pytest.mark.parametrize(
    "shape",
    [
        Circle(id="s", center=[0.0, 0.0], radius=0.3, material_id="glowing"),
        Ellipse(id="s", center=[0.0, 0.0], semi_a=0.4, semi_b=0.2, material_id="glowing"),
        Arc(id="s", center=[0.0, 0.0], radius=0.4, angle_start=-math.pi / 2, sweep=math.pi, material_id="glowing"),
        rectangle((0.0, 0.0), 0.6, 0.4, "glowing"),
        Segment(id="s", a=[-0.4, 0.0], b=[0.4, 0.0], material_id="glowing"),
        Segment(id="s", a=[0.4, 0.0], b=[-0.4, 0.0], material_id="glowing"),
        SegmentLight(id="s", a=[-0.4, 0.0], b=[0.4, 0.0]),
    ],
    ids=["circle", "ellipse", "arc", "polygon", "segment", "segment reversed", "segment light"],
)  # fmt: skip
def test_extended_sources_shine_on_both_sides(shape):
    """Every shape here is its own mirror image in the x axis, and so is its light."""
    rays = 100_000
    is_light = isinstance(shape, SegmentLight)
    shot = make_shot([] if is_light else [shape], [shape] if is_light else [], GLOWING)
    s = paths(shot, rays)
    leaving = s[np.linalg.norm(s[:, 2:4] - s[:, 0:2], axis=1) > 50.0]  # clear of the scene
    up = headings(leaving)[:, 1] > 0.0
    above, below = flux(leaving[up]).sum(), flux(leaving[~up]).sum()
    assert above > 0.1 * rays
    assert above == pytest.approx(below, rel=0.02)


BEAM = ProjectorLight(
    id="beam", position=[0.0, 0.8], direction=[0.0, -1.0], source_radius=0.5, spread=0.0
)


def assert_same_light(a, b):
    """The same rays, up to float rounding (hence quads: line space rounds at random)."""
    first, second = light(a, line_space=False), light(b, line_space=False)
    assert first.sum() > 0.0
    assert np.abs(first - second).sum() < 0.01 * first.sum()


def test_group_transform_of_an_ellipse_is_exact():
    """Scaled unevenly, turned and moved, a grouped ellipse is the ellipse one works out by hand."""
    turn, (sx, sy), (tx, ty), (cx, cy) = 0.55, (1.8, 0.65), (0.08, -0.03), (0.06, -0.04)
    local = Ellipse(id="e", center=[cx, cy], semi_a=0.18, semi_b=0.09, material_id="glass")
    group = Group(
        id="g",
        transform=Transform2D(translate=[tx, ty], rotate=turn, scale=[sx, sy]),
        shapes=[local],
    )
    x, y = cx * sx, cy * sy
    direct = Ellipse(
        id="e",
        center=[
            x * math.cos(turn) - y * math.sin(turn) + tx,
            x * math.sin(turn) + y * math.cos(turn) + ty,
        ],
        semi_a=0.18 * sx,
        semi_b=0.09 * sy,
        rotation=turn,
        material_id="glass",
    )
    assert_same_light(
        make_shot([], [BEAM], GLASS, groups=[group]), make_shot([direct], [BEAM], GLASS)
    )


def test_polygon_winding_does_not_matter():
    corners = [[-0.4, -0.25], [0.25, -0.1], [0.35, 0.1], [-0.4, 0.25]]
    assert_same_light(
        make_shot([polygon(corners, "glass", id_prefix="p")], [BEAM], GLASS),
        make_shot([polygon(corners[::-1], "glass", id_prefix="p")], [BEAM], GLASS),
    )
