"""The light a neon sends out, and the separate image of the lamp on film."""

import json
import math
import subprocess

import numpy as np
import pytest
from _render import ROOT, headings, light, make_shot, paths, pixels, render, shown, unshown
from PIL import Image

import _lpt2d
from anim import Group, LightSpectrum, NeonLight, PointLight, Scene, Shot, Transform2D, neon

BAR = [(-0.5, 0), (0.5, 0)]
SQUARE = [(-0.5, -0.5), (0.5, -0.5), (0.5, 0.5), (-0.5, 0.5)]


def test_placed_neon_emits_along_the_conic_evenly_by_length():
    """Four smooth corners give a circle. Stretch it and count starts along the ellipse."""
    lamp = neon(SQUARE, closed=True, smooth=True, intensity=1)
    group = Group(lights=[lamp], transform=Transform2D(scale=(-1.6, 0.6)))
    scene = make_shot(lights=[PointLight(position=(0, 0))], groups=[group])
    rays = 32768
    pieces = paths(scene, rays)
    starts = pieces[:, :2] / [0.8, 0.3]
    starts = starts[np.any(starts != 0, axis=1)]
    assert np.max(np.abs(np.linalg.norm(starts, axis=1) - 1)) < 2e-6
    # Integrate ds over 16 angles. The point has unit power, the ellipse its perimeter.
    t = np.arange(16384) * (2 * np.pi / 16384)
    ds = np.hypot(0.8 * np.sin(t), 0.3 * np.cos(t)) * (2 * np.pi / len(t))
    angles = np.arctan2(starts[:, 1], starts[:, 0])
    counts, _ = np.histogram(angles, bins=16, range=(-np.pi, np.pi))
    expected = rays * ds.reshape(16, -1).sum(axis=1) / (1 + ds.sum())
    assert counts == pytest.approx(expected, abs=10)
    assert len(starts) == pytest.approx(expected.sum(), abs=2)


def test_group_scales_the_visible_width_and_reach_in_world_units():
    # The centre line follows the group's full transform. The two scalar
    # distances take its geometric mean scale. Film glow is applied afterwards.
    lamp = neon(BAR, "red", intensity=0, width=0.035, reach=0.28)
    group = Group(lights=[lamp], transform=Transform2D(scale=(-1, 2.25), translate=(0, 0.25)))
    loose = neon([(0.5, 0.25), (-0.5, 0.25)], "red", intensity=0, width=0.0525, reach=0.42)
    grouped = make_shot(groups=[group], glow=0.2, rays=0)
    placed = make_shot(lights=[loose], glow=0.2, rays=0)
    assert np.abs(pixels(render(grouped)).astype(float) - pixels(render(placed))).max() <= 1


def test_line_sends_light_along_its_tangent_too():
    lamp = neon(BAR, intensity=0.7)
    shot = make_shot(lights=[lamp], size=(100, 100), rays=240_000)
    pieces = paths(shot, 8192)
    rd = headings(pieces)
    counts, _, _ = np.histogram2d(
        pieces[:, 0],
        np.arctan2(rd[:, 1], rd[:, 0]),
        bins=(8, 16),
        range=((-0.5, 0.5), (-np.pi, np.pi)),
    )
    assert counts == pytest.approx(np.full_like(counts, 64), abs=1)
    # Integral of I ds / (2 pi r) both beside the bar and beyond either end.
    x, y = np.meshgrid((np.arange(100) - 49.5) / 50, (np.arange(100) - 49.5) / 50)
    expected = 0.7 / (2 * np.pi) * (np.arcsinh((0.5 - x) / abs(y)) + np.arcsinh((0.5 + x) / abs(y)))
    measured = light(shot).mean(axis=2)
    for patch in [np.s_[5:20, 42:58], np.s_[45:55, 85:95], np.s_[45:55, 5:15]]:
        assert measured[patch].mean() == pytest.approx(expected[patch].mean(), rel=0.01)


def test_extra_vertices_on_a_bar_leave_even_the_sampled_rays_unchanged():
    split = [BAR[0], (-0.35, 0), (0.25, 0), BAR[1]]
    a, b = (paths(make_shot(lights=[neon(line)]), 1024) for line in (BAR, split))
    assert np.array_equal(a[a[:, -1].argsort()], b[b[:, -1].argsort()])


