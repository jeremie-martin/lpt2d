"""The measures of a picture (docs/FRAME_ANALYSIS.md): on pictures whose answer is worked out by
hand, at two resolutions, and against the same formulas in NumPy (_measures.py) on a render."""

from __future__ import annotations

import math
import subprocess
from concurrent.futures import ThreadPoolExecutor

import _measures as ref
import numpy as np
import pytest
from _render import make_shot, pixels, scene_shot

import _lpt2d
from anim import (
    Camera2D,
    Circle,
    NeonLight,
    Path,
    PointLight,
    ProjectorLight,
    Segment,
    Sky,
    Transform2D,
    absorber,
    diffuse,
    emissive,
    measure,
    measure_film,
    sources,
)
from anim.types import Group

TWO_SIZES = [(180, 320), (270, 480)]
GROUPS = ("tone", "color", "detail", "edges", "hold")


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
    # Within a millionth of what separates two hundredths, and just darker than 5.
    image[-1, :2] = [[15, 54, 177], [0, 14, 51]]
    t, expected = measure(image, "tone").tone, ref.tone(image / 255.0)
    assert t.histogram == expected["histogram"].tolist()
    for name in ("p1", "p5", "p50", "p95", "p99"):
        assert getattr(t, name) == pytest.approx(expected[name], abs=1e-9)
    for name in ("mean", "deviation", "clipped", "dark"):
        assert getattr(t, name) == pytest.approx(expected[name], abs=1e-9)


def test_tone_of_every_color_there_is():
    """All 16.8 million of 8 bits, each once. One of them counted in another hundredth moves the mean."""
    code = np.arange(256, dtype=np.uint8)
    image = np.stack(np.meshgrid(code, code, code, indexing="ij"), axis=-1).reshape(4096, 4096, 3)
    t, dark = measure(image, "tone").tone, 0
    counts, units = np.zeros(10001, int), np.zeros(100, int)
    for red in image.reshape(256, -1, 3):  # in parts, in double precision
        exact = ref.lightness(red / 255.0)
        counts += np.bincount(np.rint(100.0 * exact).astype(int), minlength=10001)
        units += np.bincount(np.minimum(exact.astype(int), 99), minlength=100)
        dark += (exact < 5.0).sum()
    assert t.histogram == units.tolist()
    assert t.dark == dark / 2**24
    assert t.mean == pytest.approx(counts @ np.arange(10001) / 100.0 / 2**24, abs=1e-10)
    for red, level, is_dark in (([15, 54, 177], 29.2, 0.0), ([0, 14, 51], 5.0, 1.0)):
        one = measure(np.array([[red]], np.uint8), "tone").tone
        assert (one.p50, one.dark) == (level, is_dark)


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


@pytest.mark.parametrize("tint", [0.0, 1.5e-4, 5e-3])
def test_the_hue_of_nearly_nothing(tint):
    """What has less chroma than a pixel is counted by has no hue, in the reference as on the GPU."""
    image = np.full((16, 16, 3), 0.5, np.float32)
    image[..., 0] += tint
    c, expected = measure(image, "color").color, ref.color(image.astype(np.float64))
    assert c.hues == pytest.approx(expected["hues"], abs=1e-6)
    assert sum(c.hues) == (1.0 if tint > 1e-3 else 0.0)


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
            10.0 / math.sqrt(2.0) * ref.answer(i - band), rel=0.02, abs=0.02
        )
    assert max(d.color) < 2e-3


@pytest.mark.parametrize("height", [512, 513, 431])
@pytest.mark.parametrize("phase", [0.0, 0.8, math.pi / 2])
@pytest.mark.parametrize("waves", [30, 32, 45, 64])
def test_detail_does_not_depend_on_where_a_wave_falls(height, phase, waves):
    """Its crests may fall on the texels of a reduced grid or between them."""
    y = (np.arange(height) + 0.5) / height
    wave = grey(50.0 + 10.0 * np.cos(2.0 * np.pi * waves * y + phase))[:, None].repeat(32, axis=1)
    found, expected = measure(wave, "detail").detail.lightness, ref.detail(wave)["lightness"]
    assert found == pytest.approx(expected, rel=0.01, abs=0.02)
    if waves == 32 and phase == 0.0:  # mirrored at the borders, it is a wave without an end
        assert found[4] == pytest.approx(10.0 / math.sqrt(2.0) * ref.answer(-1), rel=0.015)


