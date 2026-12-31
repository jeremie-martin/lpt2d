"""Bodies that touch along a line (docs/OUTLINES.md, "Where Bodies Touch").

Two outlines on one line are one interface: between the medium on the one side and the medium on
the other, with one surface on each side. What a ray does there must not depend on which body
comes first in the scene, on the side the ray comes from beyond what is there, on its angle, or on
how rounding placed the points of the one on the line of the other.
"""

from __future__ import annotations

import math

import numpy as np
import pytest
from _render import flux, headings, make_shot, material
from _render import paths as trace
from test_optics import beam, box, fresnel, glass, length, paths, polygon, refract, smoothstep, unit

import _lpt2d
from anim import Camera2D, Path, emissive, thick_arc

TURNS = [
    0.0,
    0.4,
]  # radians: at 0.4 the ends of the shorter side are on the longer's line to rounding


def turned(shape: dict, angle: float) -> dict:
    c, s = math.cos(angle), math.sin(angle)
    vertices = [[c * v[0] - s * v[1], s * v[0] + c * v[1], *v[2:]] for v in shape["vertices"]]
    return shape | {"vertices": vertices}


def side(shape: dict, edge: int, surface: str) -> dict:
    """The shape with a surface on the edge that sets out from vertex `edge`, a sharp one."""
    vertices = [list(v) for v in shape["vertices"]]
    vertices[edge] = [*vertices[edge], 0.0, surface]
    return shape | {"vertices": vertices}


# Side by side, touching on x = 0 for |y| < 0.5, where the left one goes on for longer.
LEFT, RIGHT = box(-1.0, -1.0, 0.0, 1.0, "left"), box(0.0, -0.5, 1.0, 0.5, "right")


def across(materials, shapes, incidence, towards, turn, rays=20_000):
    """What a beam at the middle of the contact does there: the share that goes on, the share
    that comes back, and the headings of both, in the frame of the blocks."""
    d = np.array([towards * math.cos(incidence), math.sin(incidence)])
    c, s = math.cos(turn), math.sin(turn)
    back = np.array([[c, -s], [s, c]])  # row vectors
    p = paths(materials, [turned(shape, turn) for shape in shapes],
              [beam(back @ (-0.2 * d), back @ d, radius=0.02)], rays=rays, depth=2)  # fmt: skip
    p = p.copy()
    p[:, 0:2], p[:, 2:4] = p[:, 0:2] @ back, p[:, 2:4] @ back
    met = p[np.abs(p[:, 2]) < 1e-6]
    after = p[np.abs(p[:, 0]) < 1e-6]
    assert len(met) == rays and (length(after) > 1e-3).all()
    way = headings(after)
    on = way[:, 0] * towards > 0.0
    carried = flux(after)
    whole = flux(met).sum()
    return carried[on].sum() / whole, carried[~on].sum() / whole, way[on], way[~on]


@pytest.mark.parametrize("turn", TURNS)
@pytest.mark.parametrize("towards", [1.0, -1.0])
@pytest.mark.parametrize("first", ["left", "right"])
@pytest.mark.parametrize("incidence", [0.0, 0.5, 1.2])
def test_two_glasses_that_touch_have_one_surface_between_them(incidence, first, towards, turn):
    """Fresnel's and Snell's laws for the two indices, beyond the angle at which a film of air
    between them would return all of it too."""
    n = {1.0: (1.5, 1.7), -1.0: (1.7, 1.5)}[towards]
    if n[0] * math.sin(incidence) >= n[1]:
        incidence = 1.0
    shapes = [LEFT, RIGHT] if first == "left" else [RIGHT, LEFT]
    on, back, way, _ = across(
        {"left": glass(1.5), "right": glass(1.7)}, shapes, incidence, towards, turn
    )
    share = fresnel(math.cos(incidence), *n)
    assert back == pytest.approx(share, abs=5 * math.sqrt(share / 20_000) + 1e-4)
    assert on + back == pytest.approx(1.0, abs=1e-5)
    d = np.array([towards * math.cos(incidence), math.sin(incidence)])
    assert np.abs(way - refract(d, (-towards, 0.0), n[0] / n[1])).max() < 5e-6