def test_the_line_has_no_surface():
    point = PointLight(position=(0, 0))
    ring = neon(SQUARE, closed=True, smooth=True, intensity=0)
    assert np.array_equal(
        light(make_shot(lights=[point, ring], rays=4096)),
        light(make_shot(lights=[point], rays=4096)),
    )


def test_appearance_and_emission_are_independent():
    lamp = neon(BAR, (0.03, 0.01, 1))
    shot = make_shot(lights=[lamp], rays=32768)
    traced = light(shot)
    line = shot.scene.lights[0]
    assert isinstance(line, NeonLight)
    line.glow = 0
    assert np.array_equal(light(shot), traced)
    assert np.abs(pixels(render(shot)) - shown(traced, shot.look)).max() < 2
    line.glow = 1
    shot.trace.rays = 0
    appearance = pixels(render(shot))
    line.intensity = 0
    shot.trace.rays = 1024
    assert not light(shot).any()
    assert np.array_equal(appearance, pixels(render(shot)))
    # The film acts on the visible line, including the scene-wide gain.
    shot.trace.intensity = 2
    shot.look.exposure -= 1
    assert np.array_equal(appearance, pixels(render(shot)))


def test_default_line_stays_white_in_a_deep_colour():
    # At the default exposure a pure blue lamp shows a hot white core,
    # and the surrounding light is blue.
    shot = make_shot(lights=[neon(BAR, (0, 0, 1))], size=(481, 481), rays=0)
    image = pixels(render(shot))
    assert image[240, 200:280].min() > 245
    r, g, b = image[248, 200:280].mean(axis=0)
    assert b > max(r, g) + 30


