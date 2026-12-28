"""The display stage: from light to pixels, against the same steps in NumPy (`_render.shown`)."""

from __future__ import annotations

import math

import numpy as np
import pytest
from _aces2 import aces2
from _measures import to_linear
from _render import (
    LUMINANCE,
    agx,
    develop,
    light,
    make_shot,
    neutral,
    pixels,
    render,
    scene_shot,
    shown,
    unshown,
)

import _lpt2d
from anim import Circle, Ellipse, Look, PointLight, diffuse, glass, measure
from anim import Path as PathShape

GLASS = {"glass": glass(1.4645, dispersion=0.0095, absorption=0.1)}
LENS = Circle(id="lens", center=[0.0, 0.0], radius=0.3, material_id="glass")
LAMP = PointLight(id="lamp", position=[-0.6, 0.2])


def lens_shot(lamp=LAMP, **options):
    return make_shot([LENS], [lamp], GLASS, **options)


def disc_shot(fill: float, *, radius=0.1, center=(0.0, 0.0), color=(1.0, 1.0, 1.0), **options):
    """A disc that shows its fill in the dark."""
    disc = Circle(id="disc", center=list(center), radius=radius, material_id="solid")
    return make_shot([disc], [], {"solid": diffuse(0.5, color=color, fill=fill)}, **options)


def assert_same_pixels(a, b, *, max_diff: int = 1, max_changed: float = 1e-3):
    """Equal, but for a rounding step in the odd channel that some drivers do not repeat."""
    diff = np.abs(pixels(a).astype(int) - pixels(b).astype(int))
    assert pixels(b).std() > 1.0  # an image, not a flat field
    assert diff.max() <= max_diff
    assert (diff > 0).mean() <= max_changed


# ── The formula ─────────────────────────────────────────────────────────


@pytest.mark.parametrize(
    "look",
    [
        Look(),
        Look(style="agx"),
        Look(style="aces2"),
        Look(style="neutral"),
        Look(warmth=-1, tint=0.35, shadows=2, highlights=-3),
        Look(exposure=-1, curve=(0.1, 0.6, 0.9), shadow_tone=(0, -1), highlight_tone=(0.6, 0.8)),
        Look(
            exposure=-1,
            depth=0.1,
            warmth=0.4,
            tint=-0.1,
            glow=0.25,
            shadows=-0.5,
            highlights=-1.2,
            curve=(0.3, 0.46, 0.75),
            color=1.5,
            shadow_tone=(-0.3, 0.5),
            highlight_tone=(0.4, -0.3),
        ),
        Look(exposure=1.0, depth=0.0, color=1.6, white=8.0, white_softness=1.0),
        Look(exposure=-4.0, depth=0.3, color=0.0, background=[0.05, 0.1, 0.3], opacity=0.6),
        Look(exposure=0.0, glow=0.5, glow_spread=0.0),
        Look(exposure=0.0, glow=0.5, glow_spread=0.3),
        Look(exposure=0.0, glow=1.0, glow_spread=1.0, background=[0.05, 0.1, 0.3]),
    ],
    ids=[
        "default",
        "agx",
        "aces2",
        "neutral",
        "balance",
        "grade",
        "together",
        "strong",
        "grey",
        "close glow",
        "glow",
        "wide glow",
    ],
)
def test_pixels_are_what_the_formula_makes_of_the_light(look):
    """On coloured light with a hundred thousandfold range. The dither moves a level by up to 1 and
    rounding by up to a half; the formula itself is met within a tenth, and a third with glow."""
    for name, size in (("prism", (480, 270)), ("twin_prisms", (333, 187))):
        session = _lpt2d.RenderSession(*size)
        try:
            session.render_shot(scene_shot(name, size=size))
            seen = pixels(session.postprocess(look)).astype(float)
            wanted = shown(np.array(session.read_light(), dtype=float), look)
        finally:
            session.close()
        assert wanted.max() > 100.0
        error = seen - wanted
        assert np.abs(error).max() < (1.5 + 0.33 if look.glow else 1.5 + 0.1)
        assert abs(error.mean()) < 0.1  # the dither favours neither way