COATS = {
    "black": material("absorber"),
    "paint": material("diffuse", reflectance=0.6),
    "silver": material("mirror", reflectance=0.8),
    "half": material("splitter", reflectance=0.3),
    "more": material("splitter", reflectance=0.6),
}


@pytest.mark.parametrize("turn", TURNS)
@pytest.mark.parametrize("first", ["left", "right"])
@pytest.mark.parametrize("incidence", [0.0, 1.0])
@pytest.mark.parametrize(
    ("on_left", "on_right", "returned_left", "returned_right"),
    [
        # One coat is the surface from both sides, whichever body it is on.
        ("black", None, 0.0, 0.0), (None, "black", 0.0, 0.0), (None, "paint", 0.6, 0.6),
        (None, "silver", 0.8, 0.8), ("half", None, 0.3, 0.3), (None, "half", 0.3, 0.3),
        # Of two that nothing goes through each body shows its own; one alone hides a splitter.
        ("silver", "black", 0.8, 0.0), ("paint", "silver", 0.6, 0.8),
        ("half", "silver", 0.8, 0.8), ("black", "more", 0.0, 0.0),
        # Of two splitters, the one that reflects more.
        ("half", "more", 0.6, 0.6),
    ],
)  # fmt: skip
def test_coats_on_a_contact(on_left, on_right, returned_left, returned_right, incidence, first, turn):  # fmt: skip
    left = side(LEFT, 1, on_left) if on_left else LEFT
    right = side(RIGHT, 3, on_right) if on_right else RIGHT
    materials = {"left": glass(1.5), "right": glass(1.5), **COATS}
    shapes = [left, right] if first == "left" else [right, left]
    opaque = {"black", "paint", "silver"} & {on_left, on_right}
    for towards, returned in ((1.0, returned_left), (-1.0, returned_right)):
        on, back, way, _ = across(materials, shapes, incidence, towards, turn)
        assert back == pytest.approx(returned, abs=0.018)
        assert on == pytest.approx(0.0 if opaque else 1.0 - returned, abs=0.018)
        if len(way):  # between two pieces of one glass nothing is bent
            d = np.array([towards * math.cos(incidence), math.sin(incidence)])
            assert np.abs(way - d).max() < 5e-6


@pytest.mark.parametrize("turn", TURNS)
@pytest.mark.parametrize("first", ["left", "right"])
@pytest.mark.parametrize("kind", ["black", "silver"])
def test_a_body_that_is_not_glass_stops_light_that_leaves_the_glass_it_touches(kind, first, turn):
    materials = {"left": glass(1.5), "right": COATS[kind]}
    shapes = [LEFT, RIGHT] if first == "left" else [RIGHT, LEFT]
    on, back, _, _ = across(materials, shapes, 0.6, 1.0, turn)
    assert on == 0.0 and back == pytest.approx(0.8 if kind == "silver" else 0.0, abs=0.015)


@pytest.mark.parametrize("small_first", [False, True])
def test_a_body_let_into_another_flush_with_its_side(small_first):
    """Both insides on one side of the line: in the smaller there is the smaller's glass up to it,
    and light leaves from there into air."""
    large, small = box(-1.0, -1.0, 0.0, 1.0, "left"), box(-0.5, -0.5, 0.0, 0.5, "right")
    shapes = [small, large] if small_first else [large, small]
    on, back, way, _ = across({"left": glass(1.3), "right": glass(1.7)}, shapes, 0.5, 1.0, 0.0)
    d = np.array([math.cos(0.5), math.sin(0.5)])
    share = fresnel(math.cos(0.5), 1.7, 1.0)
    assert back == pytest.approx(share, abs=5 * math.sqrt(share / 20_000))
    assert np.abs(way - refract(d, (-1.0, 0.0), 1.7)).max() < 5e-6
    # A mirrored side of the larger closes the smaller too.
    on, back, _, _ = across({"left": glass(1.3), "right": glass(1.7), "silver": material("mirror")},
                            [side(s, 1, "silver") if s is large else s for s in shapes], 0.5, 1.0, 0.0)  # fmt: skip
    assert (on, back) == (0.0, pytest.approx(1.0, abs=1e-5))


