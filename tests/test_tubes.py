"""Bars along a line (`tube`, src/core/tube.h): their outline against the line, and light on them."""

from __future__ import annotations

import math

import numpy as np
import pytest
from _render import flux, headings, make_shot, paths, pixels, render, shown

import _lpt2d
from anim import (
    Arc,
    Circle,
    Ellipse,
    Look,
    Path,
    ProjectorLight,
    Sky,
    curve,
    emissive,
    function_curve,
    glass,
    mirror,
    polygon,
    polyline,
    tube,
)

S = [(-0.5, -0.6), (0.6, -0.6), (0.6, 0.0), (-0.6, 0.0), (-0.6, 0.6), (0.5, 0.6)]
SPIRAL = [
    ((0.1 + 0.035 * a) * math.cos(a), (0.1 + 0.035 * a) * math.sin(a))
    for a in np.linspace(0.0, 14.0, 36)
]
HEART = [
    (0.0, -0.7), (0.9, 0.1, "smooth"), (0.7, 0.8, "smooth"), (0.1, 0.8, "smooth"),
    (0.0, 0.3), (-0.1, 0.8, "smooth"), (-0.7, 0.8, "smooth"), (-0.9, 0.1, "smooth"),
]  # fmt: skip
WAVE = function_curve(lambda x: 0.3 * math.sin(5.0 * x), (-1.0, 1.0), "m")
SQUARE = [(-0.5, -0.5), (0.5, -0.5), (0.5, 0.5), (-0.5, 0.5)]
# The line, the thickness of the bar, and the turns of the line's corners.
SMOOTH = {
    "S": (polyline(S, "m", smooth=True), 0.1),
    "S of arcs": (polyline(S, "m", corner_radius=0.2), 0.1),
    "spiral": (curve(SPIRAL, "m"), 0.1),
    "wave": (WAVE, 0.08),
    "arc": (Arc(material_id="m", center=(0.1, 0.2), radius=0.5, angle_start=1.0, sweep=4.0), 0.3),
    "circle": (Circle(material_id="m", center=(0.1, 0.2), radius=0.5), 0.2),
    "ellipse": (
        Ellipse(material_id="m", center=(0.1, 0.2), semi_a=0.8, semi_b=0.4, rotation=0.3),
        0.1,
    ),
    "bean": (curve([p[:2] for p in HEART], "m", closed=True), 0.06),
}
CORNERED = {
    "letter N": (polyline([(-0.4, -0.6), (-0.4, 0.6), (0.4, -0.6), (0.4, 0.6)], "m"), 0.12),
    "square": (polygon(SQUARE, "m"), 0.1),
    "square clockwise": (polygon(SQUARE[::-1], "m"), 0.1),
    "heart": (polygon(HEART, "m"), 0.06),
}  # fmt: skip
ALL = SMOOTH | CORNERED


def sampled(shape, per_piece: int) -> tuple[np.ndarray, np.ndarray, bool]:
    """Points along each piece a shape is traced as, (piece, place, 2), the direction there, and
    whether the end of the last is the start of the first."""
    if isinstance(shape, Circle):
        shape = Arc(material_id="m", center=shape.center, radius=shape.radius, sweep=math.tau)
    if isinstance(shape, Ellipse):  # an exact ellipse is no outline: as a fine polygon
        t = np.linspace(0.0, math.tau, 4001)
        x, y = shape.semi_a * np.cos(t), shape.semi_b * np.sin(t)
        c, s = math.cos(shape.rotation), math.sin(shape.rotation)
        turn = np.array([[c, s], [-s, c]])
        ahead = np.stack([-shape.semi_a * np.sin(t), shape.semi_b * np.cos(t)], axis=1) @ turn
        return (np.stack([x, y], axis=1) @ turn + np.array(shape.center))[None], ahead[None], True
    pieces = np.array(_lpt2d.trace_outline(shape)[0])
    p0, p1, p2 = pieces[:, None, 0:2], pieces[:, None, 2:4], pieces[:, None, 4:6]
    w = pieces[:, None, 6:7]
    u = np.linspace(0.0, 1.0, per_piece)[None, :, None]
    weight = np.where(w > 0.0, (1 - u) ** 2 + 2 * w * u * (1 - u) + u**2, 1.0)
    conic = (p0 * (1 - u) ** 2 + p1 * 2 * w * u * (1 - u) + p2 * u**2) / weight
    along = w * (1 - u) ** 2 * (p1 - p0) + u * (1 - u) * (p2 - p0) + w * u**2 * (p2 - p1)
    points = np.where(w > 0.0, conic, p0 + u * (p2 - p0))
    return points, np.where(w > 0.0, along, p2 - p0), bool((points[-1, -1] == points[0, 0]).all())