# Linear Rec.709 values before our grade or grey match. AgX from OCIO 2.5.0
# Linear BT.709 -> AgX Base (sobotka/AgX a66ad4b), decoded with power 2.2.
# ACES from tools/aces2.py processor().getDefaultCPUProcessor().applyRGB.
# Neutral from KhronosGroup/ToneMapping PBR_Neutral/pbrNeutral.glsl.
# fmt: off
@pytest.mark.parametrize(("response", "gain", "expected"), [
    (agx, 0.67746118, [
        [0.00902031, 0.01887759, 0.04216506], [0.21765921, 0.21763018, 0.21762836],
        [0.54960465, 0.05003302, 0.05010527], [0.10297032, 0.55980057, 0.10297032],
        [0.10405684, 0.10397776, 0.55998760], [0.59128308, 0.59124124, 0.59123868],
        [0.84566164, 0.56022608, 0.32572281], [0.39399856, 0.80890530, 0.69467151],
        [0.62721783, 0.58371925, 0.97179943], [0.97578198, 0.92568749, 1.00000000],
        [0.94780374, 0.94773674, 1.00000000], [1.00000000, 1.00000000, 1.00000000],
    ]),
    (aces2, 1.54814901, [
        [0.00057678, 0.00287753, 0.00817878], [0.09999912, 0.09999943, 0.09999929],
        [0.55400777, 0.00882544, 0.00330276], [0.04720827, 0.51437926, 0.03391520],
        [0.00000000, 0.00000000, 0.51340008], [0.45756534, 0.45756602, 0.45756584],
        [1.00000000, 0.42274636, 0.21634078], [0.37528825, 0.77708077, 0.56775999],
        [0.32726866, 0.35795945, 1.00000000], [0.88733292, 0.86532730, 1.00000000],
        [0.87377214, 0.89152288, 1.00000000], [1.00000000, 1.00000000, 1.00000000],
    ]),
    (neutral, 1.16167142, [
        [0.00062500, 0.01062500, 0.03062500], [0.14000000, 0.14000000, 0.14000000],
        [0.88000000, 0.01555992, 0.01555992], [0.01555992, 0.88000000, 0.01555992],
        [0.01555992, 0.01555992, 0.88000000], [0.86909091, 0.86909091, 0.86909091],
        [0.98325581, 0.43396873, 0.31381218], [0.23915146, 0.97639344, 0.59506138],
        [0.62695893, 0.61944193, 0.99497848], [0.88867902, 0.86869156, 0.99861004],
        [0.93636638, 0.93636638, 0.99942099], [0.99998848, 0.99865667, 0.99865667],
    ]),
])
def test_style_against_source(response, gain, expected):
    colours = np.array([
        [0.01, 0.02, 0.04], [0.18]*3, [1, 0, 0], [0, 1, 0], [0, 0, 1], [1]*3,
        [4, 0.8, 0.1], [0.1, 3, 1.5], [0.25, 0.01, 12], [9, 3, 42], [0, 0, 100], [5000, 0, 0],
    ])
    np.testing.assert_allclose(response(colours), expected, atol=6e-6, rtol=0)
    # Put the same swatches through the shader. Cancel the grey match with
    # exposure, invert the toe on the fill, halve saturation to avoid the
    # gamut roll-off. Allow for half-float fill and averaging dithered bytes.
    session = _lpt2d.RenderSession(64, 64)
    try:
        for rgb, reference in zip(colours, expected, strict=True):
            fill = (rgb + np.sqrt(rgb**2 + 4 * 0.04 * gain * rgb)) / 2
            shot = disc_shot(
                float(fill.max()), color=tuple(fill / fill.max()), radius=0.9,
                size=(64, 64), rays=1, exposure=-math.log2(gain), style=response.__name__,
            )
            shot.look.color = 0.5
            image = pixels(session.render_shot(shot.to_cpp()))
            seen = to_linear(image[12:52, 12:52].mean(axis=(0, 1)) / 255)
            wanted = (np.array(reference) + reference @ LUMINANCE) / 2
            np.testing.assert_allclose(seen, wanted, atol=0.001, rtol=0)
    finally:
        session.close()