def on_the_ring(a: float, b: float, radius: float = 0.8) -> list:
    """The arc of a circle about the origin from one angle to another as a smooth corner."""
    half = 0.5 * (b - a)
    return [
        list(radius * unit(a)),
        [*(radius / math.cos(half) * unit(a + half)), "smooth"],
        list(radius * unit(b)),
    ]


@pytest.mark.parametrize("order", [(0, 1), (1, 0)])
@pytest.mark.parametrize("which", ["whole arcs", "part of an arc", "a ball in its socket"])
def test_curves_that_touch_are_one_surface(which, order):
    """A cemented doublet, a longer curve on a shorter one, and a disc in a hollow of its size:
    of one glass they are one piece of it, straight through; and of two, light is bent once, by
    the ratio of the two."""
    a, b = (-0.6, 0.6) if which != "part of an arc" else (-0.25, 0.7)
    outer = polygon([*on_the_ring(b, a), [1.6, -0.9], [1.6, 0.9]], "right")
    inner = (
        {"type": "circle", "center": [0.0, 0.0], "radius": 0.8, "material_id": "left"}
        if which == "a ball in its socket"
        else polygon([*on_the_ring(-0.6, 0.6), [-0.5, 0.5], [-0.5, -0.5]], "left")
    )
    shapes = [[inner, outer][i] for i in order]
    for n in (1.5, 1.8):
        for towards in (1.0, -1.0):
            x = 0.3 if towards > 0.0 else 1.2
            s = paths({"left": glass(1.5), "right": glass(n)}, shapes,
                      [beam((x, 0.05), (towards, 0.0), radius=0.2)], depth=2)  # fmt: skip
            after = s[np.abs(np.hypot(s[:, 0], s[:, 1]) - 0.8) < 1e-5]
            assert len(after) == 20_000 and (length(after) > 1e-3).all()
            way = headings(after)
            if n == 1.5:
                assert np.abs(way - (towards, 0.0)).max() < 5e-6
                continue
            normal = after[:, 0:2] / 0.8
            on = way[:, 0] * towards > 0.0
            sine = normal[:, 1] * towards
            bent = normal[:, 0] * way[:, 1] - normal[:, 1] * way[:, 0]
            eta = 1.5 / n if towards > 0.0 else n / 1.5
            assert np.abs(bent + eta * sine)[on].max() < 5e-6
            assert on.mean() > 0.95


def test_a_mirror_that_gives_way_round_a_corner_does_so_under_a_body_that_touches_part_of_it():
    """A coat that runs out along a curve, half of it covered: the same shares as uncovered."""
    ring = [*on_the_ring(-0.6, 0.6), [-0.5, 0.5], [-0.5, -0.5]]
    ring[1] = [*ring[1], ""]  # the edge after the curve: the body's own
    ring[0] = [*ring[0], 0.0, "silver"]
    inner = Path(id="in", vertices=[tuple(v) for v in ring], closed=True, material_id="left")
    outer = Path(id="out", vertices=[tuple(v) for v in [*on_the_ring(0.6, 0.0), [1.6, -0.2], [1.6, 0.9]]],
                 closed=True, material_id="right")  # fmt: skip
    materials = {"left": _lpt2d.Material(kind="glass", ior=1.5), "right": _lpt2d.Material(kind="glass", ior=1.5),
                 "silver": _lpt2d.Material(kind="mirror")}  # fmt: skip
    lamp = _lpt2d.PointLight(id="lamp", position=[0.0, 0.0])
    s = trace(make_shot([outer, inner], [lamp], materials, bounces=2), 300_000)
    on = (np.abs(np.hypot(s[:, 0], s[:, 1]) - 0.8) < 1e-5) & (s[:, 0] > 0.0)
    # From the centre every ray meets the curve head on: past it is out, back is mirrored.
    share = (np.arctan2(s[on, 1], s[on, 0]) + 0.6) / 1.2
    outwards = np.sum(headings(s[on]) * s[on, :2], axis=1) > 0.0
    covered = share > 0.5
    bins = np.linspace(0.5, 1.0, 7)
    count, _ = np.histogram(share[covered], bins)
    back, _ = np.histogram(share[covered & ~outwards], bins)
    middle = 0.5 * (bins[1:] + bins[:-1])
    assert count.min() > 1000
    assert back / count == pytest.approx(1.0 - smoothstep(middle), abs=0.06)