def test_straight_profile_through_the_look():
    # Wide enough to resolve both kernels. Integrate the halo numerically,
    # independently of the shader's primitive. The bar spans the entire disc.
    n, width, reach = 501, 0.085, 0.38
    lamp = neon(BAR, (1, 0.1, 0.4), width=width, reach=reach, intensity=0, glow=1)
    shot = make_shot(lights=[lamp], size=(n, n), exposure=-3, warmth=0.2, rays=0)
    d = np.arange(105)[:, None] * (2 / n)
    h = width / 2
    core = 6 * np.maximum(0, 1 - (d / (0.4 * 128 * width / (35 * np.pi))) ** 2) ** 3.5
    r2 = d**2 + np.linspace(-reach, reach, 4097) ** 2
    kernel = np.maximum(0, 1 - r2 / reach**2) ** 3 / (r2 + h * h)
    halo = 0.55 * h / np.pi * np.trapezoid(kernel, dx=2 * reach / 4096, axis=1)
    expected = core + np.outer(halo, np.array([1, 0.1, 0.4]) ** 1.8)
    image = pixels(render(shot))[n // 2 : n // 2 + len(d), n // 2 - 15 : n // 2 + 15]
    assert np.max(np.abs(image.mean(axis=1) - shown(expected, shot.look))) < 1
    assert not image[d[:, 0] > reach].any()


def test_subdivision_and_crossings_add_without_caps():
    a, b, c = (-0.8, -0.6), (0, 0), (0.8, 0.6)

    def picture(*lines):
        lamps = [neon(p, "red", intensity=0, glow=0.25) for p in lines]
        return pixels(render(make_shot(lights=lamps, rays=0))).astype(float)

    bare = picture([a, c])
    split = np.linspace(a, c, 33).tolist()
    assert abs(bare - picture(split)).max() <= 1
    assert abs(bare - picture([a, b], [b, c])).max() <= 1
    # A turn and a crossing. The order and direction of strokes cannot matter.
    u, v = (-0.8, 0.6), (0.8, -0.6)
    assert abs(picture([a, c, u, v]) - picture([c, b, a], [v, u], [u, c])).max() <= 1


def test_ring_has_the_same_halo_at_every_angle_including_inside():
    n = 401
    lamp = neon(SQUARE, closed=True, smooth=True, width=0.05, reach=0.85, intensity=0, glow=1)
    shot = make_shot(lights=[lamp], size=(n, n), rays=0, exposure=0)
    image = pixels(render(shot)).astype(float).mean(axis=2)
    # Integer offsets on a circle (Pythagorean triples) avoid interpolation.
    for k in (8, 15, 20, 24):
        levels = [
            image[200 + i * k, 200 + j * k] for i, j in [(0, 5), (3, 4), (-4, 3), (5, 0), (-3, -4)]
        ]
        assert np.ptp(levels) <= 2
    # At the centre every element is half a unit away.
    h = 0.025
    centre = 0.55 * h * (1 - 0.25 / 0.85**2) ** 3 / (0.25 + h * h)
    assert image[200, 200] == pytest.approx(shown(np.full(3, centre), shot.look)[0], abs=2)


def test_subpixel_motion_tilt_and_zoom_preserve_energy():
    # Total area of the two kernels times the length, even for a 0.12 pixel line.
    w, reach = 0.0015, 0.24
    h = w / 2
    u = np.linspace(0, reach, 8193)
    expected = 2.4 * w + 1.1 * h * np.trapezoid(
        u * (1 - (u / reach) ** 2) ** 3 / (u * u + h * h), u
    )
    for n, angle, offset in [(160, 0, 0), (160, 0, 0.5), (160, 0.36, 0.2), (320, 0.75, 0)]:
        a = 0.5 * np.array([math.cos(angle), math.sin(angle)])
        y = np.array([0, 2 * offset / n])
        lamp = neon([(y - a).tolist(), (y + a).tolist()], intensity=0, width=w, reach=reach, glow=1)
        shot = make_shot(lights=[lamp], size=(n, n), rays=0, exposure=-1, depth=0)
        area = unshown(pixels(render(shot))[:, :, 1], shot.look).sum() * (2 / n) ** 2
        assert area == pytest.approx(expected, rel=0.012)


def test_even_a_subpixel_ring_keeps_its_length():
    # A diameter of 0.1 pixel. Reducing the four arcs to a diamond would
    # lose 10% of the energy. Compare to a bar of the same length.
    radius = 0.00125
    circle = [(2 * radius * x, 2 * radius * y) for x, y in SQUARE]
    bar = [(-math.pi * radius, 0), (math.pi * radius, 0)]
    energy = []
    for vertices, closed in [(circle, True), (bar, False)]:
        lamp = neon(
            vertices, closed=closed, smooth=True, width=0.002, reach=0.04, intensity=0, glow=12
        )
        shot = make_shot(lights=[lamp], size=(80, 80), rays=0, exposure=0, depth=0)
        energy.append(unshown(pixels(render(shot))[:, :, 1], shot.look).sum())
    assert energy[0] == pytest.approx(energy[1], rel=0.025)


def test_json_python_and_cli_agree(tmp_path):
    lamp = neon(BAR, id="ice", spectrum=LightSpectrum.lamp("mercury"), glow=0.5, intensity=0)
    lamp.vertices.insert(1, (0, 0.5, "smooth"))
    shot = make_shot(groups=[Group(id="g", lights=[lamp])], rays=1000)
    path = tmp_path / "shot.json"
    shot.save(path)
    doc = json.loads(path.read_text())
    assert doc["version"] == 18
    assert doc["groups"][0]["lights"][0]["type"] == "neon"
    restored = Shot.load(path).scene.require_light("ice")
    assert isinstance(restored, NeonLight)
    assert restored.vertices[:] == lamp.vertices[:]
    out = tmp_path / "neon.png"
    subprocess.run([ROOT / "build/lpt2d-cli", "--scene", path, "--output", out], check=True)
    assert np.array_equal(np.asarray(Image.open(out).convert("RGB")), pixels(render(shot)))
    doc["groups"][0]["lights"][0]["material_id"] = "body"
    with pytest.raises(RuntimeError, match="material_id"):
        _lpt2d.load_shot_json_string(json.dumps(doc))


@pytest.mark.parametrize(
    "field,value",
    [
        ("width", 0),
        ("reach", -1),
        ("glow", -0.1),
        ("intensity", float("nan")),
        ("closed", True),
        ("vertices", [(0, 0), (0, 0)]),
        ("vertices", [(0, 0, "smooth"), (1, 0)]),
        ("vertices", [(0, 0, 0, "silver"), (1, 0)]),
    ],
)
def test_invalid_lines_are_refused(field, value):
    lamp = neon(BAR, id="bad")
    setattr(lamp, field, value)
    with pytest.raises(RuntimeError, match="bad"):
        _lpt2d.validate_scene(Scene(lights=[lamp]))