# fmt: on


@pytest.mark.parametrize("style", ["agx", "aces2", "neutral"])
def test_style_keeps_middle_grey_and_ignores_film_controls(style):
    grey = np.full(3, 0.18)
    look = Look(style=style, exposure=0)
    np.testing.assert_allclose(develop(grey, look), develop(grey, Look()), atol=3e-5)

    session = _lpt2d.RenderSession(160, 160)
    try:
        session.render_shot(lens_shot(rays=50_000).to_cpp())
        light = np.array(session.read_light(), dtype=float)
        grade = look.with_overrides(
            glow=0.08,
            warmth=0.3,
            tint=-0.2,
            depth=0.02,
            shadows=1,
            highlights=-1,
            color=1.35,
            curve=(0.22, 0.55, 0.84),
            shadow_tone=(0.2, -0.3),
            highlight_tone=(-0.45, 0.1),
            background=(0.01, 0.03, 0.0),
            opacity=0.85,
        )
        result = session.postprocess(grade)
        assert (
            result.pixels
            == session.postprocess(grade.with_overrides(white=9, white_softness=1)).pixels
        )
        assert result.pixels != session.postprocess(grade.with_overrides(style="film")).pixels
        assert np.max(abs(pixels(result) - shown(light, grade))) < 1.85
    finally:
        session.close()


def test_invalid_style_does_not_replace_a_valid_one():
    with pytest.raises(ValueError, match="film style"):
        Look(style="aces")
    original = Look(style="agx")
    with pytest.raises(ValueError, match="film style"):
        original.style = "auto"
    assert original.style == "agx"


def test_a_pixel_shows_its_fill_exposed_like_light():
    """A coloured fill in the dark, and with a stop more exposure as twice the fill."""
    color = np.array([1.0, 0.5, 0.25])
    once = render(disc_shot(0.4, radius=0.5, color=tuple(color), exposure=0.0))
    twice = render(disc_shot(0.8, radius=0.5, color=tuple(color), exposure=-1.0))
    assert_same_pixels(once, twice)
    inside = pixels(once)[60:100, 60:100].reshape(-1, 3)
    assert np.abs(inside - shown(0.4 * color, Look(exposure=0.0))).max() < 1.6
    assert pixels(once)[5, 5].max() == 0


# ── What light means ────────────────────────────────────────────────────


def test_exposure_and_the_lamps_strength_trade_one_for_one():
    """Twice the light is one stop."""
    strong = PointLight(id="lamp", position=[-0.6, 0.2], intensity=2.0)
    for glow in (0.0, 0.5):
        a = render(lens_shot(exposure=-1.0, glow=glow))
        # A lamp's strength also moves the random rounding of what is deposited: a step, here and there.
        b = render(lens_shot(strong, exposure=-2.0, glow=glow))
        assert_same_pixels(a, b, max_changed=0.05)


def test_brightness_depends_on_neither_the_rays_nor_the_resolution():
    looks = [
        measure(render(lens_shot(rays=rays, size=(n, n), exposure=-1.0)), "tone").tone.mean
        for rays, n in ((100_000, 160), (1_600_000, 160), (1_600_000, 480))
    ]
    assert 5.0 < looks[1] < 90.0
    assert looks[0] == pytest.approx(looks[1], rel=0.02)
    assert looks[2] == pytest.approx(looks[1], rel=0.02)