@pytest.mark.parametrize("order", [(0, 1), (1, 0)])
@pytest.mark.parametrize(("cover", "shines"), [("right", True), ("silver", False)])
def test_a_side_that_glows_lights_the_glass_against_it_and_not_what_covers_it(order, cover, shines):
    """Of a glowing side touched by a body half as long: that half shines into its glass, or, if
    the body is silvered there, not at all."""
    left = Path(id="l", vertices=[(-1, -1), (0, -1, 0.0, "glow"), (0, 1), (-1, 1)], closed=True, material_id="left")  # fmt: skip
    right = Path(id="r", vertices=[(0, -0.5), (1, -0.5), (1, 0.5), (0, 0.5, 0.0, cover)], closed=True, material_id="right")  # fmt: skip
    materials = {"left": _lpt2d.Material(kind="glass", ior=1.5), "right": _lpt2d.Material(kind="glass", ior=1.5),
                 "glow": emissive(1.0), "silver": _lpt2d.Material(kind="mirror")}  # fmt: skip
    shapes = [[left, right][i] for i in order]
    s = trace(make_shot(shapes, [], materials, bounces=1), 40_000)
    assert (s[:, 0] == 0.0).all() and (headings(s)[:, 0] > 0.0).all()
    held = np.abs(s[:, 1]) < 0.5
    light = flux(s)
    # As much per length as on the bare part, or none.
    assert light[held].sum() / light[~held].sum() == pytest.approx(float(shines), abs=0.02)
    if shines:
        assert s[held, 2].max() < 1.0 + 1e-6  # it is met by the far side


def test_nothing_slips_through_where_a_shorter_side_ends_on_a_longer_one():
    """Light held by bricks of mirror laid in broken bond, turned so that no corner lies on a
    neighbour's line but to rounding: none gets out in sixty reflections."""
    bricks = [
        box(-0.6, -0.7, 0.2, -0.5, "silver"), box(0.2, -0.7, 0.7, -0.5, "silver"),
        box(-0.7, 0.5, -0.1, 0.7, "silver"), box(-0.1, 0.5, 0.7, 0.7, "silver"),
        box(-0.7, -0.7, -0.5, 0.5, "silver"), box(0.5, -0.5, 0.7, 0.5, "silver"),
        box(-0.5, -0.5, 0.0, 0.2, "glass"), box(0.0, -0.5, 0.5, 0.1, "glass"),
    ]  # fmt: skip
    s = paths({"silver": material("mirror"), "glass": glass(1.5)}, [turned(b, 0.4) for b in bricks],
              [beam((0.03, 0.31), (1.0, 0.0), spread=2.0 * math.pi)], rays=50_000, depth=60)  # fmt: skip
    c, k = math.cos(0.4), math.sin(0.4)
    ends = s[:, 2:4] @ np.array([[c, -k], [k, c]])
    assert np.abs(ends).max() < 0.5 + 1e-6