@pytest.mark.parametrize("phase", [0.0, math.pi / 2])
def test_the_widest_band_sees_the_picture_mirrored_at_its_border(phase):
    """One wave to the height is itself when a crest is at the border, and another when it is not."""
    y = (np.arange(256) + 0.5) / 256
    wave = grey(50.0 + 10.0 * np.cos(2.0 * np.pi * y + phase))[:, None].repeat(32, axis=1)
    found = measure(wave, "detail").detail.lightness[0]
    assert found == pytest.approx(ref.detail(wave)["lightness"][0], rel=0.01)
    alone = 10.0 / math.sqrt(2.0)
    assert (found == pytest.approx(alone, rel=0.01)) if phase == 0.0 else (found < 0.7 * alone)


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


def test_the_widths_of_a_very_tall_picture_are_those_of_its_edges():
    image = np.zeros((16384, 2, 3), np.uint8)
    image[:, 1] = 255
    e = measure(image, "edges").edges
    assert (e.p10 * 16384, e.p90 * 16384) == pytest.approx((0.8, 0.8), rel=0.006)  # of a bin


def test_an_edge_is_as_clear_with_a_region_that_holds_all_of_it():
    """A rise of 10.0004 L*, between two neighbours of the threshold in the image's 16 bits."""
    image = np.full((64, 16, 3), 0.36954594, np.float32)
    image[:, 8:] = 0.46634042
    everything = np.ones((64, 16), bool)
    whole, same = measure(image, "edges").edges, measure(image, "edges", region=everything).edges
    assert whole.share == same.share


@pytest.mark.parametrize("size", TWO_SIZES)
@pytest.mark.parametrize("degrees", [0, 20, 45, 70, 90])
def test_the_width_of_a_blurred_edge_at_any_slant(size, degrees):
    """Of a step blurred by a gaussian, in heights: the same at both sizes."""
    x, y = grid(size)
    turn = math.radians(degrees)
    from_edge = (x - 0.89) * math.cos(turn) + (y - 0.5) * math.sin(turn)
    e = measure(grey(30.0 + 40.0 * normal(from_edge / 0.008)), "edges").edges
    assert [e.p10, e.p50, e.p90] == pytest.approx([BLURRED * 0.008] * 3, rel=0.05)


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


@pytest.mark.parametrize("height", [180, 270, 360])
@pytest.mark.parametrize("off", [0.0, 0.3, 0.5, 0.8])
def test_a_ramp_too_wide_for_an_edge_is_not_two(height, off):
    """Where a ramp of 0.04 of the height starts and ends, it is no edge of its own."""
    for pixels_wide in (0.04 * height, 0.08 * height):
        x = (np.arange(100) - 50 + off) / pixels_wide
        ramp = grey(100.0 * np.clip(0.5 + x, 0.0, 1.0))[None].repeat(height, axis=0)
        assert measure(ramp, "edges").edges.share == 0.0
    x = (np.arange(100) - 50 + off) / (0.02 * height)  # and this one is one
    ramp = grey(100.0 * np.clip(0.5 + x, 0.0, 1.0))[None].repeat(height, axis=0)
    e = measure(ramp, "edges").edges
    assert [e.p10, e.p90] == pytest.approx([0.8 * 0.02] * 2, rel=0.08)


def test_an_edge_in_the_last_column():
    image = np.full((64, 64, 3), 60, np.uint8)
    image[:, -1] = 180
    e = measure(image, "edges").edges
    assert e.p50 * 64 == pytest.approx(0.8, rel=0.01)


