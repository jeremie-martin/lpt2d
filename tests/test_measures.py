"""The measures of a picture (docs/FRAME_ANALYSIS.md): on pictures whose answer is worked out by
hand, at two resolutions, and against the same formulas in NumPy (_measures.py) on a render."""

from __future__ import annotations

import math
import subprocess

import _measures as ref
import numpy as np
import pytest
from _render import make_shot, pixels, scene_shot

import _lpt2d
from anim import Camera2D, Circle, Path, PointLight, Transform2D, diffuse, measure, measure_film
from anim.types import Group

TWO_SIZES = [(180, 320), (270, 480)]
GROUPS = ("tone", "color", "detail", "edges")


def grey(level) -> np.ndarray:
    """A picture of that L* everywhere: 0 to 1, not rounded to 8 bits."""
    return np.repeat(ref.grey_of(level)[..., None], 3, axis=-1)


def grid(size) -> tuple[np.ndarray, np.ndarray]:
    """Where the middle of each pixel is: right and down, in heights."""
    height, width = size
    y, x = np.mgrid[:height, :width]
    return (x + 0.5) / height, (y + 0.5) / height


def halves(size, left, right) -> np.ndarray:
    """A picture of two colours, 8-bit codes, side by side."""
    image = np.empty((*size, 3), np.uint8)
    image[:, : size[1] // 2], image[:, size[1] // 2 :] = left, right
    return image


def normal(z) -> np.ndarray:
    """The integral of a gaussian: a step from 0 to 1 blurred by a standard deviation of 1."""
    return 0.5 * (1.0 + np.vectorize(math.erf)(np.asarray(z) / math.sqrt(2.0)))


BLURRED = 2.0 * 1.2815515655446004  # 10 to 90 % width of such a step


# ── Tone ────────────────────────────────────────────────────────────────


@pytest.mark.parametrize("size", TWO_SIZES)
def test_tone_of_black_and_white(size):
    t = measure(halves(size, 0, 255), "tone").tone
    assert (t.mean, t.deviation) == (50.0, 50.0)
    assert (t.p1, t.p5, t.p50, t.p95, t.p99) == (0.0, 0.0, 0.0, 100.0, 100.0)
    assert (t.clipped, t.dark) == (0.5, 0.5)
    half = size[0] * size[1] // 2
    assert t.histogram == [half] + [0] * 98 + [half]


def test_percentiles_are_of_the_pixel_at_that_rank():
    """Of 100 pixels the 5th percentile is the 5th: one more or one fewer dark pixel moves it."""
    for dark in (4, 5):
        image = np.full((10, 10, 3), 119, np.uint8)
        image.reshape(-1, 3)[:dark] = 0
        t = measure(image, "tone").tone
        assert t.p5 == (0.0 if dark == 5 else 50.03)  # the L* of code 119, to a hundredth
        assert (t.p1, t.p50, t.p99) == (0.0, 50.03, 50.03)


def test_one_channel_at_its_maximum_is_clipped():
    image = np.full((8, 8, 3), 100, np.uint8)
    image[0, :3] = [[255, 0, 0], [0, 255, 0], [0, 0, 255]]
    image[0, 3] = 254
    assert measure(image, "tone").tone.clipped == 3 / 64


def test_tone_is_exact_on_8_bits():
    """Any colours: every level, rank and count is that of double precision."""
    image = np.random.default_rng(1).integers(0, 256, (301, 407, 3), np.uint8)
    image[:100] //= 16  # and many dark ones, where levels are close
    t, expected = measure(image, "tone").tone, ref.tone(image / 255.0)
    assert t.histogram == expected["histogram"].tolist()
    for name in ("p1", "p5", "p50", "p95", "p99"):
        assert getattr(t, name) == pytest.approx(expected[name], abs=1e-9)
    for name in ("mean", "deviation", "clipped", "dark"):
        assert getattr(t, name) == pytest.approx(expected[name], abs=1e-9)


# ── Colour ──────────────────────────────────────────────────────────────


@pytest.mark.parametrize("size", TWO_SIZES)
def test_color_of_red_and_green(size):
    """Oklab has red at a chroma of 0.2577 and 29.2 degrees, green at 0.2948 and 142.5."""
    c = measure(halves(size, [255, 0, 0], [0, 255, 0]), "color").color
    assert c.chroma == pytest.approx((0.2577 + 0.2948) / 2, abs=3e-4)
    assert c.chroma_p95 == pytest.approx(0.2948, abs=3e-4)
    expected = np.zeros(36)
    expected[2], expected[14] = 0.2577 / 0.5525, 0.2948 / 0.5525  # the stronger colour weighs more
    assert c.hues == pytest.approx(expected, abs=1e-3)
    # Red less green is 255 and then -255, yellow less blue 127.5 in both.
    assert c.colorfulness == pytest.approx(255.0 + 0.3 * 127.5, rel=1e-5)


def test_grey_has_no_color():
    image = np.repeat(np.arange(256, dtype=np.uint8)[None, :, None], 3, axis=2)
    c = measure(np.repeat(image, 16, axis=0), "color").color
    assert (c.chroma, c.chroma_p95, c.colorfulness) == (0.0, 0.0, 0.0)
    assert c.hues == [0.0] * 36


def test_threads_that_count_the_same_color_lose_nothing():
    """Every time: a large picture in which every pixel counts in one place."""
    blue = np.zeros((1080, 1920, 3), np.uint8)
    blue[..., 2] = 255
    for _ in range(20):
        m = measure(blue, "tone", "color")
        assert m.color.chroma == m.color.chroma_p95 == pytest.approx(0.3132, abs=3e-4)
        assert m.color.hues[26] == 1.0
        assert m.color.colorfulness == pytest.approx(0.3 * 255.0)
        assert max(m.tone.histogram) == 1080 * 1920


# ── Detail ──────────────────────────────────────────────────────────────


@pytest.mark.parametrize("size", TWO_SIZES)
@pytest.mark.parametrize("waves", [2, 8, 16])
def test_detail_of_a_sine_wave_is_its_rms_in_the_band_of_its_size(size, waves):
    x, y = grid(size)
    d = measure(grey(50.0 + 10.0 * np.cos(2.0 * np.pi * waves * y)), "detail").detail
    band = d.size.index(1.0 / waves)
    for i, shown in enumerate(d.lightness):
        assert shown == pytest.approx(
            10.0 / math.sqrt(2.0) * ref.answer(i - band), rel=0.04, abs=0.02
        )
    assert max(d.color) < 2e-3


@pytest.mark.parametrize("size", TWO_SIZES)
def test_detail_of_an_edge_is_in_every_band_and_of_a_ramp_in_the_widest(size):
    """What two gaussians make of a step of height C differs by C^2 sigma sqrt(2 / pi) (sqrt(5) -
    3 / sqrt(2)) in the integral of its square: bands of an edge fall by sqrt(2) an octave."""
    x, _ = grid(size)
    across = x.max() + x.min()
    edge = measure(grey(np.where(x < across / 2, 30.0, 70.0)), "detail").detail
    ramp = measure(grey(30.0 + 40.0 * x / across), "detail").detail
    for i in range(2, len(edge.size) - 2):  # from 16 pixels up, where the edge's own do not show
        sigma = edge.size[i] / ref.PERIOD
        share = sigma * math.sqrt(2.0 / math.pi) * (math.sqrt(5.0) - 3.0 / math.sqrt(2.0)) / across
        assert edge.lightness[i] == pytest.approx(40.0 / ref.PEAK * math.sqrt(share), rel=0.03)
        assert ramp.lightness[i] < 0.12 * edge.lightness[i]


def test_detail_agrees_between_two_resolutions():
    """A picture and itself at half the size, where both have the pixels for the band."""
    session = _lpt2d.RenderSession(960, 540)
    try:
        large = pixels(session.render_shot(scene_shot("prism", rays=2_000_000, size=(960, 540))))
    finally:
        session.close()
    large = large / 255.0
    small = large.reshape(270, 2, 480, 2, 3).mean(axis=(1, 3))
    a, b = measure(large, "detail").detail, measure(small, "detail").detail
    assert a.size[: len(b.size)] == b.size == [1.0 / 2**i for i in range(7)]
    assert b.lightness[:6] == pytest.approx(a.lightness[:6], rel=0.03)
    assert b.lightness[6] == pytest.approx(a.lightness[6], rel=0.1)  # four pixels to the wave


# ── Edges ───────────────────────────────────────────────────────────────


@pytest.mark.parametrize("size", TWO_SIZES)
def test_the_narrowest_edge_is_four_fifths_of_a_pixel(size):
    e = measure(halves(size, 60, 180), "edges").edges
    assert (e.p10, e.p90) == (e.p50, e.p50)
    assert e.p50 * size[0] == pytest.approx(0.8, rel=0.01)
    assert e.share == pytest.approx(1.0 / 57.0)  # one column of cells, of 32 x 57


@pytest.mark.parametrize("size", TWO_SIZES)
@pytest.mark.parametrize("degrees", [0, 20, 45, 70, 90])
def test_the_width_of_a_blurred_edge_at_any_slant(size, degrees):
    """Of a step blurred by a gaussian, in heights: the same at both sizes."""
    x, y = grid(size)
    turn = math.radians(degrees)
    from_edge = (x - 0.89) * math.cos(turn) + (y - 0.5) * math.sin(turn)
    e = measure(grey(30.0 + 40.0 * normal(from_edge / 0.008)), "edges").edges
    assert [e.p10, e.p50, e.p90] == pytest.approx([BLURRED * 0.008] * 3, rel=0.04)


@pytest.mark.parametrize("size", TWO_SIZES)
def test_what_is_no_clear_edge(size):
    x, _ = grid(size)
    noise = np.random.default_rng(2).standard_normal(size)
    for picture in (
        10.0 + 80.0 * x / x.max(),  # a ramp across the frame
        30.0 + 40.0 * np.clip((x - 0.8) / 0.1, 0.0, 1.0),  # one over a tenth of the height
        50.0 + 1.2 * noise,
        np.where(x < 0.9, 50.0, 59.0),  # too faint
    ):
        e = measure(grey(picture), "edges").edges
        assert e.share == 0.0
        assert math.isnan(e.p10) and math.isnan(e.p50) and math.isnan(e.p90)


@pytest.mark.parametrize("size", TWO_SIZES)
def test_edges_that_overlap_other_things(size):
    x, _ = grid(size)
    noise = np.random.default_rng(3).standard_normal(size)
    pixel = 1.0 / size[0]

    def step(at, sigma):
        return normal((x - at) / sigma)

    def widths(picture):
        e = measure(grey(picture), "edges").edges
        return np.array([e.p10, e.p50, e.p90]) * size[0]

    # Two steps a hundredth of the height apart are two sharp edges and not a soft one, whether
    # they rise like stairs or make a line.
    near = round(0.9 * size[0]) * pixel
    far = near + round(0.03 * size[0]) * pixel
    assert widths(20.0 + 30.0 * (x > near) + 30.0 * (x > far)) == pytest.approx([0.8] * 3, rel=0.01)
    assert widths(20.0 + 50.0 * ((x > near) & (x < far))) == pytest.approx([0.8] * 3, rel=0.01)
    # A sharp edge on a ramp keeps its width, and so does a soft one, nearly.
    ramp = 20.0 * x / x.max()
    assert widths(20.0 + ramp + 40.0 * (x > near)) == pytest.approx([0.8] * 3, rel=0.03)
    soft = BLURRED * 0.008 * size[0]
    assert widths(20.0 + ramp + 40.0 * step(0.9, 0.008)) == pytest.approx([soft] * 3, rel=0.05)
    # A little noise spreads what is measured about it.
    noisy = widths(30.0 + 40.0 * step(0.9, 0.008) + 0.5 * noise)
    assert noisy[1] == pytest.approx(soft, rel=0.1)
    # A sharp and a soft edge of one length: the distribution has both.
    both = widths(20.0 + 30.0 * (x > near - 0.4) + 40.0 * step(0.9, 0.008))
    assert (both[0], both[2]) == pytest.approx((0.8, soft), rel=0.04)


# ── Two pictures ────────────────────────────────────────────────────────


@pytest.mark.parametrize("size", TWO_SIZES)
def test_the_difference_between_two_pictures(size):
    """White and black are 1 apart in Oklab."""
    black = np.zeros((*size, 3), np.uint8)
    other = black.copy()
    other[: size[0] // 10] = 255
    d = measure(black, against=other).against
    assert d.rms == pytest.approx(math.sqrt(0.1), abs=1e-6)
    assert (d.p95, d.p99) == (1.0, 1.0)
    assert d.noise == pytest.approx(math.sqrt(0.05), abs=1e-6)
    assert measure(other, against=other).against.p99 == 0.0
    other[:] = 0
    other[: size[0] // 30] = 255  # under 5 % of it
    d = measure(black, against=other).against
    assert (d.p95, d.p99) == (0.0, 1.0)


@pytest.mark.parametrize("size", TWO_SIZES)
def test_the_noise_of_two_noisy_pictures(size):
    """Greys are apart in Oklab by the difference of their cube roots."""
    rng = np.random.default_rng(4)
    noisy = [0.6 + 0.01 * rng.standard_normal(size) for _ in range(2)]
    a, b = (np.repeat((n**3)[..., None], 3, axis=-1) for n in noisy)
    a, b = (np.where(v <= 0.0031308, 12.92 * v, 1.055 * v ** (1 / 2.4) - 0.055) for v in (a, b))
    assert measure(a, against=b).against.noise == pytest.approx(0.01, rel=0.02)


# ── Regions ─────────────────────────────────────────────────────────────


@pytest.mark.parametrize("size", TWO_SIZES)
def test_a_region_is_measured_without_what_is_outside_it(size):
    x, y = grid(size)
    disc = np.hypot(x - 0.8, y - 0.5) < 0.3
    image = np.where(disc[..., None], [200, 40, 40], [120, 180, 250]).astype(np.uint8)
    m = measure(image, "separation", *GROUPS, region=disc)
    alone = measure(np.full((16, 16, 3), [200, 40, 40], np.uint8), "tone", "color")
    assert m.tone.mean == alone.tone.mean and m.tone.deviation == pytest.approx(0.0, abs=1e-6)
    assert m.color.chroma == alone.color.chroma
    assert sum(m.tone.histogram) == disc.sum()
    around = measure(image, "detail").detail  # and its outline is no detail of it
    assert max(m.detail.lightness) < 0.1 and max(around.lightness) > 5.0
    assert max(m.detail.color) < 0.003 and max(around.color) > 0.05
    assert m.edges.share == 0.0
    apart = np.linalg.norm(
        ref.oklab(np.array([200, 40, 40]) / 255) - ref.oklab(np.array([120, 180, 250]) / 255)
    )
    s = m.separation
    assert [s.p10, s.p50, s.p90] == pytest.approx([apart] * 3, abs=2e-4)


def test_separation_finds_where_a_body_is_lost():
    """Half of the ground has the body's colour: so has half of the outline nothing to show."""
    x, y = grid((270, 480))
    disc = np.hypot(x - 0.89, y - 0.5) < 0.3
    image = grey(np.where(disc | (x < 0.89), 60.0, 30.0))
    s = measure(image, "separation", region=disc).separation
    assert s.p10 == 0.0
    assert s.p90 == pytest.approx(abs(ref.oklab(grey(60.0)) - ref.oklab(grey(30.0)))[0], abs=2e-4)


def test_a_session_knows_what_its_shapes_cover():
    """By id or by material, in a group or not, filled or not; as the pixels whose middle is inside."""
    square = [(0.0, 0.0), (0.4, 0.0), (0.4, 0.4), (0.0, 0.4)]
    shot = make_shot(
        [
            Circle(id="ball", center=[-0.4, 0.3], radius=0.35, material_id="dull"),
            Path(id="line", vertices=[(-1.0, -0.9), (1.0, -0.9)], material_id="line"),
        ],
        [],
        {"dull": diffuse(0.5), "line": diffuse(0.5)},
        groups=[
            Group(
                id="held",
                transform=Transform2D(translate=[0.2, -0.6]),
                shapes=[Path(id="box", vertices=square, closed=True, material_id="dull")],
            )
        ],
        size=(200, 160),
    )  # fmt: skip
    shot.camera = Camera2D(bounds=[-1.25, -1.0, 1.25, 1.0])
    x = -1.25 + (np.arange(200) + 0.5) / 80.0
    y = 1.0 - (np.arange(160)[:, None] + 0.5) / 80.0
    ball = np.hypot(x + 0.4, y - 0.3) < 0.35
    box = (x > 0.2) & (x < 0.6) & (y > -0.6) & (y < -0.2)
    session = _lpt2d.RenderSession(64, 64)
    try:
        cpp = shot.to_cpp()
        assert (
            session.region(cpp, shape="ball") != ball
        ).sum() <= 4  # the circle is drawn as 512 sides
        assert np.array_equal(session.region(cpp, shape="box"), box)
        both = session.region(cpp, material="dull")
        assert np.array_equal(
            both, session.region(cpp, shape="ball") | session.region(cpp, shape="box")
        )
        for name, message in (("nobody", "no shape has the id 'nobody'"), ("line", "is open")):
            with pytest.raises(ValueError, match=message):
                session.region(cpp, shape=name)
        with pytest.raises(ValueError, match="name a shape or a material"):
            session.region(cpp)
    finally:
        session.close()


# ── Maps ────────────────────────────────────────────────────────────────


def test_maps_show_where():
    size = (180, 320)
    x, _ = grid(size)
    image = halves(size, 60, 180)
    maps = measure(image, maps=("detail", "edges")).maps
    assert set(maps) == {"detail", "edges"}
    row, column = np.nonzero(maps["edges"])
    assert set(column) == {159} and len(row) == 180
    assert maps["edges"][0, 159] * 180 == pytest.approx(0.8)
    d = measure(image, "detail", maps=("detail",))
    for band, shown in zip(d.maps["detail"], d.detail.lightness, strict=True):
        assert math.sqrt(np.mean(band**2)) == pytest.approx(shown, rel=1e-3)
        assert band[:, 0 : band.shape[1] // 2].min() < 0.0 < band[:, band.shape[1] // 2 :].max()
    # Neither dark, light nor coloured.
    image[:60, :160], image[60:120, :160], image[120:, :160] = (
        [10] * 3,
        [120, 118, 110],
        [160, 60, 60],
    )
    greys = measure(image, maps=("greys",)).maps["greys"]
    expected = np.zeros(size, bool)
    expected[60:120, :160] = expected[:, 160:] = True
    assert ref.lightness(np.full(3, 180 / 255)) < 75.0
    assert np.array_equal(greys, expected)


# ── A render ────────────────────────────────────────────────────────────


@pytest.fixture(scope="module")
def rendered():
    """A frame of a built-in scene, what its session measures of it, and a region of it."""
    shot = scene_shot("prism", rays=1_000_000, size=(240, 135))
    session = _lpt2d.RenderSession(240, 135)
    try:
        image = pixels(session.render_shot(shot))
        region = session.region(
            shot, shape=next(s.id for s in shot.scene.shapes if isinstance(s, Path))
        )
        other = image[::-1]
        whole = session.measure(*GROUPS, against=other)
        part = session.measure(*GROUPS, "separation", region=region)
    finally:
        session.close()
    return image, other, region, whole, part


def assert_measures(found, expected: dict, loose: dict | None = None):
    for name, value in expected.items():
        if name == "histogram":
            assert found.histogram == list(value)
        else:
            near = {"rel": 0.0, "abs": 2e-4, **(loose or {})}
            tolerance = 1e-3 if name == "hues" else near["abs"]
            assert getattr(found, name) == pytest.approx(value, near["rel"], tolerance), name


@pytest.mark.parametrize("part", [False, True], ids=["whole", "region"])
def test_measures_of_a_render_are_those_of_numpy(rendered, part):
    picture, other, region, whole, of_part = rendered
    image, inside, found = picture / 255.0, region if part else None, of_part if part else whole
    assert 0.02 < region.mean() < 0.5
    assert_measures(found.tone, ref.tone(image, inside), {"abs": 1e-9})
    assert found.tone.deviation > 3.0
    assert_measures(found.color, ref.color(image, inside), {"rel": 1e-3, "abs": 3e-4})
    assert found.color.chroma > 0.005
    assert_measures(found.detail, ref.detail(image, inside), {"rel": 0.02, "abs": 0.02})
    edges = ref.edges(image, inside)
    assert edges["share"] > 0.05
    assert_measures(found.edges, edges, {"rel": 0.03})
    if part:
        assert_measures(found.separation, ref.separation(image, region))
        assert found.separation.p50 > 0.01
    else:
        assert_measures(found.against, ref.against(image, other / 255.0))


def test_a_session_measures_the_picture_it_shows(rendered):
    """The same as measuring its pixels, before and after another look, and no other thing of it changes."""
    shot = scene_shot("three_spheres", rays=100_000, size=(240, 135))
    session = _lpt2d.RenderSession(240, 135)

    def of(m):
        return (m.tone.histogram, m.color.hues, m.detail.lightness, m.edges.p50, m.edges.share)

    try:
        with pytest.raises(RuntimeError, match="no frame"):
            session.measure("tone")
        first = session.render_shot(shot)
        a = of(session.measure(*GROUPS))
        assert a == of(measure(first, *GROUPS)) == of(measure(pixels(first), *GROUPS))
        light = np.array(session.read_light())
        darker = session.postprocess(shot.look.with_overrides(exposure=shot.look.exposure - 2.0))
        b = of(session.measure(*GROUPS))
        assert b == of(measure(darker, *GROUPS)) != a
        assert np.array_equal(session.read_light(), light)
        assert session.render_shot(shot).pixels == first.pixels
    finally:
        session.close()


def test_floats_are_measured_as_codes_are(rendered):
    image = rendered[0]
    a = measure(image, *GROUPS, "separation", region=rendered[2])
    b = measure(image / 255.0, *GROUPS, "separation", region=rendered[2])
    assert b.tone.mean == pytest.approx(a.tone.mean, abs=1e-3)
    assert b.tone.clipped == a.tone.clipped
    assert b.color.chroma == pytest.approx(a.color.chroma, abs=1e-4)
    assert b.detail.lightness == pytest.approx(a.detail.lightness, abs=1e-3)
    assert b.separation.p50 == pytest.approx(a.separation.p50, abs=2e-4)


# ── What is asked ───────────────────────────────────────────────────────


def test_what_is_not_asked_for_is_not_there():
    m = measure(np.zeros((16, 16, 3), np.uint8), "tone")
    assert m.tone.dark == 1.0 and m.maps == {}
    for name in ("color", "detail", "edges", "separation", "against"):
        with pytest.raises(AttributeError, match=f"'{name}' was not asked for"):
            getattr(m, name)


@pytest.mark.parametrize(
    ("what", "options", "message"),
    [
        ((), {}, "nothing is asked for"),
        (("beauty",), {}, "no measure is called 'beauty'"),
        ((), {"maps": ("tone",)}, "no map is called 'tone'"),
        (("separation",), {}, "none is given"),
        (("separation",), {"region": np.ones((8, 16), bool)}, "no outline"),
        (("tone",), {"region": np.zeros((8, 16), bool)}, "the region is empty"),
        (("tone",), {"region": np.ones((16, 8), bool)}, "array of bool"),
        (("tone",), {"region": np.ones((8, 16), np.uint8)}, "array of bool"),
        ((), {"against": np.zeros((16, 8, 3), np.uint8)}, "not of one size"),
    ],
    ids=lambda v: v if isinstance(v, str) else "",
)
def test_a_request_without_an_answer_is_refused(what, options, message):
    with pytest.raises(ValueError, match=message):
        measure(np.zeros((8, 16, 3), np.uint8), *what, **options)


@pytest.mark.parametrize(
    "image",
    [np.zeros((8, 16)), np.zeros((8, 16, 4), np.uint8), np.zeros((8, 16, 3), int), np.full((8, 16, 3), np.nan)],
    ids=["flat", "alpha", "integers", "not finite"],
)  # fmt: skip
def test_what_is_no_picture_is_refused(image):
    with pytest.raises(ValueError, match="measure: "):
        measure(image, "tone")


# ── Films ───────────────────────────────────────────────────────────────


def flat(level: float, size=(36, 64)) -> np.ndarray:
    return grey(np.full(size, float(level)))


def test_flicker_is_the_second_difference_and_a_fade_has_none():
    still = measure_film(flat(50) for _ in range(4))
    assert still.lightness == pytest.approx([50.0] * 4, abs=0.006)
    assert not still.flicker.any() and not still.change.any()
    beating = measure_film([flat(51), flat(49), flat(51), flat(49)])
    assert beating.flicker == pytest.approx([4.0, -4.0], abs=0.02)
    fade = measure_film(flat(level) for level in (40, 42, 44, 46))
    assert fade.flicker == pytest.approx([0.0, 0.0], abs=0.02)
    apart = np.diff([ref.oklab(flat(level))[0, 0, 0] for level in (40, 42, 44, 46)])
    assert fade.change == pytest.approx(apart, abs=2e-4)


def test_change_sees_what_moves_and_the_mean_does_not():
    x = np.arange(100)
    frames = [np.repeat(((x + i) % 10 < 1)[None, :, None], 3, axis=2) * 1.0 for i in range(3)]
    film = measure_film(np.repeat(f, 20, axis=0) for f in frames)
    assert film.lightness == pytest.approx([10.0] * 3)
    assert film.change == pytest.approx([1.0, 1.0])  # a fifth of the pixels go from black to white


def test_a_film_is_read_from_a_file(tmp_path):
    """Lossless, so the file's frames are the ones written, each once and in order."""
    levels = [40, 90, 130, 60, 200]
    frames = [np.full((30, 50, 3), level, np.uint8) for level in levels]
    for f in frames:
        f[:, :7] = [200, 30, 90]
    path = tmp_path / "film.mkv"
    command = "ffmpeg -v error -f rawvideo -pix_fmt rgb24 -s 50x30 -r 25 -i - -c:v ffv1 -pix_fmt gbrp".split()
    subprocess.run([*command, str(path)], input=b"".join(f.tobytes() for f in frames), check=True)
    read, given = measure_film(path), measure_film(frames)
    assert np.array_equal(read.lightness, given.lightness) and len(read.lightness) == 5
    assert np.array_equal(read.change, given.change)
    with pytest.raises((RuntimeError, ValueError)):
        measure_film(tmp_path / "none.mp4")
    with pytest.raises(ValueError, match="no frame"):
        measure_film([])


def test_a_lamp_is_brighter_than_its_ground():
    """Of a picture of a lamp in the dark: detail, edges and tone are of the frame, the right way up."""
    shot = make_shot(
        [], [PointLight(id="lamp", position=[0.5, 0.25])], size=(64, 64), exposure=-5.0
    )
    session = _lpt2d.RenderSession(64, 64)
    try:
        session.render_shot(shot.to_cpp())
        quarter = np.zeros((64, 64), bool)
        quarter[:32, 32:] = True
        inside, outside = (session.measure("tone", region=r).tone.mean for r in (quarter, ~quarter))
        finest = session.measure(maps=("detail",)).maps["detail"][-1]
    finally:
        session.close()
    assert inside > 2.0 * outside
    row, column = np.unravel_index(finest.argmax(), finest.shape)
    assert (row, column) == pytest.approx((24, 48), abs=1)