def test_light_and_pixels_are_the_same_way_up_and_round():
    """A lamp up and to the right is in the upper right of both, rows from the top."""
    shot = make_shot(
        [], [PointLight(id="lamp", position=[0.5, 0.25])], size=(64, 64), exposure=-5.0
    )
    session = _lpt2d.RenderSession(64, 64)
    try:
        shown = pixels(session.render_shot(shot.to_cpp())).sum(axis=2)
        light = np.array(session.read_light()).sum(axis=2)
    finally:
        session.close()
    for image in (shown, light):
        row, col = np.unravel_index(image.argmax(), image.shape)
        assert abs(row - 24) <= 1 and abs(col - 48) <= 1


# ── The curve ───────────────────────────────────────────────────────────


def test_shadow_and_highlight_stops_recover_different_parts_of_the_same_light():
    """At full travel the dark end gains two stops, the bright end loses three,
    and the two gains meet at zero. Neither gain reverses the ramp."""
    light = np.geomspace(1 / 64, 8, 1001)[:, None] * np.ones(3)
    base = Look(exposure=0)
    ends = shown(light[[0, -1]] * [[4], [1 / 8]], base)
    both = shown(light, base.with_overrides(shadows=2, highlights=-3))
    assert both[[0, -1]] == pytest.approx(ends)
    assert np.diff(both[:, 0]).min() > 0
    dark = light[:, 0] <= 0.25
    assert np.array_equal(both[dark], shown(light[dark], base.with_overrides(shadows=2)))
    assert np.array_equal(both[~dark], shown(light[~dark], base.with_overrides(highlights=-3)))
    assert shown(light[-1], base).min() > 254 and both[-1].max() < 215


def test_balance_neutralises_a_cast_in_the_fill_but_leaves_the_background_alone():
    # Multiplying (1/4, 1/2, 1) by (2, 1, 1/2) gives equal parts.
    background = [0.01, 0.08, 0.2]
    shot = disc_shot(
        1.0, radius=0.5, color=(0.25, 0.5, 1.0), exposure=0, warmth=1, background=background
    )
    image = pixels(render(shot))
    gain = 0.5 / (np.array([2, 1, 0.5]) @ LUMINANCE)
    expected = shown(np.array([[0.0] * 3, [gain] * 3]), Look(exposure=0, background=background))
    assert image[:20, :20].mean((0, 1)) == pytest.approx(expected[0], abs=0.2)
    assert image[60:100, 60:100].mean((0, 1)) == pytest.approx(expected[1], abs=0.2)


def test_curve_hits_its_handles_and_wheels_keep_that_luminance():
    base = Look(exposure=0, color=0)
    x = np.array([0.25, 0.5, 0.75])
    levels = 255 * (1.055 * (x**2) ** (1 / 2.4) - 0.055)
    grey = unshown(levels, base)[:, None] * np.ones(3)
    grade = base.with_overrides(
        curve=[0.18, 0.55, 0.85], shadow_tone=(0, -1), highlight_tone=(1, 0)
    )
    rgb = to_linear(shown(grey, grade) / 255)
    assert np.sqrt(rgb @ LUMINANCE) == pytest.approx(grade.curve, abs=1e-5)
    assert rgb[0, 2] > rgb[0, 0] > rgb[0, 1]  # towards blue
    assert rgb[2, 0] > rgb[2, 1] and rgb[2, 1] == pytest.approx(rgb[2, 2])  # towards red
    assert (shown(np.zeros(3), grade) == 0).all()
    assert shown(np.full(3, 100.0), grade) == pytest.approx([255] * 3)


@pytest.mark.parametrize(
    ("color", "look"),
    [
        ([1, 0.025, 0.02], Look(exposure=-1, color=1.8, warmth=-0.8, tint=0.25)),
        ([0.1, 0.4, 0.96], Look(exposure=-1, color=1.8, highlights=-1.85)),
        (
            [-0.7, 0.7, 0.5],
            Look(
                exposure=-1,
                color=1.8,
                curve=[0.35, 0.6, 0.8],
                shadow_tone=(-0.3, -0.5),
                highlight_tone=(0.4, 0.3),
            ),
        ),
    ],
)
def test_a_grade_rolls_smoothly_past_a_corner_of_the_gamut(color, look):
    """As the limiting channel changes, a hard maximum can make the red
    channel jump several levels per step on the green ramp."""
    ramp = np.geomspace(0.01, 20, 5001)[:, None] * color
    levels = shown(ramp, look)
    assert np.abs(np.diff(levels, 2, axis=0)).max() < 0.05