def test_the_length_of_edges_does_not_overflow():
    """2^24 crossings of one width, each counted as 256."""
    stripes = np.zeros((2048, 8193, 3), np.uint8)
    stripes[:, ::2] = 255
    e = measure(stripes, "edges").edges
    assert e.share == 1.0
    assert [2048 * w for w in (e.p10, e.p50, e.p90)] == pytest.approx([0.8] * 3, rel=0.01)


def test_cells_of_a_narrow_picture():
    """5 columns at 32 cells to 64 rows are 2.5 cells, which is 3."""
    image = np.full((64, 5, 3), 255, np.uint8)
    image[:, :2] = 0
    assert measure(image, "edges").edges.share == ref.edges(image / 255.0)["share"] == 1.0 / 3.0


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


# ── Hold ────────────────────────────────────────────────────────────────


def test_a_slope_is_adrift_where_it_is_lit():
    # A grey of Oklab lightness L has linear intensity L^3.
    level = np.linspace(0.2, 0.9, 281)
    image = grey(np.broadcast_to(116 * level - 16, (180, len(level))))
    m = measure(image, maps=("hold",))
    lit = np.clip((level - 0.25) / 0.1, 0, 1)
    assert m.hold.crisp == 0
    assert m.hold.adrift == pytest.approx(lit.mean(), abs=1e-6)
    np.testing.assert_allclose(m.maps["hold"], np.broadcast_to(lit, image.shape[:2]), atol=4e-6)
    black = measure(np.zeros((31, 1, 3), np.uint8), maps=("hold",))
    assert black.hold.adrift == black.hold.crisp == 0
    assert not black.maps["hold"].any()


@pytest.mark.parametrize("size", TWO_SIZES)
def test_a_step_frees_a_band_all_the_way_to_the_border(size):
    # Even a third of this step clears 0.12: the two means differ enough in six columns.
    # The nearest of them is then 1, 2, ... 18 away. Each side loses 17/2 columns in all.
    image = halves(size, 80, 220)
    m = measure(image, maps=("hold",))
    distance = np.maximum(0, abs(np.arange(320) - 159.5) - 2.5)
    expected = np.minimum(distance / 18, 1.0)
    np.testing.assert_allclose(m.maps["hold"], np.broadcast_to(expected, (180, 320)), atol=1e-6)
    assert m.hold.crisp == pytest.approx(6 / 320)
    assert m.hold.adrift == pytest.approx(1 - (6 + 17) / 320)


def test_hold_at_two_resolutions():
    # A slant cuts pixels differently at the two sizes. Within one column of the grid.
    def slant(size):
        x, y = grid(size)
        return measure(grey(np.where(x + y < 1.3, 38, 88)), "hold").hold

    a, b = map(slant, TWO_SIZES)
    assert 0 < a.crisp < 0.1
    assert a.crisp == pytest.approx(b.crisp, abs=1 / 320)
    assert a.adrift == pytest.approx(b.adrift, abs=1 / 320)


def test_a_region_counts_the_edges_it_can_see_outside():
    # Two pixels in one cell, one in another. Neither cell is itself at the edge.
    image = halves((360, 640), 80, 220)
    region = np.zeros(image.shape[:2], bool)
    region[0, 312:314] = region[-1, -1] = True
    m = measure(image, region=region, maps=("hold",))
    assert m.hold.crisp == 0
    assert m.hold.adrift == pytest.approx((2 / 18 + 1) / 3)
    assert np.isfinite(m.maps["hold"]).sum() == 2
    assert m.maps["hold"][0, 156] == pytest.approx(1 / 18)


def test_hold_on_noise_agrees_with_numpy():
    rng = np.random.default_rng(1)
    image = rng.integers(0, 256, (271, 203, 3), np.uint8)
    region = rng.random(image.shape[:2]) < 0.1
    m = measure(image, region=region, maps=("hold", "steps", "against"), against=image[::-1])
    expected, adrift = ref.hold(image / 255, region)
    assert 0.01 < expected["crisp"] < 0.5
    assert_measures(m.hold, expected, {"abs": 1e-6})
    maps = m.maps
    np.testing.assert_allclose(maps["hold"], adrift, atol=4e-6)
    steps = ref.steps(ref.hold_grid(image / 255))
    np.testing.assert_allclose(maps["steps"], np.where(np.isnan(adrift), np.nan, steps), atol=2e-6)
    lab = ref.oklab(image / 255)
    diff = np.linalg.norm(lab - lab[::-1], axis=-1)
    np.testing.assert_allclose(maps["against"], np.where(region, diff, np.nan), atol=2e-6)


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


