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
from _render import exact_light, flux, headings, light, make_shot, paths, pixels, render, shown

import _lpt2d
from anim import (
    Arc,
    Circle,
    Ellipse,
    Group,
    LightSpectrum,
    Look,
    Path,
    PointLight,
    ProjectorLight,
    Segment,
    SegmentLight,
    Sky,
    TraceDefaults,
    Transform2D,
    absorber,
    diffuse,
    emissive,
    glass,
    mirror,
    mirror_box,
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


def test_amount_of_light_does_not_depend_on_the_ray_count():
    """Twenty times the rays is the same light: nothing is lost as they pile up."""
    few, many = (
        light(make_shot([LENS], [ABOVE], GLASS, rays=n)).mean() for n in (50_000, 1_000_000)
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


@pytest.mark.parametrize("wall", [mirror(0.9), diffuse(0.7)], ids=["mirror", "diffuse"])
def test_walls_keep_their_reflectance_at_each_bounce(wall):
    """In a closed room the k-th piece of a path carries reflectance ** k on average."""
    depth, rays = 10, 100_000
    room = mirror_box(0.9, 0.9, "wall", id_prefix="room")
    lamp = PointLight(id="lamp", position=[0.1, 0.05])
    s = paths(make_shot(room, [lamp], {"wall": wall}, bounces=depth), rays)
    expected = (1.0 - wall.reflectance**depth) / (1.0 - wall.reflectance)
    assert np.abs(s[:, 2:4]).max() < 0.9 + 1e-5  # nothing leaves the room
    assert flux(s).sum() / rays == pytest.approx(expected, rel=0.01)


def test_point_light_shines_evenly_in_all_directions():
    s = paths(make_shot([], [ABOVE]), 100_000)
    angles = np.arctan2(*headings(s).T[::-1])
    counts, _ = np.histogram(angles, bins=36, range=(-math.pi, math.pi))
    assert counts == pytest.approx(np.full(36, len(s) / 36), rel=0.02)


def angles(pieces: np.ndarray) -> np.ndarray:
    return np.arctan2(*headings(pieces).T[::-1])


def test_the_rays_traced_do_not_depend_on_how_many_are_asked_for_at_once():
    """A batch traces the rays of its numbers, each once, in an order of its own (`ray_of` in
    trace.comp): the first 50 000 rays are the same rays alone or among 130 000."""
    lamp = make_shot([], [ABOVE])
    counts = [1, 2, 3, 1000, 1001, 4096, 50_000, 50_001, 130_000]
    traced = [angles(paths(lamp, count)) for count in counts]
    assert [len(rays) for rays in traced] == counts
    # All different, but for the few that the 32-bit floats of a piece's ends bring together.
    assert len(np.unique(traced[-1])) > 0.9999 * counts[-1]
    # One ray more is the same rays and one more.
    for fewer, more in zip(traced, traced[1:], strict=False):
        assert np.isin(fewer, more).all()


def test_each_light_gets_its_share_of_the_rays_as_an_even_fan():
    """Also the one with a small share: its rays are as many as its share, all in different
    directions, and no direction is left out."""
    lamps = [
        PointLight(id=f"lamp {i}", position=[x, 0.0], intensity=intensity)
        for i, (x, intensity) in enumerate([(-0.5, 1.0), (0.0, 0.01), (0.5, 3.0)])
    ]
    rays = 1 << 17
    s = paths(make_shot([], lamps), rays)
    assert len(s) == rays
    for lamp in lamps:
        own = angles(s[s[:, 0] == lamp.position[0]])
        expected = rays * lamp.intensity / 4.01
        assert abs(len(own) - expected) <= 1.0
        assert len(np.unique(own)) > 0.9999 * len(own)
        gaps = np.diff(np.sort(own), append=np.sort(own)[0] + 2.0 * math.pi)
        assert gaps.max() < 2.0 * (2.0 * math.pi / len(own))


def test_a_light_that_is_off_sends_nothing():
    on = PointLight(id="on", position=[-0.5, 0.0])
    off = PointLight(id="off", position=[0.5, 0.0], intensity=0.0)
    for lamps in ([on, off], [off, on], [off, on, off]):
        s = paths(make_shot([], lamps), 100_000)
        assert len(s) == 100_000
        assert (s[:, 0] == -0.5).all()
    dark = make_shot([], [off], rays=10_000, size=(32, 32))
    assert len(paths(dark, 10_000)) == 0
    assert not light(dark).any()


# ── Spectra ─────────────────────────────────────────────────────────────

WAVELENGTHS = np.arange(380.5, 780.0, 1.0)
RGB = np.array([_lpt2d.wavelength_to_rgb(float(nm)) for nm in WAVELENGTHS])


def colour_of(spectrum) -> np.ndarray:
    """What a lamp of intensity 1 with this spectrum sends out, a white lamp sending (1, 1, 1)."""
    lamp = PointLight(id="lamp", position=[0.1, 0.05], spectrum=spectrum)
    white = PointLight(id="lamp", position=[0.1, 0.05])
    sums = [
        light(make_shot([], [source], size=(64, 64), rays=400_000)).sum(axis=(0, 1))
        for source in (lamp, white)
    ]
    return sums[0] / sums[1]


@pytest.mark.parametrize("kelvin", [3000.0, 5500.0, 9000.0])
def test_a_black_body_emits_by_plancks_law_with_the_power_of_its_intensity(kelvin):
    """Its radiance per wavelength, brought to a mean of 1 over the visible range as an even spectrum has."""
    planck = 1.0 / (WAVELENGTHS**5 * np.expm1(1.438776877e7 / (WAVELENGTHS * kelvin)))
    expected = (planck[:, None] * RGB).mean(axis=0) / planck.mean()
    assert colour_of(LightSpectrum.blackbody(kelvin)) == pytest.approx(expected, rel=0.02)
    # Redder when cooler: the red there is to the blue falls with the temperature.
    assert (expected[0] / expected[2] > 1.0) == (kelvin < 5400.0)


@pytest.mark.parametrize(
    "colour", [(0.8, 0.3, 0.2), (0.2, 0.6, 0.3), (0.3, 0.4, 0.9), (0.5, 0.5, 0.5)]
)
def test_a_coloured_light_is_white_light_through_a_filter_of_that_colour(colour):
    response = np.array([_lpt2d.color_response(colour, float(nm)) for nm in WAVELENGTHS])
    measured = colour_of(LightSpectrum.colored(colour))
    assert measured == pytest.approx((response[:, None] * RGB).mean(axis=0), rel=0.02)
    assert measured == pytest.approx(
        colour, abs=0.02
    )  # and the filter looks the colour it is named by


@pytest.mark.parametrize("lamp", ["sodium", "mercury", "white LED", "fluorescent", "blue laser"])
def test_a_spectrum_of_lines_has_the_colour_of_its_lines_each_by_its_share(lamp):
    """Each line a bell of its width about its wavelength, or that wavelength alone."""
    spectrum = LightSpectrum.lamp(lamp)
    fine = np.arange(380.0, 780.01, 0.25)
    rgb = np.array([_lpt2d.wavelength_to_rgb(float(nm)) for nm in fine])
    expected, shares = np.zeros(3), sum(weight for _, _, weight in spectrum.lines)
    for nm, width, weight in spectrum.lines:
        if width == 0.0:
            colour = np.array(_lpt2d.wavelength_to_rgb(nm))
        else:
            bell = np.exp(-0.5 * ((fine - nm) / (width / 2.3548200450309493)) ** 2)
            colour = (bell[:, None] * rgb).sum(axis=0) / bell.sum()
        expected += weight / shares * colour
    # As bright in all as an even spectrum where it is as bright to the eye: a few per cent of
    # that is what the tails of the widest bells past the ends of the spectrum come to.
    assert colour_of(spectrum) == pytest.approx(expected, abs=0.012 * np.abs(expected).max())


@pytest.mark.parametrize("sampling", ["standard", "weighted"])
def test_positive_lamps_have_support_and_pay_for_their_discrete_share(sampling):
    # Primary zero has light coordinates 0 and 2**32-1 on these frames.
    # A lamp too faint for even a single tick gets one at either end.
    faint = PointLight(position=(-0.2, 0), intensity=1e-10)
    strong = PointLight(position=(0.7, 0))
    session = _lpt2d.RenderSession(32, 32, sampling=sampling)

    def first(lights, frame):
        shot = make_shot(lights=lights, bounces=1)
        shot.trace.seed_mode = "decorrelated"
        return session.trace_paths(shot.to_cpp(), 1, frame)[0]

    try:
        white = first([strong], 0)[4:7]
        for lights, frame in (([faint, strong], 1764070335), ([strong, faint], -2067135365)):
            ray = first(lights, frame)
            assert ray[0] == pytest.approx(-0.2)
            np.testing.assert_allclose(ray[4:7], white * (1e-10 * 2**32), rtol=2e-6)
    finally:
        session.close()


@pytest.mark.parametrize("sampling", ["standard", "weighted"])
def test_faint_lines_keep_their_weight_at_both_ends_of_the_spectrum(sampling):
    # Tinted glass forces spectral transport. Use an actual 32-bit
    # coordinate near each end of the CDF, 40 and 2**32 - 28 respectively.
    blue, red = (455, 0, 1e-8), (613, 0, 1)
    session = _lpt2d.RenderSession(32, 32, sampling=sampling)

    def first(lines, frame):
        shot = make_shot(
            [Circle("glass", center=(0, 0), radius=0.8)],
            [PointLight(spectrum=LightSpectrum.of_lines(lines))],
            {"glass": glass(1.0, absorption=1.5, color=(1, 0.2, 0.05))},
            bounces=1,
        )
        shot.trace.seed_mode = "decorrelated"
        return session.trace_paths(shot.to_cpp(), 1, frame)[:, 4:7]

    try:
        pure = first([blue], 0)[0]
        share = 1e-8 / (1 + 1e-8)
        expected = pure * (0.25 * share * 2**32 / round(share * 2**32))
        for lines, frame in (([blue, red], 290844864), ([red, blue], 202489133)):
            packet = first(lines, frame)
            assert len(packet) == 4
            np.testing.assert_allclose(packet[packet[:, 2].argmax()], expected, rtol=2e-6)
    finally:
        session.close()


@pytest.mark.parametrize("sampling,ticks", [("standard", 16), ("weighted", 64)])
def test_rare_reflections_pay_for_the_integer_event_interval(sampling, ticks):
    # Primary zero at the first event, in units of 2**-32. The 24-bit
    # coordinate used to map all of these cases to the same decision.
    frames = {
        0: -700474759,
        1: 2098912519,
        15: 1521979953,
        16: 20134892,
        63: 640583363,
        65: 1815328110,
    }
    session = _lpt2d.RenderSession(32, 32, sampling=sampling)
    try:
        for reflectance, count in ((2**-28, ticks), (2**-35, 1)):
            shot = make_shot(
                [Segment("m", a=(0, -1), b=(0, 1))],
                [ProjectorLight(position=(-0.5, 0), source_radius=0, spread=0)],
                {"m": mirror(reflectance)},
                bounces=2,
            )
            shot.trace.seed_mode = "decorrelated"
            for value, frame in frames.items():
                pieces = session.trace_paths(shot.to_cpp(), 1, frame)
                assert len(pieces) == 1 + (value < count)
                if len(pieces) == 2:
                    reflected = pieces[pieces[:, 2] < pieces[:, 0]][0]
                    incident = pieces[pieces[:, 2] > pieces[:, 0]][0]
                    np.testing.assert_allclose(
                        reflected[4:7] / incident[4:7] * (count / 2**32), reflectance, rtol=2e-6
                    )
    finally:
        session.close()


def test_one_sharp_line_is_a_laser():
    line = light(make_shot([], [PointLight(spectrum=LightSpectrum.of_lines([(632.8, 0.0, 3.0)]))]))
    laser = light(make_shot([], [PointLight(spectrum=LightSpectrum.range(632.8, 632.8))]))
    assert np.abs(line - laser).max() <= 1e-6 * laser.max()


def test_a_band_of_wavelengths_has_the_colour_of_that_part_of_the_spectrum():
    band = (WAVELENGTHS > 560.0) & (WAVELENGTHS < 640.0)
    measured = colour_of(LightSpectrum.range(560.0, 640.0))
    assert measured[:2] == pytest.approx(RGB[band].mean(axis=0)[:2], rel=0.02)
    assert measured[2] < 0.01  # sRGB has no blue this yellow: the light is outside its gamut


# ── Beams ───────────────────────────────────────────────────────────────


@pytest.mark.parametrize("softness", [0.0, 0.4, 1.0])
@pytest.mark.parametrize("spread", [0.05, 1.2, 2.0 * math.pi])
def test_a_beam_is_even_in_the_middle_and_fades_as_a_raised_cosine_at_its_edge(softness, spread):
    """The share `softness` of the way from the axis to the edge is the fade; every ray carries the same."""
    lamp = ProjectorLight(id="lamp", position=[0.0, 0.0], direction=[0.6, 0.8], source_radius=0.0,
                          spread=spread, softness=softness)  # fmt: skip
    s = paths(make_shot([], [lamp]), 100_000)
    assert len(s) == 100_000 and flux(s).std() < 1e-3 * flux(s).mean()
    turn = np.arctan2(headings(s) @ [-0.8, 0.6], headings(s) @ [0.6, 0.8])  # from the axis
    half = spread / 2.0
    fade = softness * half
    flat = half - fade

    def within(angle):
        """The share of the beam's light no further than `angle` from its axis."""
        x = np.clip((angle - flat) / fade, 0.0, 1.0) if fade > 0.0 else 0.0
        return (np.minimum(angle, flat) + 0.5 * fade * (x + np.sin(np.pi * x) / np.pi)) / (
            flat + 0.5 * fade
        )

    away = np.sort(np.abs(turn))
    assert away[-1] <= half + 1e-6  # a direction is a pair of floats
    assert np.abs(within(away) - (np.arange(len(away)) + 0.5) / len(away)).max() < 2e-3
    assert abs(np.mean(turn > 0.0) - 0.5) < 2e-3  # as much on one side as on the other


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


def test_light_beside_a_glowing_bar_is_pi_e_over_2_and_its_body_shows_twice_that():
    """A surface of emission e sends e / 2 per radian every way outwards, so at a point that sees it
    under an angle a the light is e a / 2: pi e / 2 right beside a long one. Its body shows as
    bright as that from every side: pi e, in the unit of the light beside it, and as much more
    when the light is traced at twice the intensity."""
    emission, half_length, half_width = 0.7, 0.9, 0.2
    bar = rectangle((0.0, 0.0), 2 * half_width, 2 * half_length, "glowing")
    glowing = {"glowing": emissive(emission, color=(1.0, 0.5, 0.2))}
    shot = make_shot([bar], [], glowing, rays=1_000_000, size=(100, 100), exposure=-3.0)
    image = light(shot)
    colour = np.array([1.0, 0.5, 0.2])
    beside = image[45:55, 62:66].mean(axis=0)  # the columns from x = 0.24 to 0.32, about y = 0
    away = np.array([0.05, 0.07, 0.09, 0.11])
    expected = np.outer(emission * np.arctan(half_length / away), colour)
    assert beside == pytest.approx(expected, rel=0.02)
    assert not image[20:80, 42:58].any()  # the light that is traced leaves the body dark

    look = Look(exposure=-3.0)
    for intensity in (1.0, 2.0):
        shot.trace = TraceDefaults(rays=0, intensity=intensity)
        body = pixels(render(shot))[20:80, 42:58].reshape(-1, 3)
        expected = shown(np.pi * emission * intensity * colour, look)
        # Rounding, the dither, and the fit of the colour's spectrum.
        assert np.abs(body - expected).max() < 2.5


def test_exposure_recovers_bright_and_faint_bodies_in_the_same_frame():
    # Reuse the session for the two extremes separately, together and back to normal.
    expected = shown(np.full(3, np.pi), Look(exposure=-3.0))
    session = _lpt2d.RenderSession(60, 60)
    try:
        for stops in [(-32,), (32,), (-32, 0, 32), (0,)]:
            discs = [
                Circle(id=str(i), center=((i - 1) * 2 / 3, 0), radius=0.25, material_id=str(i))
                for i in range(len(stops))
            ]
            materials = {str(i): emissive(2.0**e) for i, e in enumerate(stops)}
            shot = make_shot(discs, [], materials, rays=0, size=(60, 60))
            session.render_shot(shot.to_cpp())
            for i, e in enumerate(stops):
                frame = pixels(session.postprocess(Look(exposure=-3.0 - e)))
                middle = frame[27:33, 7 + 20 * i : 13 + 20 * i]
                assert np.abs(middle - expected).max() < 2.5
    finally:
        session.close()


def test_a_fill_adds_its_own_colour_to_a_glowing_body():
    """A white body in warm light: its core is hotter and whiter than what it sends out."""
    warm, look = np.array([1.0, 0.4, 0.1]), Look(exposure=-3.0)
    glowing = {"g": emissive(0.5, diffuse(0.9, fill=1.2), color=tuple(warm))}
    disc = Circle(id="d", center=[0.0, 0.0], radius=0.5, material_id="g")
    body = pixels(render(make_shot([disc], [], glowing, rays=0, exposure=-3.0)))[60:100, 60:100]
    expected = shown(np.pi * 0.5 * warm + 1.2, look)
    assert np.abs(body - expected).max() < 2.5


def test_the_body_of_a_neon_tube_has_the_colour_of_its_light():
    """The lines of neon are outside the display's gamut: the body goes into it as the light does."""
    spectrum = LightSpectrum.lamp("neon")
    glowing = {"g": emissive(1.0, spectrum=spectrum)}
    disc = Circle(id="d", center=[0.0, 0.0], radius=0.5, material_id="g")
    lamp = PointLight(id="l", position=[0.0, 0.0], spectrum=spectrum)
    around = light(make_shot([], [lamp], {}, rays=400_000)).sum(axis=(0, 1))
    white = light(make_shot([], [PointLight(id="l", position=[0.0, 0.0])], {}, rays=400_000))
    colour = around / white.sum(axis=(0, 1))
    assert colour.min() < -0.01
    body = pixels(render(make_shot([disc], [], glowing, rays=0, exposure=-3.0)))[60:100, 60:100]
    assert np.abs(body - shown(np.pi * colour, Look(exposure=-3.0))).max() < 2.5


def test_the_light_of_bodies_that_overlap_adds_up_before_it_is_fitted_to_the_display():
    """A blue and a green line, each outside what the display can show: two bodies one over the
    other show as one body of both lines does, and not as the two colours the display makes of them."""
    look = Look(exposure=-3.0)

    def middle(*glowing) -> np.ndarray:
        discs = [
            Circle(id=f"d{i}", center=[0.0, 0.0], radius=0.5, material_id=f"m{i}")
            for i in range(len(glowing))
        ]
        materials = {f"m{i}": m for i, m in enumerate(glowing)}
        shot = make_shot(discs, [], materials, rays=0, size=(60, 60), exposure=look.exposure)
        return pixels(render(shot))[25:35, 25:35].reshape(-1, 3).mean(axis=0)

    def lit(*wavelengths) -> LightSpectrum:
        return LightSpectrum.of_lines([(nm, 0.0, 1.0) for nm in wavelengths])

    blue, green = (np.array(_lpt2d.wavelength_to_rgb(nm)) for nm in (450.0, 560.0))
    both = middle(emissive(1.0, spectrum=lit(450.0)), emissive(1.0, spectrum=lit(560.0)))
    assert both == pytest.approx(shown(np.pi * (blue + green), look), abs=1.0)
    assert both == pytest.approx(middle(emissive(2.0, spectrum=lit(450.0, 560.0))), abs=0.5)
    fitted = shown(np.pi * blue, look), shown(np.pi * green, look)
    assert middle(emissive(1.0, spectrum=lit(450.0))) == pytest.approx(fitted[0], abs=1.0)
    assert middle(emissive(1.0, spectrum=lit(560.0))) == pytest.approx(fitted[1], abs=1.0)


@pytest.mark.parametrize(
    "other", [None, (0.2, 0.4, 1.0)], ids=["into glass", "into another colour"]
)
def test_an_edge_that_glows_fades_round_a_corner(other):
    """The top of a block of glass glows, and round a corner gives way to the glass or to a side of
    another colour. A stretch of surface of emission e gives a point that sees it under an angle a
    the light e a / 2 in the colour of its emission, times the share there is of it: the smoothstep
    of how far round the corner it is. The surfaces are mirrors of yet another colour, which counts for
    nothing, and so does the glass."""
    emission, radius, warm = 0.6, 0.5, (1.0, 0.5, 0.2)
    base = mirror(0.9, color=(0.1, 1.0, 0.3))
    materials = {
        "g": glass(1.5, absorption=1.0, color=(0.2, 1.0, 0.4)),
        "top": emissive(emission, base, color=warm),
        "side": emissive(emission, base, color=other or (1.0, 1.0, 1.0)),
    }
    # The corner is an arc about (-0.2, -0.2), from the right side at angle 0 to the top at a right one.
    side = (0.3, -0.8, 0.0, "side") if other else (0.3, -0.8)
    block = Path("g", id="block", closed=True, vertices=[(-0.8, -0.8), side, (0.3, 0.3, radius, "top"), (-0.8, 0.3)])  # fmt: skip
    image = light(make_shot([block], [], materials, rays=2_000_000, size=(80, 80)))

    angle = (np.arange(2000) + 0.5) / 2000 * 0.5 * np.pi
    x = angle / (0.5 * np.pi)
    top = x * x * (3.0 - 2.0 * x)
    flat = (np.arange(600) + 0.5) / 600 * 0.6
    out = np.stack([np.cos(angle), np.sin(angle)], axis=1)
    # Points of the surface, the way out there, the length each stands for, and how much of each surface.
    stretches = [
        (radius * out - 0.2, out, 0.5 * np.pi * radius / 2000, top),
        (np.stack([flat - 0.8, np.full(600, 0.3)], axis=1), np.array([[0.0, 1.0]]), 0.001, np.ones(600)),
        (np.stack([np.full(600, 0.3), flat - 0.8], axis=1), np.array([[1.0, 0.0]]), 0.001, np.zeros(600)),
    ]  # fmt: skip

    def expected(p):
        seen = np.zeros(2)
        for at, way, step, share in stretches:
            d = p - at
            under = np.maximum((d * way).sum(axis=1), 0.0) / (d * d).sum(axis=1) * step
            seen += (under * share).sum(), (under * (1.0 - share)).sum()
        colours = np.array([warm, other or (0.0, 0.0, 0.0)])
        return 0.5 * emission * seen @ colours

    centre = (np.arange(80) + 0.5) / 40.0 - 1.0
    checked = 0
    for row in range(0, 80, 5):  # squares of five by five pixels, the top row first
        for column in range(0, 80, 5):
            xs, ys = centre[column : column + 5], -centre[row : row + 5]
            if xs[0] < 0.34 and ys[-1] < 0.34 and not np.hypot(xs[0] + 0.2, ys[-1] + 0.2) > 0.54:
                continue  # the block, or left of it
            want = np.mean([expected(np.array([x, y])) for x in xs for y in ys], axis=0)
            got = image[row : row + 5, column : column + 5].mean(axis=(0, 1))
            assert got == pytest.approx(want, rel=0.03, abs=0.004), (xs[2], ys[2])
            checked += 1
    assert checked > 100
    assert not image[35:65, 12:40].any()  # none of it is sent into the glass


def test_glass_does_not_show_the_glow_of_its_surface_and_what_glows_itself_does():
    """What the inside shows is of the material inside: nothing for clear glass in a surface that
    glows; pi e for a solid that glows; and for glass that glows under a silver coat, its own."""
    glowing, look = emissive(0.5, color=(1.0, 0.5, 0.2)), Look(exposure=-3.0)

    def middle(material, **surface):
        disc = Circle(id="d", radius=0.5, material_id="m", **surface)
        materials = {"m": material, "coat": glowing, "silver": mirror(1.0)}
        return pixels(render(make_shot([disc], [], materials, rays=0, size=(60, 60), exposure=-3.0)))[25:35, 25:35]  # fmt: skip

    assert not middle(glass(1.5), surface_id="coat").any()
    lit = shown(np.pi * 0.5 * np.array([1.0, 0.5, 0.2]), look)
    assert np.abs(middle(glowing) - lit).max() < 2.5
    own = emissive(0.5, glass(1.5), color=(1.0, 0.5, 0.2))
    assert np.abs(middle(own, surface_id="silver") - lit).max() < 2.5


def test_a_wall_glows_in_one_colour_and_reflects_in_another():
    """What leaves the wall itself is of its emission's spectrum, what it scatters of a white lamp of
    its own colour."""
    blue, red = (0.1, 0.2, 1.0), (1.0, 0.2, 0.1)
    to_rgb = np.array(_lpt2d.wxyz_to_rgb())
    wall = Segment(id="w", a=[-1.0, 0.0], b=[1.0, 0.0], material_id="m")

    def colour(pieces):
        rgb = (pieces[:, 4:7] @ to_rgb.T).sum(axis=0)
        return rgb / rgb.max()

    glow = emissive(1.0, diffuse(1.0, color=red), color=blue)
    own = paths(make_shot([wall], [], {"m": glow}), 50_000)
    assert colour(own) == pytest.approx(np.array(blue), abs=0.01)
    lamp = PointLight(id="l", position=[0.0, 0.5])
    s = paths(make_shot([wall], [lamp], {"m": diffuse(1.0, color=red)}), 50_000)
    assert colour(s[np.abs(s[:, 1]) < 1e-6]) == pytest.approx(np.array(red), abs=0.02)
    # Both at once: the lamp's light off the wall is what the wall alone does not account for.
    both = paths(make_shot([wall], [lamp], {"m": glow}), 200_000)
    leaving = (both[np.abs(both[:, 1]) < 1e-6][:, 4:7] @ to_rgb.T).sum(axis=0) / 200_000
    lit = math.atan2(1.0, 0.5) / math.pi  # the share of the lamp's rays that meet the wall
    # 3 of light in all: 2 from the two units of wall (1 per unit of length), 1 from the lamp.
    expected = (2.0 * np.array(blue) + lit * np.array(red)) / 3.0
    assert leaving == pytest.approx(expected, abs=0.01)


BEAM = ProjectorLight(
    id="beam", position=[0.0, 0.8], direction=[0.0, -1.0], source_radius=0.5, spread=0.0
)


def assert_same_light(a, b):
    """The same rays, up to float rounding: their exact images are one image."""
    first, second = exact_light(a, 20_000), exact_light(b, 20_000)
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
        make_shot([polygon(corners, "glass", id="p")], [BEAM], GLASS),
        make_shot([polygon(corners[::-1], "glass", id="p")], [BEAM], GLASS),
    )


def test_a_lamp_alone_gives_one_over_two_pi_r():
    """The unit of light: a point lamp of intensity 1 in empty space, at distance r, in every
    channel (white is 1, 1, 1), at two image sizes."""
    for size in (64, 128):
        shot = make_shot(
            [], [PointLight(id="lamp", position=[0.0, 0.0])], {}, rays=400_000, size=(size, size)
        )
        image = light(shot)
        bounds = shot.camera.bounds
        xs = np.linspace(bounds.min[0], bounds.max[0], 2 * size + 1)[1::2]
        ys = np.linspace(bounds.max[1], bounds.min[1], 2 * size + 1)[1::2]
        r = np.hypot(*np.meshgrid(xs, ys))
        ring = (r > 0.3 * xs.max()) & (r < 0.9 * xs.max())
        assert (image * (2.0 * np.pi * r)[..., None])[ring].mean(axis=0) == pytest.approx(
            [1.0] * 3, rel=5e-3
        )


# ── The sky ──────────────────────────────────────────────────────────────


def under_a_sky(shapes=(), materials=None, *, sky=0.25, rays=1_500_000, depth=40):
    """The light, as one number a pixel, of the square [-1, 1] x [-1, 1] under a sky alone, and
    how far each pixel is from the middle."""
    shot = make_shot(shapes, [], materials, rays=rays, size=(100, 100), bounces=depth)
    shot.scene.sky = Sky(sky)
    xs = np.linspace(-1.0, 1.0, 201)[1::2]
    return light(shot).mean(axis=2), np.hypot(*np.meshgrid(xs, xs[::-1]))


def test_a_sky_gives_empty_space_its_intensity_everywhere():
    """In the unit a lamp is measured in: a sky of 0.25 is the light 0.25 at every point."""
    level, _ = under_a_sky()
    assert level.mean() == pytest.approx(0.25, rel=5e-3)
    # The same in every tenth of the image each way: all that differs is noise.
    assert level.reshape(10, 10, 10, 10).mean(axis=(1, 3)) == pytest.approx(0.25, rel=0.02)


def test_what_gives_back_all_its_light_is_not_seen_under_a_sky():
    """Light the same from every side stays so about a perfect mirror, whatever its shape: each
    direction it hides it replaces with another that carries as much."""
    foil = Segment(id="foil", a=[-0.6, -0.5], b=[0.5, 0.2], material_id="mirror")
    bowl = Arc(
        id="bowl", center=[0.3, 0.5], radius=0.35, angle_start=3.4, sweep=2.6, material_id="mirror"
    )
    level, _ = under_a_sky([foil, bowl], {"mirror": mirror(1.0)})
    assert level.reshape(10, 10, 10, 10).mean(axis=(1, 3)) == pytest.approx(0.25, rel=0.03)


def test_glass_holds_its_index_times_the_light_of_the_sky():
    """Where light reaches it from every side: at the middle of a disc. Nearer its rim are
    directions no light from outside can take, and the light falls under that of the sky."""
    disc = Circle(id="disc", center=[0.0, 0.0], radius=0.7, material_id="glass")
    level, r = under_a_sky([disc], GLASS, rays=3_000_000)
    assert level[r < 0.12].mean() == pytest.approx(1.5 * 0.25, rel=0.02)
    assert level[(r > 0.6) & (r < 0.68)].mean() < 0.25
    assert level[r > 0.75].mean() == pytest.approx(0.25, rel=0.01)


def test_a_black_disc_takes_from_the_sky_the_directions_it_hides():
    """At a distance d from the middle of a disc of radius R that gives nothing back, the sky is
    hidden over an angle 2 asin(R / d) of the whole turn: the soft dark about what stands in it."""
    disc = Circle(id="disc", center=[0.0, 0.0], radius=0.2, material_id="black")
    level, r = under_a_sky([disc], {"black": absorber()}, rays=3_000_000)
    for d in (0.25, 0.4, 0.7, 0.95):
        ring = np.abs(r - d) < 0.02
        hidden = np.arcsin(0.2 / r[ring]) / np.pi
        assert level[ring].mean() == pytest.approx(0.25 * (1.0 - hidden).mean(), rel=0.015)


def test_a_sky_and_a_lamp_add_up():
    lamp = PointLight(id="lamp", position=[0.2, -0.1], intensity=0.5)
    both = make_shot([LENS], [lamp], GLASS, rays=1_500_000)
    both.scene.sky = Sky(0.1, LightSpectrum.blackbody(9000.0))
    alone = make_shot([LENS], [lamp], GLASS, rays=1_500_000)
    sky = make_shot([LENS], [], GLASS, rays=1_500_000)
    sky.scene.sky = both.scene.sky
    together, a, b = light(both), light(alone), light(sky)
    assert together.mean(axis=(0, 1)) == pytest.approx((a + b).mean(axis=(0, 1)), rel=5e-3)
    assert b.mean(axis=(0, 1))[2] > 1.2 * b.mean(axis=(0, 1))[0]  # a cold sky is blue


def test_a_sky_reaches_all_an_image_shows():
    """An image wider than its camera's bounds shows more than them, and the sky is there too."""
    shot = make_shot(
        [], [], {}, rays=1_500_000, size=(200, 50)
    )  # the square, and as much again thrice
    shot.scene.sky = Sky(0.25)
    level = light(shot).mean(axis=2)
    assert level.reshape(5, 10, 10, 20).mean(axis=(1, 3)) == pytest.approx(0.25, rel=0.03)