def test_dim_light_is_never_cut_to_zero():
    """However dim, more light is more: the depth sinks it and leaves it apart from the dark."""
    for depth in (0.04, 0.3):
        levels = [
            pixels(render(disc_shot(fill, radius=0.5, exposure=0.0, depth=depth)))[
                40:120, 40:120
            ].mean()
            for fill in (0.002, 0.005, 0.01, 0.02, 0.05)
        ]
        assert levels[0] > 0.0
        assert all(b > 1.5 * a for a, b in zip(levels, levels[1:], strict=False)), levels


def test_strong_orange_light_passes_yellow_on_its_way_to_white():
    def shows(fill):
        shot = disc_shot(fill, radius=0.5, color=(1.0, 0.25, 0.02), exposure=0.0)
        return pixels(render(shot))[60:100, 60:100].mean(axis=(0, 1))

    red, green, blue = shows(0.5)
    assert red > 1.6 * green > 3.0 * blue  # orange
    red, green, blue = shows(4.0)
    assert red > 250.0 and green > 215.0 and blue < 0.45 * green  # yellow
    assert shows(200.0).min() > 252.0  # white


@pytest.mark.parametrize("pure", [(-0.6, 1.0, -0.1), (0.12, -0.06, 1.2), (-0.7, 0.7, 0.5)])
@pytest.mark.parametrize("style", ["film", "agx", "aces2", "neutral"])
def test_a_pure_colour_comes_into_the_gamut_without_a_kink(pure, style):
    """From a colour no display shows to grey, evenly: cut off at the edge of the gamut, the way
    bends there, which draws a line across a spectrum. The shader is held to `shown` elsewhere."""
    part = np.linspace(0.0, 1.0, 801)[:, None]
    line = 2.0 * (np.array(pure) * (1.0 - part) + 0.18 * part)
    levels = shown(line[None], Look(style=style, exposure=-1.0))[0]
    assert np.abs(np.diff(levels, 2, axis=0)).max() < 0.05


@pytest.mark.parametrize("style", ["agx", "aces2", "neutral"])
def test_style_takes_pure_primaries_to_white(style):
    ramp = np.geomspace(0.001, 1e6, 4096)[:, None, None] * np.eye(3)
    levels = develop(ramp, Look(style=style))
    assert np.isfinite(levels).all()
    assert levels[-1].min() > 0.99999
    assert np.all(np.diag(develop(np.eye(3), Look(style=style))) > 0.1)
    assert np.max(abs(np.diff(levels, axis=0))) < 0.02

    # A lit red disc, even after the exposure gain has overflowed. Its
    # unlit surroundings stay black.
    shot = disc_shot(1, radius=0.5, color=(1, 0, 0), exposure=500, style=style)
    image = pixels(render(shot))
    assert (image[60:100, 60:100] == 255).all()
    assert (image[:20, :20] == 0).all()


def test_a_colour_far_out_of_the_gamut_is_shown_as_pure_as_the_display_can():
    """Slowed on its way it must still arrive, or no picture has a rich gold."""
    gold = np.array([[[1.0, 0.3, -0.2]]])
    assert shown(gold, Look(exposure=-1.0, color=1.3))[0, 0, 2] == 0.0
    assert shown(gold, Look(exposure=-1.0, color=1.0))[0, 0, 2] < 40.0


def test_light_far_past_white_is_white():
    """The steps square it and raise it to the eighth power: it must not overflow on the way."""
    for exposure in (10.0, 30.0, 100.0, 500.0):
        image = pixels(render(disc_shot(1.0, radius=0.5, exposure=exposure)))
        assert (image[60:100, 60:100] == 255).all()
        assert (image[:20, :20] == 0).all()