def test_a_difference_finer_than_its_levels_is_measured():
    image, other = np.full((32, 32, 3), 0.5, np.float32), np.full((32, 32, 3), 0.50002, np.float32)
    other[:, :5] = 0.6
    region = np.zeros((32, 32), bool)
    region[:, 5:20] = True
    for part in (None, region):
        m = measure(image, against=other, region=part, maps=("against",))
        away = m.maps["against"] if part is None else m.maps["against"][region]
        assert m.against.rms == pytest.approx(np.sqrt(np.mean(np.float64(away) ** 2)), rel=1e-5)
        expected = ref.against(image.astype(np.float64), other.astype(np.float64), part)
        assert m.against.rms == pytest.approx(expected["rms"], rel=0.05)
        assert m.against.p99 == pytest.approx(expected["p99"], abs=6e-5)
        assert m.against.rms > 1e-5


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


def test_detail_of_a_few_pixels_that_are_alike_is_none():
    image = np.full((64, 64, 3), 120, np.uint8)
    one, few = np.zeros((2, 64, 64), bool)
    one[32, 32] = True
    few[np.random.default_rng(6).random((64, 64)) < 0.02] = True
    for region in (one, few):
        d = measure(image, "detail", region=region).detail
        # What is left is rounding: beside a lone pixel the finest blur, whose weights are not all
        # positive, divides by next to nothing. It is one share of the range of each: 100 for L*,
        # and 1 for a and for b, which are two.
        assert max(d.lightness) < 0.02 and max(d.color) < 0.0002 * np.sqrt(2.0)
    # And one pixel is alone whatever is around it.
    noise = np.random.default_rng(7).integers(0, 256, (64, 64, 3), np.uint8)
    assert max(measure(noise, "detail", region=one).detail.lightness) < 0.02