def beside(points: np.ndarray, line) -> tuple[np.ndarray, np.ndarray]:
    """The distance of each point from a line, and the direction to it from the place nearest to
    it: the normal of the line there, or any direction from an end or a corner."""
    places, ahead, _ = sampled(line, 400)
    a, b = places[:, :-1].reshape(-1, 2), places[:, 1:].reshape(-1, 2)
    first, second = ahead[:, :-1].reshape(-1, 2), ahead[:, 1:].reshape(-1, 2)
    ends = np.concatenate([places[:, 0], places[:, -1]])
    far, normal = [], []
    for some in np.array_split(points, max(1, len(points) // 500)):
        # Between two places the line passes the point where what is ahead of it is behind it next.
        before = ((some[:, None] - a) * first).sum(axis=2)
        after = ((some[:, None] - b) * second).sum(axis=2)
        passes = (before >= 0.0) & (after <= 0.0) & (before > after)
        t = np.where(passes, before / np.where(passes, before - after, 1.0), 0.0)[..., None]
        off = np.concatenate([some[:, None] - (a + t * (b - a)), some[:, None] - ends], axis=1)
        away = np.linalg.norm(off, axis=2)
        away[:, : len(a)][~passes] = np.inf
        # A place between two is off the curve by up to 2e-6: too much to choose by.
        chosen = away + np.where(np.arange(away.shape[1]) < len(a), 0.0, 1e-5)
        best = chosen.argmin(axis=1)
        far.append(away[np.arange(len(some)), best])
        normal.append(off[np.arange(len(some)), best] / far[-1][:, None])
    return np.concatenate(far), np.concatenate(normal)


def signed_area(points: np.ndarray) -> float:
    """Of pieces, wherever they lie: what each sweeps about the origin."""
    a, b = points[:, :-1].reshape(-1, 2), points[:, 1:].reshape(-1, 2)
    return 0.5 * float(np.sum(a[:, 0] * b[:, 1] - a[:, 1] * b[:, 0]))


@pytest.mark.parametrize("name", ALL)
def test_a_tube_is_its_thickness_everywhere(name):
    """Its outline is half the thickness from the line, to 1e-4 of the thickness, and holds what a
    bar along the line covers: its length times the thickness, a disc for the two ends, and at a
    corner that turns by a, h^2 (tan(a/2) - a/2) less, where the two arms share the inside."""
    line, thickness = ALL[name]
    half = thickness / 2
    outline, _, _ = sampled(tube(line, thickness, "m"), 9)
    middle, ahead, closed = sampled(line, 400)
    far, _ = beside(outline.reshape(-1, 2), line)
    assert np.abs(far - half).max() < 1e-4 * thickness + 3e-7

    steps = np.diff(middle.reshape(-1, 2), axis=0)
    area = thickness * np.linalg.norm(steps, axis=1).sum() + (0.0 if closed else math.pi * half**2)
    a, b = ahead[:, -1], np.roll(ahead[:, 0], -1, axis=0)
    turns = np.arctan2(a[:, 0] * b[:, 1] - a[:, 1] * b[:, 0], (a * b).sum(axis=1))
    corners = np.abs(turns if closed else turns[:-1])
    corners = corners[corners > 1e-2]
    assert (len(corners) > 0) == (name in CORNERED)
    area -= half**2 * float(np.sum(np.tan(corners / 2) - corners / 2))
    fine, _, _ = sampled(tube(line, thickness, "m"), 200)
    # Beside the corners of the heart the arms are bent, which the last term leaves out.
    assert signed_area(fine) == pytest.approx(area, rel=3e-3 if name == "heart" else 5e-5)


def off_course(bar, line) -> tuple[float, float]:
    """The most that a joint of a bar turns, and the most its direction is off that of the line."""
    points, ahead, _ = sampled(bar, 9)
    ahead /= np.linalg.norm(ahead, axis=2, keepdims=True)
    follows = [int(np.flatnonzero((points[:, 0] == p[-1]).all(axis=1))[0]) for p in points]
    a, b = ahead[:, -1], ahead[follows, 0]
    turns = np.arctan2(a[:, 0] * b[:, 1] - a[:, 1] * b[:, 0], (a * b).sum(axis=1))
    _, normal = beside(points.reshape(-1, 2), line)
    return np.abs(turns).max(), np.abs((normal * ahead.reshape(-1, 2)).sum(axis=1)).max()


@pytest.mark.parametrize("name", SMOOTH)
def test_a_tube_is_smooth_where_its_line_is(name):
    """Each piece sets out in the direction the one before it arrives in, to the rounding of its
    points, and the outline has everywhere the direction of the line beside it."""
    line, thickness = SMOOTH[name]
    joint, off = off_course(tube(line, thickness, "m"), line)
    assert joint < 2e-5
    assert off < 1e-3


def by_ray(pieces: np.ndarray) -> np.ndarray:
    """Every ray's pieces together, in the order it went along them."""
    return pieces[np.argsort(pieces[:, 11], kind="stable")]


def bounces(shot, rays: int):
    """The first pieces of the rays that meet something, and the pieces after them."""
    s = by_ray(paths(shot, rays))
    first = np.flatnonzero((s[:-1, 11] == s[1:, 11]) & (np.r_[-1.0, s[:-2, 11]] != s[:-1, 11]))
    return s[first], s[first + 1]


def test_a_mirror_tube_shows_no_joint():
    """Parallel light on the side of a wave: along the whole of it the direction it leaves in turns
    no faster than the bend of the bar allows. A flat facet, or a corner, would make it jump."""
    thickness = 0.08
    bar = tube(WAVE, thickness, "silver")
    beam = ProjectorLight(id="b", position=[0.0, 0.9], direction=[0.0, -1.0], source_radius=0.98)
    beam.spread = 0.0
    came, left = bounces(make_shot([bar], [beam], {"silver": mirror(1.0)}), 40_000)
    came, left = came[left[:, 1] > -0.5], left[left[:, 1] > -0.5]
    assert len(left) > 39_000
    order = np.argsort(left[:, 0])
    out = headings(left)[order]
    met = left[order, 0:2]
    angle = np.unwrap(np.arctan2(out[:, 1], out[:, 0]))
    step = np.linalg.norm(np.diff(met, axis=0), axis=1)
    assert step.max() < 1e-3  # all of it is judged
    # The line is y = 0.3 sin 5 x: it bends most, by 7.5, at its crests; the hollow side of the
    # bar, half a thickness nearer the centre, by 1 / (1 / 7.5 - 0.04). A mirror doubles a turn.
    most = 2.0 / (1.0 / 7.5 - thickness / 2)
    assert (np.abs(np.diff(angle)) - 1.02 * most * step).max() < 3e-5
    assert np.ptp(angle) > 3.0  # and it does turn


@pytest.mark.parametrize("name", ["S", "circle"])
def test_a_mirror_tube_reflects_all_round_as_a_true_offset_curve(name):
    """Light from every side, on every part of the bar: by the mirror law, about the line from the
    nearest place of the middle line to where it falls."""
    line, thickness = SMOOTH[name]
    bar = tube(line, thickness, "silver")
    shot = make_shot([bar], [], {"silver": mirror(1.0)})
    shot.scene.sky = Sky(1.0)
    came, left = bounces(shot, 60_000)
    far, normal = beside(left[:, 0:2], line)
    into, out = headings(came), headings(left)
    assert np.abs(far - thickness / 2).max() < 1e-4 * thickness + 1e-6
    expected = into - 2.0 * (into * normal).sum(axis=1)[:, None] * normal
    wrong = np.abs(expected[:, 0] * out[:, 1] - expected[:, 1] * out[:, 0])
    assert wrong.max() < 2e-3  # twice what the outline's direction may be off
    # No part of the outline that sees the sky goes unlit; a hole does not see it.
    outline, _, _ = sampled(bar, 9)
    if name == "S":
        gaps = np.array([np.linalg.norm(left[:, 0:2] - p, axis=1).min() for p in outline[:, 4]])
        assert gaps.max() < 0.02


RING = Circle(material_id="m", center=(0.1, 0.0), radius=0.5)


def test_glass_fills_a_ring_and_not_its_hole():
    """About the centre of a ring the product of index and nearest distance is the same for all the
    pieces of a ray's path (Bouguer), whatever it is bent or reflected by: it is the index of the
    ring in the ring, 1 in its hole and outside. And light turns nowhere but on the two circles:
    the cut from one to the other, which the path goes along twice, is no surface."""
    index, thickness = 1.5, 0.2
    bar = tube(RING, thickness, "g")
    beam = ProjectorLight(id="b", position=[-0.9, 0.0], direction=[1.0, 0.0], source_radius=0.55)
    beam.spread = 0.0
    s = by_ray(paths(make_shot([bar], [beam], {"g": glass(index)}), 20_000))
    centre = np.array(RING.center)
    a, b = s[:, 0:2] - centre, s[:, 2:4] - centre
    r = np.linalg.norm(a, axis=1), np.linalg.norm(b, axis=1)
    inner, outer = 0.4, 0.6
    first = np.r_[True, s[1:, 11] != s[:-1, 11]]
    for radius in (r[0][~first], r[1][r[1] < 5.0]):
        assert np.minimum(np.abs(radius - inner), np.abs(radius - outer)).max() < 1e-6
    d = headings(s)
    height = np.abs(a[:, 0] * d[:, 1] - a[:, 1] * d[:, 0])
    of_ray = height[np.flatnonzero(first)][np.cumsum(first) - 1]
    middle = np.linalg.norm(0.5 * (a + b), axis=1)
    in_ring = (middle > inner) & (r[1] < 5.0) & ~first
    in_hole = (r[0] < inner + 1e-5) & (r[1] < inner + 1e-5)
    in_ring &= ~in_hole
    assert in_ring.sum() > 20_000 and in_hole.sum() > 5_000
    assert np.abs(index * height[in_ring] - of_ray[in_ring]).max() < 1e-5
    assert np.abs(height[in_hole] - of_ray[in_hole]).max() < 1e-5


@pytest.mark.parametrize("slit", [3e-7, 6e-7, 2e-6])
def test_a_slit_within_a_shape_is_a_slit_however_narrow(slit):
    """A frame of glass whose path goes to its hole along one edge and comes back along another, that
    ends `slit` beside it: light that comes to it at 45 degrees is reflected there, all of it, as at
    the outside of the glass, and has the rest of its way as beside a slit of 1e-4. Of the frame
    that comes back along the very same edge nothing is met."""

    def followed(gap):
        corners = [(-0.8, -0.8), (0.8, -0.8), (0.8, 0.8), (-0.8, 0.8), (-0.8, -0.8),
                   (-0.4, -0.4), (-0.4, 0.4), (0.4, 0.4), (0.4, -0.4), (-0.4 + gap, -0.4)]  # fmt: skip
        frame = Path("g", id="frame", vertices=corners, closed=True)
        beam = ProjectorLight(id="b", position=[-0.6, -0.95], direction=[0.0, 1.0])
        beam.source_radius, beam.spread = 0.1, 0.0
        s = paths(make_shot([frame], [beam], {"g": glass(1.5)}), 1_000)
        s = s[np.argsort(s[:, 11], kind="stable")]
        inside = s[1:][(s[1:, 11] == s[:-1, 11]) & (s[:-1, 1] < -0.9)]  # entered from below
        entered = inside[inside[:, 3] > inside[:, 1]]
        assert len(entered) > 900
        return np.mean(np.abs(entered[:, 2] - entered[:, 3]) < 1e-3), len(s) / 1_000

    assert followed(0.0)[0] == 0.0
    turned, pieces = followed(slit)
    assert turned == 1.0
    assert pieces == pytest.approx(followed(1e-4)[1], rel=0.02)


def test_a_glowing_ring_shines_from_both_its_sides():
    """Outwards from the outer circle and into the hole from the inner one, each by its length, and
    not from the cut; and its body is the ring without the hole."""
    s = paths(make_shot([tube(RING, 0.2, "g", id="ring")], [], {"g": emissive(1.0)}), 50_000)
    r = np.linalg.norm(s[:, 0:2] - np.array(RING.center), axis=1)
    inner, outer = np.abs(r - 0.4) < 1e-6, np.abs(r - 0.6) < 1e-6
    assert (inner | outer).all()
    assert flux(s[inner]).sum() / flux(s).sum() == pytest.approx(0.4, abs=0.01)
    outwards = ((s[:, 0:2] - np.array(RING.center)) * headings(s)).sum(axis=1) > 0.0
    assert (outwards == outer).all()

    # Traced with no ray, what shows is the light of the body alone.
    glowing = {"g": emissive(1.0, color=(1.0, 0.5, 0.2))}
    shot = make_shot([tube(RING, 0.2, "g")], [], glowing, rays=0, size=(400, 400), exposure=-3.0)
    body = pixels(render(shot)).reshape(400, 400, 3)
    y, x = np.mgrid[0:400, 0:400]
    far = np.hypot((x + 0.5) / 200 - 1.1, 1.0 - (y + 0.5) / 200)
    ring = (far > 0.4) & (far < 0.6)
    clear = np.minimum(np.abs(far - 0.4), np.abs(far - 0.6)) > 0.005
    expected = shown(np.pi * np.array([1.0, 0.5, 0.2]), Look(exposure=-3.0))
    assert np.abs(body[ring & clear] - expected).max() < 2.5
    assert not body[~ring & clear].any()


@pytest.mark.parametrize(
    ("line", "options", "why"),
    [
        (Circle(material_id="m", radius=0.05), {}, r"bends on a radius of 0\.05 "),
        ([(0, 0), (0.3, 0.0), (0.3, 0.03), (0, 0.5)], {"smooth": True}, "bends on a radius"),
        ([(0, 0), (1, 0), (0.2, 0)], {}, r"folds back on itself at \(1, 0\)"),
        ([(0, 0), (1, 0), (0, 0.02)], {}, r"too short beside its corner at \(1, 0\)"),
        ([(0, 0), (1, 0), (1, 0.03), (2, 0.03)], {}, "too short"),
        ([(-1, -1), (1, 1), (1, -1), (-1, 1)], {}, "would run into itself"),
        (Arc(material_id="m", radius=0.5, sweep=6.2), {}, "would run into itself"),
        ([(0, 0), (0, 0)], {}, "no length"),
    ],
)
def test_a_line_a_bar_cannot_follow_is_refused(line, options, why):
    with pytest.raises(ValueError, match=why):
        tube(line, 0.1, "m", **options)
    if why.startswith("bends on a radius of"):
        tube(Circle(material_id="m", radius=0.05004), 0.1, "m")  # and just wider is not


def test_going_round_twice_is_refused():
    twice = [(math.cos(a), math.sin(a)) for a in np.arange(41) * math.tau / 20]
    with pytest.raises(ValueError, match="into itself"):
        tube(twice, 0.1, "m")


def test_a_bar_that_floats_cannot_hold_is_refused():
    """What is promised is promised of the outline as it is traced, in single precision."""
    with pytest.raises(ValueError, match=r"rounded to 0\.008, .* too coarse"):
        tube([(0, 100_000), (1, 100_000)], 0.01, "m")
    tube([(0, 100), (1, 100)], 0.1, "m")
    # Its inner side turns on a radius of 2e-5 at 1 from the origin.
    needle = Ellipse(material_id="m", center=[0, 0], semi_a=1.0, semi_b=0.1, rotation=0.1)
    with pytest.raises(ValueError, match="too coarse"):
        tube(needle, 0.01996, "m")
    joint, off = off_course(tube(needle, 0.015, "m"), needle)
    assert joint < 2e-3 and off < 1e-3


def test_a_hair_that_crosses_itself_is_refused():
    with pytest.raises(ValueError, match="into itself"):
        tube([(-1, 0), (2, 0), (2, 2), (0, -1)], 1e-3, "m")
    with pytest.raises(ValueError, match="into itself|too coarse"):
        tube([(-1, 0), (2, 0), (2, 2), (0, -1)], 1e-5, "m")


def test_a_narrow_v_has_a_bar_if_its_arms_are_long_enough():
    """The sides within meet where they are half the thickness from both arms: at h / tan(a / 2)
    from the corner, 2222 times h for an angle of 0.0009."""
    half, angle = 0.0004, 0.0009
    for length, there in ((0.95, True), (0.88, False)):
        line = [(length, 0.0), (0.0, 0.0), (length * math.cos(angle), length * math.sin(angle))]
        if there:
            points, _, _ = sampled(tube(line, 2 * half, "m"), 2)
            assert np.abs(points[:, 0, 0] - 2222.2 * half).min() < 1e-3
        else:
            with pytest.raises(ValueError, match="too short beside its corner"):
                tube(line, 2 * half, "m")


def reach(line) -> tuple[float, float]:
    """How thick half a bar along a smooth line can be, for any line and with no outline (Federer):
    up to there every point has one nearest place on the line. From two places p and q of it it is
    |q - p|^2 / 2n at most, n being how far q is off the tangent at p, or their distance where the
    line ends at p and q lies behind; and the radius of every bend. Returned with the latter."""
    points, ahead, closed = sampled(line, 60)
    p = points.reshape(-1, 2)
    a = ahead.reshape(-1, 2) / np.linalg.norm(ahead.reshape(-1, 2), axis=1, keepdims=True)
    d = p[None] - p[:, None]
    square = (d**2).sum(axis=2)
    before = (d * a[:, None]).sum(axis=2)
    off = np.abs(d[..., 1] * a[:, None, 0] - d[..., 0] * a[:, None, 1])
    if not closed:
        off[0] = np.where(before[0] < 0.0, np.sqrt(square[0]), off[0])
        off[-1] = np.where(before[-1] > 0.0, np.sqrt(square[-1]), off[-1])
    far = (square > 1e-8) & (off > 1e-8)
    # The bends themselves, finely: 2 |C' x C''| in the terms of `sampled`.
    pieces = np.array(_lpt2d.trace_outline(line)[0])
    pieces = pieces[pieces[:, 6] > 0.0]
    p0, p1, p2, w = pieces[:, 0:2], pieces[:, 2:4], pieces[:, 4:6], pieces[:, 6]
    u = np.linspace(0.0, 1.0, 1001)
    _, along, _ = sampled(line, 1001)
    along = along[np.array(_lpt2d.trace_outline(line)[0])[:, 6] > 0.0]
    weight = (1 - u) ** 2 + 2 * w[:, None] * u * (1 - u) + u**2
    twice = (p1 - p0)[:, 0] * (p2 - p0)[:, 1] - (p1 - p0)[:, 1] * (p2 - p0)[:, 0]
    bend = np.abs(0.5 * w * twice)[:, None] * (weight / np.linalg.norm(along, axis=2)) ** 3
    tightest = 1.0 / bend.max()
    return min(float((square[far] / (2.0 * off[far])).min()), tightest), tightest


def random_smooth_line(rng):
    x0, y0 = rng.uniform(-1.0, 1.0, 2)
    count = int(rng.integers(4, 9))
    kind = rng.choice(["wave", "ring", "spiral", "hook"])
    if kind == "wave":
        x, y = np.cumsum(rng.uniform(0.1, 0.3, count)), rng.uniform(-0.3, 0.3, count)
        return polyline(np.stack([x + x0, y + y0], axis=1).tolist(), "m", smooth=True)
    if kind == "ring":
        t = (np.arange(count) + rng.uniform(-0.3, 0.3, count)) * math.tau / count
        r = rng.uniform(0.3, 1.0, count)
        around = np.stack([r * np.cos(t) + x0, r * np.sin(t) + y0], axis=1)[:: rng.choice([1, -1])]
        return polygon(around.tolist(), "m", smooth=True)
    if kind == "spiral":
        t = np.linspace(0.0, rng.uniform(5.0, 15.0), 30)
        r = 0.1 + 0.04 * t
        return curve(np.stack([r * np.cos(t) + x0, r * np.sin(t) + y0], axis=1).tolist(), "m")
    return Arc(
        material_id="m",
        center=[x0, y0],
        radius=rng.uniform(0.2, 1.0),
        angle_start=rng.uniform(0.0, 6.0),
        sweep=rng.uniform(3.2, 6.0),
    )


def test_random_curves_have_a_bar_exactly_up_to_their_reach():
    rng = np.random.default_rng(11)
    made = 0
    for _ in range(14):
        line = random_smooth_line(rng)
        most, bend = reach(line)
        for share in (0.6, 0.97, 1.03):
            half = share * most
            try:
                bar = tube(line, 2 * half, "m")
            except ValueError as why:
                if share < 1.0:  # only where the inner side turns too tightly for floats
                    assert "too coarse" in str(why) and bend - half < 5e-3, why
                continue
            assert share < 1.0
            made += 1
            outline, _, _ = sampled(bar, 9)
            far, _ = beside(outline.reshape(-1, 2), line)
            assert np.abs(far - half).max() < 2e-4 * half + 2e-7  # that of the model itself
            joint, off = off_course(bar, line)
            # Near the centre of a bend, the sides of the polygon that stands for the line show.
            assert joint < 2e-3 and off < 1.5e-3
    assert made > 22


def covered(points, half: float, closed: bool) -> tuple[float, float]:
    """The area within `half` of a line of straight pieces, counted on a grid, and what it is where
    the bar meets itself nowhere: length times thickness, the two ends, and what arms share inside
    each corner. That reaches h tan(a/2) along both arms, which have to be as long: nothing if not."""
    p = np.array(points)
    a, b = (p, np.roll(p, -1, axis=0)) if closed else (p[:-1], p[1:])
    low, cell = p.min(axis=0) - 1.1 * half, half / 40
    at = np.arange(low.min(), p.max() + 1.1 * half, cell) + 0.5 * cell
    x, y = np.meshgrid(at, at)
    far = np.full(x.shape, np.inf)
    for (ax, ay), (dx, dy) in zip(a, b - a, strict=True):
        t = np.clip(((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy), 0.0, 1.0)
        far = np.minimum(far, np.hypot(x - ax - t * dx, y - ay - t * dy))
    counted = float(np.clip((half - far) / cell + 0.5, 0.0, 1.0).sum()) * cell**2
    d = b - a
    e = np.roll(d, -1, axis=0) if closed else d[1:]
    d = d if closed else d[:-1]
    turn = np.abs(np.arctan2(d[:, 0] * e[:, 1] - d[:, 1] * e[:, 0], (d * e).sum(axis=1)))
    length = np.linalg.norm(b - a, axis=1)
    before, after = (length, np.roll(length, -1)) if closed else (length[:-1], length[1:])
    if (half * np.tan(turn / 2) > np.minimum(before, after)).any():
        return counted, 0.0
    whole = 2 * half * length.sum() + (0 if closed else math.pi * half**2)
    return counted, float(whole - half**2 * np.sum(np.tan(turn / 2) - turn / 2))


def test_random_corners_have_a_bar_exactly_where_it_meets_itself_nowhere():
    rng = np.random.default_rng(12)
    judged = {True: 0, False: 0}
    for _ in range(60):
        points = rng.uniform(-1.0, 1.0, (int(rng.integers(3, 7)), 2)).tolist()
        half, closed = float(10 ** rng.uniform(-1.4, -0.7)), bool(rng.random() < 0.4)
        clean = set()
        for share in (0.95, 1.05):
            counted, whole = covered(points, share * half, closed)
            clean.add(abs(counted - whole) < 0.012 * half**2)
        if len(clean) == 2:
            continue  # too near to call
        try:
            bar = tube(points, 2 * half, "m", closed=closed)
        except ValueError as why:
            assert clean == {False}, (points, half, why)
            judged[False] += 1
            continue
        assert clean == {True}, (points, half)
        judged[True] += 1
        area = signed_area(sampled(bar, 100)[0])
        assert area == pytest.approx(covered(points, half, closed)[1], rel=1e-4)
    assert min(judged.values()) > 8