def test_the_background_is_all_there_is_where_no_light_arrives_and_gives_way_to_it():
    look = dict(exposure=0.0, background=[0.05, 0.1, 0.3])
    dark = 255.0 * (1.055 * np.array(look["background"]) ** (1 / 2.4) - 0.055)
    corner = {}
    for fill in (0.0, 0.01, 0.3, 50.0):
        image = pixels(render(disc_shot(fill, radius=0.5, **look))).astype(float)
        assert np.abs(image[:20, :20] - dark).max() < 1.6
        corner[fill] = image[60:100, 60:100].mean(axis=(0, 1))
    assert corner[0.0] == pytest.approx(dark, abs=0.2)
    assert (corner[0.01] > corner[0.0] - 0.2).all()  # dim light is no hole in it
    assert (corner[0.3] > corner[0.01] + 10.0).all()
    assert corner[50.0].min() > 252.0


# ── Glow ────────────────────────────────────────────────────────────────


def test_a_glow_is_as_large_at_any_resolution():
    """The light it adds around a disc, at the same places of the scene, from 90 to 1440 rows."""
    look = dict(exposure=0.0, glow=1.0, glow_spread=0.5, white=20.0, depth=0.0)
    away = np.arange(0.2, 0.9, 0.1)  # from the centre of a disc of radius 0.1
    seen = {}
    for n in (90, 360, 1440):
        shot = disc_shot(20.0, size=(n, n), **look)
        image = pixels(render(shot))[..., 1].astype(float)
        across = np.arange(n) * 2.0 / n + 1.0 / n - 1.0
        x, y = np.meshgrid(across, across)
        rings = np.abs(np.hypot(x, y)[..., None] - away) < 0.02
        seen[n] = np.array(
            [unshown(image[ring], shot.look).mean() for ring in np.moveaxis(rings, -1, 0)]
        )
    assert (seen[1440][:-1] > seen[1440][1:]).all() and seen[1440][0] > 0.1
    assert seen[360] == pytest.approx(seen[1440], rel=0.02)
    assert seen[90] == pytest.approx(seen[1440], rel=0.06)


def test_a_glow_reaches_only_so_far_and_starts_at_white():
    plain, glowing = (
        pixels(render(disc_shot(5.0, exposure=0.0, background=[0.1] * 3, glow=g, glow_spread=0.0)))
        for g in (0.0, 1.0)
    )
    changed = (plain != glowing).any(axis=2)
    across = np.arange(160) / 80.0 + 1.0 / 160.0 - 1.0
    distance = np.hypot(*np.meshgrid(across, across))
    assert changed[(distance > 0.12) & (distance < 0.2)].all()
    assert not changed[distance > 0.1 + 0.6].any()
    # Light that is nowhere brighter than white has none, whatever the look asks for.
    dim = light(lens_shot())
    exposure = -math.log2(dim.max()) - 0.01
    with_, without = (
        render(lens_shot(exposure=exposure, glow=g, glow_spread=0.5)) for g in (1.0, 0.0)
    )
    assert pixels(without).max() > 100
    assert with_.pixels == without.pixels


def test_a_glow_moves_smoothly_with_its_light():
    """A lamp moved by parts of a pixel: the glow is the formula's at each step, which has no grid."""
    look = Look(exposure=0.0, glow=1.0, glow_spread=0.3)
    session = _lpt2d.RenderSession(480, 270)
    try:
        for step in range(5):
            lamp = PointLight(id="lamp", position=[step * 0.2 / 135.0, 0.0])
            session.render_shot(make_shot([], [lamp], size=(480, 270)).to_cpp())
            seen = pixels(session.postprocess(look)).astype(float)
            error = seen - shown(np.array(session.read_light(), dtype=float), look)
            # Over blocks, where the dither averages out: no texel of the smaller images shows.
            blocks = error[:264].reshape(33, 8, 60, 8, 3).mean(axis=(1, 3))
            assert np.abs(blocks).max() < 0.4
    finally:
        session.close()