@pytest.mark.parametrize("size", [64, 128, 512])
def test_one_color_has_no_detail_across_band_sizes(size):
    # The finest band has nearly cancelling filter tails. A single pixel
    # still has to contribute to the widest band, where its share is tiny.
    image = np.full((size, size, 3), [93, 150, 210], np.uint8)
    region = np.zeros((size, size), bool)
    region[size // 2, size // 2] = True
    detail = measure(image, "detail", region=region).detail
    assert np.all(np.asarray(detail.lightness) < 0.002)
    assert np.all(np.asarray(detail.color) < 0.00002)


def test_detail_of_scattered_pixels_is_that_of_numpy():
    rng = np.random.default_rng(8)
    image = rng.integers(0, 256, (180, 200, 3), np.uint8)
    region = rng.random((180, 200)) < 0.02
    found, expected = (
        measure(image, "detail", region=region).detail,
        ref.detail(image / 255.0, region),
    )
    assert found.lightness[:-1] == pytest.approx(expected["lightness"][:-1], rel=0.01)
    assert found.color[:-1] == pytest.approx(expected["color"][:-1], rel=0.01)


def test_an_edge_does_not_reach_across_a_gap_in_the_region():
    """Rows 63 and 65: the edge along row 63 is as wide as without the other."""
    image = np.full((128, 64, 3), 255, np.uint8)
    image[63, :32] = 0
    region = np.zeros((128, 64), bool)
    region[63] = True
    alone = measure(image, "edges", region=region).edges.p50
    region[65] = True
    assert measure(image, "edges", region=region).edges.p50 == alone
    assert alone * 128 == pytest.approx(0.8, rel=0.01)


def test_what_has_no_answer_in_a_region_is_not_a_number():
    image = np.random.default_rng(9).integers(0, 256, (32, 48, 3), np.uint8)
    everything, nothing = np.ones((32, 48), bool), np.zeros((32, 48), bool)
    s = measure(image, "separation", region=everything).separation  # it has no outline
    assert np.isnan([s.p10, s.p50, s.p90]).all()
    m = measure(
        image,
        *GROUPS,
        "separation",
        region=nothing,
        against=image[::-1],
        maps=("detail", "edges", "greys", "hold", "steps", "against"),
    )
    t, c, e, s, a = m.tone, m.color, m.edges, m.separation, m.against
    assert np.isnan([t.mean, t.deviation, t.p1, t.p50, t.p99, t.clipped, t.dark]).all()
    assert np.isnan([c.chroma, c.chroma_p95, c.colorfulness, *c.hues]).all()
    assert np.isnan([*m.detail.lightness, *m.detail.color, e.p10, e.p50, e.p90, e.share]).all()
    assert np.isnan([s.p10, s.p50, s.p90, a.rms, a.p95, a.p99, a.noise]).all()
    assert np.isnan([m.hold.adrift, m.hold.crisp]).all()
    assert all(np.isnan(m.maps[name]).all() for name in ("hold", "steps", "against"))
    assert sum(t.histogram) == 0 and not m.maps["greys"].any()
    assert np.isnan(m.maps["edges"]).all() and all(np.isnan(b).all() for b in m.maps["detail"])
    # The reference has no answer there either, and none for a picture without an edge.
    image = image / 255.0
    for of in (ref.tone, ref.color, ref.edges, ref.separation):
        found = of(image, nothing)
        assert all(np.isnan(v).all() for name, v in found.items() if name != "histogram")
    assert np.isnan(list(ref.against(image, image[::-1], nothing).values())).all()
    assert np.isnan(list(ref.separation(image, everything).values())).all()
    plain = ref.edges(np.full((32, 32, 3), 0.5))
    assert plain.pop("share") == 0.0 and np.isnan(list(plain.values())).all()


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


def test_maps_of_a_region_show_nothing_outside_it():
    """And nothing of what was measured before."""
    image = np.full((17, 23, 3), 120, np.uint8)
    assert measure(image, maps=("greys",)).maps["greys"].all()
    region = np.eye(17, 23, dtype=bool)
    maps = measure(image, maps=("greys", "edges", "detail"), region=region).maps
    assert np.array_equal(maps["greys"], region)
    assert np.array_equal(np.isnan(maps["edges"]), ~region)
    assert np.array_equal(np.isnan(maps["detail"][-1]), ~region)  # the finest has a texel a pixel


def test_a_picture_too_small_for_a_band_has_an_empty_list():
    m = measure(np.zeros((3, 3, 3), np.uint8), "detail", maps=("detail",))
    assert m.maps == {"detail": []}
    assert m.detail.size == m.detail.lightness == m.detail.color == []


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
        whole = session.measure(*GROUPS, against=other, maps=("hold",))
        part = session.measure(*GROUPS, "separation", region=region, maps=("hold",))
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
    assert found.color.chroma > 0.004
    assert_measures(found.detail, ref.detail(image, inside), {"rel": 0.02, "abs": 0.02})
    hold, adrift = ref.hold(image, inside)
    assert_measures(found.hold, hold)
    np.testing.assert_allclose(found.maps["hold"], adrift, atol=4e-6)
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
        return (
            m.tone.histogram,
            m.color.hues,
            m.detail.lightness,
            m.edges.p50,
            m.edges.share,
            m.hold.adrift,
            m.hold.crisp,
        )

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


def test_a_frame_without_its_picture_has_the_same_light_and_measures():
    shot = scene_shot("prism", rays=200_000, size=(96, 54))
    session = _lpt2d.RenderSession(96, 54)
    try:
        session.render_shot(shot)
        light, seen = session.read_light(), session.measure("tone", maps=("steps",))
        other = scene_shot("prism", rays=200_000, size=(96, 54))
        other.look.exposure -= 2.0
        session.render_shot(other)  # what is shown before must not be what is measured
        session.trace_shot(shot)
        again = session.measure("tone", maps=("steps",))
        assert again.tone.histogram == seen.tone.histogram and again.tone.mean == seen.tone.mean
        assert np.array_equal(again.maps["steps"], seen.maps["steps"])
        session.trace_shot(shot)
        assert np.array_equal(session.read_light(), light)
        dark = session.postprocess(other.look)  # and it takes a look as any other
        assert session.measure("tone").tone.mean == measure(dark, "tone").tone.mean < seen.tone.mean
    finally:
        session.close()


def test_maps_are_views_that_outlive_their_measures():
    image = np.random.default_rng(3).integers(0, 256, (32, 48, 3), np.uint8)
    m = measure(image, maps=("steps", "detail"))
    steps, again = m.maps["steps"], m.maps["steps"]
    assert np.shares_memory(steps, again) and not steps.flags.writeable
    before = steps.copy()
    del m, again
    measure(image[::-1], maps=("steps", "detail"))
    assert np.array_equal(steps, before)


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
    for name in ("color", "detail", "edges", "hold", "separation", "against"):
        with pytest.raises(AttributeError, match=f"'{name}' was not asked for"):
            getattr(m, name)


@pytest.mark.parametrize(
    ("what", "options", "message"),
    [
        ((), {}, "nothing is asked for"),
        (("beauty",), {}, "no measure is called 'beauty'"),
        ((), {"maps": ("against",)}, "needs a second picture"),
        ((), {"maps": ("tone",)}, "no map is called 'tone'"),
        (("separation",), {}, "none is given"),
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


def test_a_picture_larger_than_the_gpu_takes_is_refused():
    """And the next is measured as if nothing had been asked."""
    for shape in ((1, 70_000, 3), (70_000, 1, 3)):
        with pytest.raises(ValueError, match="too large: this GPU takes"):
            measure(np.full(shape, 255, np.uint8), "tone")
    assert measure(np.full((1, 7000, 3), 255, np.uint8), "tone").tone.mean == 100.0


def test_any_thread_measures():
    image = np.random.default_rng(10).integers(0, 256, (90, 160, 3), np.uint8)
    here = measure(image, "tone").tone.histogram
    with ThreadPoolExecutor(4) as pool:
        there = list(pool.map(lambda _: measure(image, "tone").tone.histogram, range(40)))
    assert there == [here] * 40
    assert measure(image, "tone").tone.histogram == here


# ── Sources ─────────────────────────────────────────────────────────────


def test_one_lamp_gives_a_shadow_and_an_even_fill_takes_it_away():
    # Equal parallel beams from opposite sides. A bar just outside the frame
    # stops half the first beam. The other covers the whole frame evenly.
    key = ProjectorLight(
        id="key", position=[0, 1.5], direction=[0, -1], source_radius=1.1, spread=0
    )
    fill = ProjectorLight(position=[0, -1.5], direction=[0, 1], source_radius=1.1, spread=0)
    bar = Segment(material_id="bar", a=[-0.5, 1.25], b=[0.5, 1.25])
    off = PointLight(id="off", intensity=0)
    shot = make_shot(
        [bar],
        [key, off],
        {"bar": absorber()},
        groups=[Group(lights=[fill])],
        exposure=-1,
        bounces=1,
    )
    before = shot.scene.clone()
    report = sources(shot, width=180, rays=100_000, maps=True, pictures=True)
    assert shot.scene == before and shot.trace.rays == 300_000
    assert report.whole is not None and report.whole.total_rays == 100_000
    a, b, dark = (report.lamps[name] for name in ("key", "projector_light_0", "off"))
    assert a.light == pytest.approx(1 / 3, abs=0.001)
    assert b.light == pytest.approx(2 / 3, abs=0.001)
    assert a.seen == pytest.approx(0.5, abs=0.01)
    assert b.seen == 1
    assert a.takes == b.gives == 0
    for lamp, role in ((a, "gives"), (b, "takes")):
        # Two outlines, six columns each, give or take a pixel of antialiasing.
        mask = lamp.maps[role]
        assert mask.mean() == getattr(lamp, role)
        assert 10 / 180 <= mask.mean() <= 14 / 180
        assert mask[:, [45, 135]].all() and not mask[:, 60:120].any()
    assert dark.light == dark.seen == dark.gives == dark.takes == 0
    assert not any(mask.any() for mask in dark.maps.values())
    assert dark.without is not None and dark.without.pixels == report.whole.pixels


def test_sources_are_measured_after_the_look_but_light_is_before_it():
    # The lamp and the material may have the same name. Both discs shine by the same material.
    shot = make_shot(
        [Circle(center=[x, 0], radius=0.18, material_id="sun") for x in (-0.5, 0.5)],
        [PointLight(id="sun", position=[0, 0.4])],
        {"sun": emissive(0.5), "unused": emissive(1)},
        size=(160, 90),
        rays=50_000,
        exposure=-2,
        glow=0.2,
    )
    shot.scene.sky = Sky(0.5)
    shot.trace.seed_mode = "decorrelated"
    result = sources(shot, frame=7, width=160, pictures=True, maps=True)
    assert list(result.materials) == ["sun"]
    lamp, glow, sky = result.lamps["sun"], result.materials["sun"], result.sky
    assert min(lamp.light, glow.light, sky.light) > 0
    assert lamp.light + glow.light + sky.light == pytest.approx(1)
    assert result.whole is not None and glow.without is not None
    session = _lpt2d.RenderSession(160, 90)
    try:
        assert session.render_shot(shot.to_cpp(), 7).pixels == result.whole.pixels
        shot.scene.materials["sun"].emission = 0
        assert session.render_shot(shot.to_cpp(), 7).pixels == glow.without.pixels
    finally:
        session.close()
    full, without = [pixels(r) / 255 for r in (result.whole, glow.without)]
    seen = np.linalg.norm(ref.oklab(full) - ref.oklab(without), axis=-1) >= 0.03
    assert glow.seen == pytest.approx(seen.mean(), abs=1 / seen.size)
    assert np.count_nonzero(glow.maps["seen"] != seen) <= 1
    change = ref.steps(ref.hold_grid(full)) - ref.steps(ref.hold_grid(without))
    for name, mask in (("gives", change >= 0.02), ("takes", change <= -0.02)):
        assert getattr(glow, name) == pytest.approx(mask.mean(), abs=1 / mask.size)
        assert np.count_nonzero(glow.maps[name] != mask) <= 1


def test_a_neon_that_sends_out_no_rays_is_seen_by_its_tube():
    sign = NeonLight(id="sign", vertices=[(-0.5, 0), (0.5, 0)], intensity=0, glow=2.5)
    result = sources(make_shot(lights=[sign], size=(160, 90)), width=160, pictures=True)
    lamp = result.lamps["sign"]
    assert result.whole is not None and lamp.without is not None
    assert lamp.seen > 0.01 and not any(lamp.without.pixels)
    assert math.isnan(lamp.light)  # which is of the rays


def test_sources_in_the_dark():
    shot = make_shot(lights=[PointLight(id="off", intensity=0)], size=(160, 90))
    report = sources(shot)
    assert report.whole is None
    for source in (report.lamps["off"], report.sky):
        assert source.without is None and not source.maps
        assert math.isnan(source.light)
        assert source.seen == source.gives == source.takes == 0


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


def test_a_film_may_be_one_array_filled_again():
    def frames():
        image = np.zeros((16, 16, 3), np.uint8)
        for level in (0, 255, 255):
            image[:] = level
            yield image

    film = measure_film(frames())
    assert film.lightness == pytest.approx([0.0, 100.0, 100.0])
    assert film.change == pytest.approx([1.0, 0.0], abs=1e-6)


def test_a_region_of_a_film():
    """Half of it beats and half is still."""
    region = np.zeros((16, 16), bool)
    region[:, :8] = True
    frames = [grey(np.where(region, level, 50.0)) for level in (0.0, 100.0, 0.0)]
    still, beating = measure_film(frames, region=~region), measure_film(frames, region=region)
    assert not still.change.any() and not still.flicker.any()
    assert beating.flicker == pytest.approx([-200.0]) and beating.change == pytest.approx(
        [1.0, 1.0]
    )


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