@pytest.mark.parametrize("seed", range(6))
def test_a_block_cut_into_bricks_is_the_block(seed):
    """Glass cut in two again and again, each brick a shape of its own, all turned and in any
    order and some there twice, in a ball of the same glass that is black outside: every ray goes
    straight through all of them to the black."""
    rng = np.random.default_rng(seed)
    bricks = [(-0.8, -0.8, 0.8, 0.8)]
    while len(bricks) < 24:
        x0, y0, x1, y1 = bricks.pop(int(np.argmax([(b[2] - b[0]) * (b[3] - b[1]) for b in bricks])))
        at = rng.uniform(0.3, 0.7)
        if x1 - x0 > y1 - y0:
            x = x0 + at * (x1 - x0)
            bricks += [(x0, y0, x, y1), (x, y0, x1, y1)]
        else:
            y = y0 + at * (y1 - y0)
            bricks += [(x0, y0, x1, y), (x0, y, x1, y1)]
    shapes = [turned(box(*b), 0.3 + seed) for b in bricks]
    shapes += [shapes[i] for i in rng.choice(24, 3, replace=False)]  # the same brick twice
    ball = {"type": "circle", "center": [0.0, 0.0], "radius": 1.5, "material_id": "glass", "surface_id": "black"}  # fmt: skip
    shapes = [shapes[i] for i in rng.permutation(len(shapes))] + [ball]
    way = unit(rng.uniform(0.0, 2.0 * math.pi))
    s = paths({"glass": glass(1.5), "black": material("absorber")}, shapes, [beam((0.0, 0.0), way, radius=0.7)],
              rays=5_000, depth=40)  # fmt: skip
    assert len(s) > 20_000
    assert (
        np.abs(headings(s[length(s) > 1e-3]) - way).max() < 1e-4
    )  # as well as so short a piece tells
    assert (np.abs(np.hypot(s[:, 2], s[:, 3]) - 1.5) < 1e-5).sum() == 5_000


@pytest.mark.parametrize("start", [0.0, 0.3, -2.0])
@pytest.mark.parametrize("centre", [(0.0, 0.0), (800.0, 800.0)])
def test_a_ring_is_glass_all_round_and_without_a_seam(centre, start):
    """An arc of glass that goes all the way round ends on itself, and there is no surface
    there: light goes round for as long as it is followed, wherever the ring is."""
    n, thickness = 1.5, 0.1
    ring = thick_arc(centre, 0.5, thickness, start, math.tau, "glass")
    lamp = _lpt2d.ProjectorLight(id="lamp", position=[centre[0], centre[1] + 0.5], direction=[1.0, 0.0],
                                 source_radius=0.0, spread=0.0)  # fmt: skip
    shot = make_shot([ring], [lamp], {"glass": _lpt2d.Material(kind="glass", ior=n)}, bounces=60)
    shot.camera = Camera2D(center=list(centre), width=2.0)
    s = trace(shot, 200)
    # Beyond the critical angle on the outside, it is held: no piece ends in air.
    assert len(s) == 200 * 60
    assert np.hypot(*(s[:, 2:4] - centre).T).max() < 0.55 + 2e-3


@pytest.mark.parametrize("name", ["a", "z"])
@pytest.mark.parametrize("reverse", [False, True])
def test_coincident_coats_show_the_brighter_one_regardless_of_name_or_order(name, reverse):
    disc = dict(center=(0, 0), radius=0.5, material_id="glass")
    lamp = _lpt2d.Circle(id="lamp", surface_id=name, **disc)
    dark = _lpt2d.Circle(id="dark", surface_id="black", **disc)
    materials = {
        "glass": _lpt2d.Material(kind="glass"),
        name: emissive(1.0),
        "black": _lpt2d.Material(kind="absorber"),
    }

    def power(shapes):
        return flux(trace(make_shot(shapes, [], materials, bounces=1), 64)).sum()

    alone = power([lamp])
    assert alone > 0
    assert power([dark, lamp] if reverse else [lamp, dark]) == pytest.approx(alone)


def test_equal_glass_regions_choose_the_same_medium_in_either_order():
    # From inside two coincident discs, refract once, from the higher index to air.
    discs = [dict(type="circle", center=[0, 0], radius=1, material_id=m) for m in ("a", "b")]
    for shapes in (discs, discs[::-1]):
        s = paths(
            {"a": glass(1.3), "b": glass(1.6)}, shapes, [beam((0, 0.25), (1, 0))], rays=64, depth=2
        )
        out = s[s[:, 2] > 1]
        assert len(out) > 48
        way = headings(out)
        assert way[:, 0] * out[:, 1] - way[:, 1] * out[:, 0] == pytest.approx(
            1.6 * out[:, 1], abs=1e-5
        )