# ── Fill ────────────────────────────────────────────────────────────────


def test_every_closed_shape_is_filled_as_it_is_traced():
    """A path of curves, one with a rounded and an inward corner, an ellipse: the area that is filled."""
    shapes = {
        "curves": PathShape(id="s", vertices=[(0.6, 0.0), (0.7, 0.7, "smooth"), (0.0, 0.5), (-0.8, 0.8, "smooth"),
                                              (-0.5, 0.0), (-0.7, -0.8, "smooth"), (0.0, -0.5), (0.5, -0.8, "smooth")],
                            closed=True, material_id="solid"),
        "polygon": PathShape(id="s", vertices=[(-0.6, -0.6, 0.2), (0.6, -0.6), (0.6, 0.6), (0.0, 0.1), (-0.6, 0.6)],
                             closed=True, material_id="solid"),
        "ellipse": Ellipse(id="s", center=[0.1, 0.0], semi_a=0.7, semi_b=0.3, rotation=0.5, material_id="solid"),
        "open path": PathShape(id="s", vertices=[(0.6, 0.0), (0.7, 0.7, "smooth"), (0.0, 0.5)], closed=False,
                               material_id="solid"),
    }  # fmt: skip
    for name, shape in shapes.items():
        solid = {"solid": diffuse(1.0, fill=0.8)}
        shot = make_shot([shape], [], solid, exposure=0.0, size=(200, 200))
        image = unshown(pixels(render(shot))[..., 0], shot.look)
        pieces, closed = _lpt2d.trace_outline(shot.to_cpp().scene.shapes[0])
        if name == "ellipse":
            area = math.pi * 0.7 * 0.3
        elif not closed:
            area = 0.0
        else:  # the shoelace formula over the outline, finely cut
            fine = np.array(
                [
                    _conic_point(p, u)
                    for p in pieces
                    for u in np.linspace(0.0, 1.0, 200, endpoint=False)
                ]
            )
            area = 0.5 * abs(
                np.sum(fine[:, 0] * np.roll(fine[:, 1], -1) - np.roll(fine[:, 0], -1) * fine[:, 1])
            )
        # Each pixel is (2 / 200) ** 2 of the world, and a filled one has the material's fill.
        filled = image.sum() * (2.0 / 200) ** 2
        assert filled == pytest.approx(area * 0.8, rel=0.01, abs=1e-6), name


def _conic_point(piece, u: float) -> np.ndarray:
    p0, p1, p2, w = np.array(piece[0:2]), np.array(piece[2:4]), np.array(piece[4:6]), piece[6]
    if w == 0.0:
        return p0 + (p2 - p0) * u
    a, b, c = (1.0 - u) ** 2, 2.0 * w * u * (1.0 - u), u * u
    return (a * p0 + b * p1 + c * p2) / (a + b + c)


# ── Replaying the look on a traced frame ────────────────────────────────


@pytest.mark.parametrize(
    "look",
    [
        dict(exposure=-1.0),
        dict(style="aces2", glow=0.1, warmth=0.5, highlights=-1),
        dict(shadows=1.5, highlights=-2, warmth=0.5, tint=0.5),
        dict(curve=(0.4, 0.55, 0.6), shadow_tone=(-0.4, -0.8), highlight_tone=(0.5, 0.1)),
        dict(depth=0.2, color=0.5),
        dict(white=6.0, white_softness=1.0),
        dict(exposure=0.0, glow=0.5, glow_spread=0.5),
        dict(background=[0.1, 0.0, 0.2], opacity=0.5),
    ],
    ids=lambda look: ",".join(look),
)
def test_postprocess_equals_rendering_with_that_look(look):
    session = _lpt2d.RenderSession(160, 160)
    try:
        shot = lens_shot(exposure=-5.0)
        before = session.render_shot(shot.to_cpp())
        replay = session.postprocess(Look(**look))
        assert session.postprocess(shot.look).pixels == before.pixels
    finally:
        session.close()
    full = render(lens_shot(**look))
    assert_same_pixels(replay, full)
    assert np.abs(pixels(replay).astype(int) - pixels(before)).max() > 10  # the look did change
    assert replay.total_rays == full.total_rays


@pytest.mark.parametrize(
    ("look", "message"),
    [
        (dict(exposure=math.inf), "exposure must be finite"),
        (dict(warmth=1.1), "warmth"),
        (dict(tint=math.nan), "tint"),
        (dict(shadows=-2.01), "shadows"),
        (dict(highlights=3.01), "highlights"),
        (dict(curve=[0.3, 0.3, 0.75]), "curve"),
        (dict(shadow_tone=[0.75, 0.75]), "shadow_tone"),
        (dict(highlight_tone=[math.nan, 0]), "highlight_tone"),
        (dict(depth=-0.1), "depth must be >= 0"),
        (dict(color=-1.0), "color must be >= 0"),
        (dict(white=0.0), "white must be > 0"),
        (dict(white_softness=0.0), "white_softness must be > 0"),
        (dict(glow=-1.0), "glow must be >= 0"),
        (dict(glow_spread=1.5), "glow_spread must be between 0 and 1"),
        (dict(background=[0.0, 2.0, 0.0]), "background"),
        (dict(opacity=math.nan), "opacity must be between 0 and 1"),
    ],
    ids=lambda v: ",".join(v) if isinstance(v, dict) else "",
)
def test_a_look_that_means_nothing_is_refused(tmp_path, look, message):
    """By a session, rendering or replaying, and by a file (test_shot_format.py has the loader)."""
    shot = lens_shot(rays=1000, **look)
    session = _lpt2d.RenderSession(160, 160)
    try:
        with pytest.raises(ValueError, match=message):
            session.render_shot(shot.to_cpp())
        session.render_shot(lens_shot(rays=1000).to_cpp())
        with pytest.raises(ValueError, match=message):
            session.postprocess(Look(**look))
    finally:
        session.close()
    with pytest.raises(RuntimeError, match=message):
        shot.save(tmp_path / "a.json")
    assert not (tmp_path / "a.json").exists()


def test_postprocess_uses_the_latest_frame():
    other = PointLight(id="lamp", position=[0.6, -0.4])
    session = _lpt2d.RenderSession(160, 160)
    try:
        session.render_shot(lens_shot().to_cpp())
        session.render_shot(lens_shot(other).to_cpp())
        replay = session.postprocess(Look(exposure=-2.0))
    finally:
        session.close()
    assert_same_pixels(replay, render(lens_shot(other, exposure=-2.0)))


def test_postprocess_needs_a_frame_of_the_current_size():
    look = Look()
    session = _lpt2d.RenderSession(160, 160)
    try:
        with pytest.raises(RuntimeError, match="no frame"):
            session.postprocess(look)
        session.render_shot(lens_shot().to_cpp())
        session.resize(160, 160)  # the same size: the frame is still good
        session.postprocess(look)
        session.resize(168, 168)
        with pytest.raises(RuntimeError, match="no frame"):
            session.postprocess(look)
    finally:
        session.close()
    with pytest.raises(RuntimeError, match="closed"):
        session.postprocess(look)


# ── Seeds ───────────────────────────────────────────────────────────────


def test_seed_mode_decides_whether_noise_changes_from_frame_to_frame():
    def frame(mode: str, index: int) -> bytes:
        shot = lens_shot(rays=2_000)
        shot.trace.seed_mode = mode
        return render(shot, frame=index).pixels

    assert frame("deterministic", 0) == frame("deterministic", 1)
    assert frame("decorrelated", 0) != frame("decorrelated", 1)
    assert frame("decorrelated", 1) == frame("decorrelated", 1)
