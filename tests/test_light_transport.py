"""What the tracer and the accumulators must get right, measured on the light itself.

Every check reads `RenderSession.read_light()`, the accumulated light before
the look is applied, so tone mapping and 8-bit rounding are not in the way.
Each one pins a property the renderer once got wrong: brightness that depended
on how a light's intensity was scaled, absorption drawn flat along a segment,
refraction that depended on how a shape was wound or which primitive it was
built from, light that started inside glass, white that was only white on
average, and an accumulator judged against a blurred image instead of the
exact one.
"""

from __future__ import annotations

import math

import numpy as np
import pytest
from _render import (
    exact_light,
    json_shot,
    light,
    load_json,
    make_shot,
    material,
    scene_json,
    scene_shot,
)

import _lpt2d
from anim import PointLight, plan_ears

W, H = 480, 270  # what scene_shot renders at unless told otherwise
BOUNDS = (-1.2, -0.675, 1.2, 0.675)


def beam(
    y: float = 0.0, radius: float = 0.1, nm: tuple[float, float] = (550.0, 550.0), intensity=1.0
) -> dict:
    """A collimated beam travelling in +x from the left edge."""
    return {
        "id": "beam", "type": "projector", "position": [-1.1, y], "direction": [1, 0], "source_radius": radius,
        "spread": 0.0, "source": "line", "softness": 0.0, "intensity": intensity,
        "spectrum": {"type": "range", "wavelength_min": nm[0], "wavelength_max": nm[1]},
    }  # fmt: skip


def point(x: float, y: float, intensity: float = 1.0) -> dict:
    return {"id": "point", "type": "point", "position": [x, y], "intensity": intensity,
            "spectrum": {"type": "range", "wavelength_min": 380.0, "wavelength_max": 780.0}}  # fmt: skip


def shot(
    materials: dict,
    shapes: list,
    lights: list,
    rays: int = 400_000,
    size=(W, H),
    depth: int = 12,
    **trace,
):
    return json_shot(
        materials, shapes, lights, bounds=BOUNDS, size=size, rays=rays, depth=depth, **trace
    )


def column(x: float, width: int = W) -> int:
    return int((x - BOUNDS[0]) / (BOUNDS[2] - BOUNDS[0]) * width)


def psnr(image: np.ndarray, reference: np.ndarray) -> float:
    """PSNR after a fixed display-like curve keyed to the reference's mean."""
    key = 1.0 / (4.0 * reference.mean())

    def shown(x):
        x = np.clip(x, 0.0, None) * key
        return np.sqrt(x / (1.0 + x))

    mse = float(np.mean((shown(image) - shown(reference)) ** 2))
    return 99.0 if mse == 0.0 else -10.0 * math.log10(mse)


def prism_shot(mutate=None, **options):
    return scene_shot("prism", mutate, **options)


def test_brightness_scales_with_light_intensity():
    """Ten times less light is the same image ten times dimmer: nothing is cut off at a threshold."""
    full = light(prism_shot())

    def dim(doc):
        doc["lights"][0]["intensity"] = 0.1

    dimmed = light(prism_shot(dim))
    # Line space rounds its fixed-point deposits at random, which leaves a little unbiased noise.
    assert np.abs(dimmed - 0.1 * full).sum() <= 1e-2 * 0.1 * full.sum()
    assert dimmed.sum() == pytest.approx(0.1 * full.sum(), rel=1e-3)


def test_absorption_fades_along_the_path():
    """Inside an absorbing medium light follows exp(-absorption * distance), pixel by pixel."""
    absorption = 2.0
    slab = {"id": "slab", "type": "path", "closed": True, "material_id": "slab",
            "vertices": [[-0.8, -0.3], [1.0, -0.3], [1.0, 0.3], [-0.8, 0.3]]}  # fmt: skip
    image = light(
        shot({"slab": material("glass", ior=1.0, absorption=absorption)}, [slab], [beam()])
    )
    rows = slice(H // 2 - 8, H // 2 + 8)
    profile = image[rows, :, 1].mean(axis=0)
    before = profile[column(-1.05) : column(-0.85)].mean()
    for x in (-0.7, -0.3, 0.0, 0.3, 0.9):
        expected = math.exp(-absorption * (x + 0.8))
        assert profile[column(x)] / before == pytest.approx(expected, rel=0.03), x
    # Past the slab the beam keeps what it left with.
    assert profile[column(1.1)] / before == pytest.approx(math.exp(-absorption * 1.8), rel=0.03)


def test_the_rays_of_a_thin_beam_do_not_all_fade_at_the_same_places():
    """A beam from one point, whose rays all have the same ends, fades as exp(-absorption * distance)."""
    absorption = 2.0
    slab = {"type": "path", "closed": True, "material_id": "slab",
            "vertices": [[-1.15, -0.3], [1.1, -0.3], [1.1, 0.3], [-1.15, 0.3]]}  # fmt: skip
    material_ = {"slab": material("glass", ior=1.0, absorption=absorption)}
    images = []
    for y in (0.0, -0.0):  # the same place, and so the same light to the byte
        laser = beam(y, radius=0.0)
        images.append(light(shot(material_, [slab], [laser], rays=20_000)))
    np.testing.assert_array_equal(*images)
    profile = images[0][:, :, 1].sum(axis=0)
    x = np.arange(column(-1.05), column(1.05))
    fall = profile[x] / profile[x[0]]
    np.testing.assert_allclose(fall, np.exp(-absorption * 2.4 / W * (x - x[0])), atol=0.02)


def test_the_strength_of_a_light_is_only_a_factor():
    """The rays and how they are drawn are the same whatever the lights' power, which cannot overflow them."""

    def shine(intensity):
        return light(shot({}, [], [beam(radius=0.0)], 200_000, intensity=intensity))

    one = shine(1.0)
    np.testing.assert_allclose(shine(1e6), 1e6 * one, rtol=1e-5)


def test_a_frame_that_overflowed_is_traced_again_and_leaves_the_next_alone():
    """A beam between two mirrors crosses the same slot more than it can hold at first."""
    mirrors = [
        {"type": "segment", "a": [x, -0.3], "b": [x, 0.3], "material_id": "mirror"}
        for x in (-1.15, 1.1)
    ]
    # Put the beam on the middle row at the peak of Z. A short path
    # then wraps a slot without needing hundreds of millions of edges.
    size = (16, 9)
    laser = beam(radius=0.0, nm=(445.0, 445.0))
    rays, depth = 1_000_000, 48

    def between(rays, depth):
        return shot({"mirror": material("mirror")}, mirrors, [laser], rays, depth=depth, size=size)

    session = _lpt2d.RenderSession(*size)
    session.render_shot(between(rays, depth))
    image = np.array(session.read_light())
    few = light(between(1_000, depth))
    assert image.sum() == pytest.approx(few.sum(), rel=1e-3)
    # One session, whatever it drew before, gives what a new one does.
    next_shot = prism_shot(rays=50_000, size=size)
    session.render_shot(next_shot)
    np.testing.assert_array_equal(session.read_light(), light(next_shot))


def test_refraction_does_not_depend_on_the_primitive():
    """A glass disc outlined by curves focuses a beam as a circle does."""
    glass = {"glass": material("glass", ior=1.5)}
    n, radius = 16, 0.3
    # A regular polygon around the circle, every corner smooth: the circle itself.
    around = radius / math.cos(math.pi / n)
    vertices = [[around * math.cos(2 * math.pi * i / n), around * math.sin(2 * math.pi * i / n), "smooth"]
                for i in range(n)]  # fmt: skip
    circle = {
        "id": "disc",
        "type": "circle",
        "center": [0, 0],
        "radius": radius,
        "material_id": "glass",
    }
    path = {
        "id": "disc",
        "type": "path",
        "vertices": vertices,
        "closed": True,
        "material_id": "glass",
    }
    lights = [beam(radius=0.2)]
    reference = light(shot(glass, [circle], lights))
    assert psnr(light(shot(glass, [path], lights)), reference) >= 40.0


def test_refraction_does_not_depend_on_winding():
    """Reversing the direction a glass outline is drawn in changes nothing."""
    # The exact image of the rays, so that only the tracer is compared: line space rounds each
    # segment at random, seeded by its coordinates, which differ in the last bit.
    reference = exact_light(prism_shot(rays=40_000))

    def reverse(doc):
        for shape in doc["shapes"]:
            if shape["material_id"] == "prism_glass":
                shape["vertices"].reverse()

    assert psnr(exact_light(prism_shot(reverse, rays=40_000)), reference) >= 60.0


def test_light_inside_glass_starts_inside():
    """Rays from a light inside a glass disc meet its surface from within: the steep ones stay trapped."""
    disc = {"id": "disc", "type": "circle", "center": [0, 0], "radius": 0.3, "material_id": "glass"}
    lights = [point(0.27, 0.0)]
    ys, xs = np.mgrid[0:H, 0:W]
    scale = W / (BOUNDS[2] - BOUNDS[0])
    within = np.hypot(xs + 0.5 - W / 2, ys + 0.5 - H / 2) < 0.29 * scale
    free = light(shot({}, [], lights))[within].sum()
    glass = light(shot({"glass": material("glass", ior=1.5)}, [disc], lights))[within].sum()
    # From 0.9 of the radius, about half the rays meet the surface beyond the
    # critical angle and circle inside for the rest of their twelve bounces,
    # so the disc holds several times the light that crosses it once. Treated
    # as arriving from outside, they would all leave at the first surface.
    assert glass / free > 2.5


def test_flat_spectrum_is_white_on_every_ray():
    """A full-spectrum light gives equal channels wherever it falls, not just on average."""
    image = light(shot({}, [], [point(0.0, 0.0)], rays=200_000))
    lit = image[image.sum(axis=2) > 0.2 * image.sum(axis=2).mean()]
    channel_mean = lit.mean(axis=0)
    assert channel_mean == pytest.approx(np.full(3, channel_mean.mean()), rel=0.01)
    # Pixel by pixel the colour stays close to grey: no rainbow speckle.
    chroma = np.abs(lit - lit.mean(axis=1, keepdims=True)).mean() / lit.mean()
    assert chroma < 0.05


def test_result_does_not_depend_on_batch_size():
    """Rays are numbered through the frame, so splitting it into batches differently traces the same rays."""

    def batch(size):
        def apply(doc):
            doc["trace"]["batch"] = size

        return apply

    whole = light(prism_shot(batch(400_000)))
    split = light(prism_shot(batch(50_000)))
    assert np.abs(whole - split).sum() <= 1e-4 * whole.sum()


@pytest.mark.parametrize(
    ("scene", "least"), [("prism", 33.5), ("lens", 34.5), ("twin_prisms", 32.0)]
)
@pytest.mark.parametrize("sampling", ["standard", "weighted"])
def test_line_space_draws_the_exact_image_of_its_rays(scene, least, sampling):
    """Against what the rays it traced amount to, pixel by pixel, with nothing in between
    (`exact_light`): the same light in all, and close to it in each."""
    shot = scene_shot(scene, rays=40_000, size=(W // 2, H // 2))
    drawn, exact = light(shot, sampling=sampling), exact_light(shot, sampling=sampling)
    # A line is drawn a pixel wide, so of the light in the last row of pixels before the walls
    # these scenes have along their frame, part falls outside it: 0.2 % of all of it. Away from
    # the frame's edge the two agree to 0.01 %.
    assert drawn.sum() == pytest.approx(exact.sum(), rel=2.5e-3)
    inner = np.s_[8:-8, 8:-8]
    assert drawn[inner].sum() == pytest.approx(exact[inner].sum(), rel=5e-4)
    # Observed (2026-12, Iris Xe): prism 35.0 dB, lens 36.4, twin_prisms 33.7, and a few dB more
    # with more rays: so few leave single lines, which a line one pixel wide blurs the most.
    assert psnr(drawn, exact) >= least


@pytest.mark.parametrize("width, height", [(213, 173), (173, 213)])
@pytest.mark.parametrize("slope", [-1, 1])
def test_diagonal_beam_crosses_gather_tiles_without_seams(width, height, slope):
    """A diagonal half a pixel off the grid corners passes through equal halves
    of adjacent pixels. It needs the furthest neighbour at every level. Check
    each pixel, including those in partial tiles at the edge of the image."""
    projector = beam(radius=0)
    projector.update(position=[-6, 6.5 if slope > 0 else height - 6.5], direction=[1, slope])
    lamp = json_shot(
        {}, [], [projector], bounds=(0, 0, width, height), size=(width, height), depth=1, rays=8192
    )
    # All rays follow the same path and carry the same wavelength.
    exact = exact_light(lamp, rays=1)
    assert np.abs(light(lamp) - exact).max() < 0.01 * exact.max()


def test_an_image_deposited_in_bands_holds_the_light_of_its_rays():
    """An image of more than a million and a half pixels is deposited a band of rows at a time
    (docs/LINE_SPACE.md, Cost): each piece of a ray in the bands it crosses, nothing of it left
    out or drawn twice where two bands meet. A lamp off the middle of an empty image crosses
    every band, upright and lying; one row of the image is a thousandth of its light."""
    lamp = make_shot(lights=[PointLight(position=[0.3, -0.2])], rays=4_000, size=(1920, 1440))
    drawn, exact = light(lamp), exact_light(lamp)
    assert drawn.sum() == pytest.approx(exact.sum(), rel=2e-4)
    for half in (np.s_[:720], np.s_[720:], np.s_[:, :960], np.s_[:, 960:]):
        assert drawn[half].sum() == pytest.approx(exact[half].sum(), rel=1e-3)


def test_fan_through_a_lens_stays_whole():
    """A fan of rays from a point, refracted by a smooth lens, has no gaps in it.

    Directions built on the GPU from an angle were not exactly unit length
    (its sine and cosine are approximate), and the circle intersection lost
    accuracy over the distance from the light. For some angles the hit point
    then lay far enough off the lens for the ray to meet the same surface
    twice, which cut dark lines through every beam that crossed a lens.
    """
    doc = scene_json("lens")
    doc["shapes"] = []
    doc["groups"] = [g for g in doc["groups"] if g["id"] == "biconvex"]
    doc["lights"] = [lamp for lamp in doc["lights"] if lamp["id"] == "beam_top"]
    doc["camera"] = {"bounds": [-0.6, 0.1, 1.0, 1.0]}
    doc["canvas"] = {"width": 1920, "height": 1080}
    doc["trace"].update(rays=1_000_000, depth=2)  # the beam to the lens, and its first piece inside
    image = light(load_json(doc)).mean(axis=2)
    # Mid-lens: the lens spans columns 648 to 792, the beam rows 507 to 573.
    inside = image[512:569, 700]
    assert inside.min() >= 0.9 * np.median(inside)


def light_around_a_point(px: float, py: float, size: int, samples: int = 200_000) -> np.ndarray:
    """What line space should draw of a point light at pixel (px, py) of an empty square image, up to
    a factor: every ray, in each row it crosses of the hierarchy that holds it (columns for a ray closer
    to horizontal), shared between the two pixels nearest to it there in proportion to how close each is.
    """
    image = np.zeros((size, size))
    angle = (np.arange(samples) + 0.5) / samples * (math.pi / 2.0) - math.pi / 4.0
    slope = np.tan(angle)
    weight = np.sqrt(1.0 + slope * slope)

    def eighth(view, x0, y0):
        """Rays within 45 degrees of straight down the rows of `view`, from (x0, y0)."""
        for row in range(math.ceil(y0), size):
            x = x0 + slope * (row + 0.5 - y0) - 0.5
            left = np.floor(x).astype(np.int64)
            share = x - left
            for column, part in ((left, 1.0 - share), (left + 1, share)):
                ok = (column >= 0) & (column < size)
                view[row] += np.bincount(column[ok], weights=(weight * part)[ok], minlength=size)

    eighth(image, px, py)
    eighth(image[::-1], px, size - py)
    eighth(image.T, py, px)
    eighth(image.T[::-1], py, size - px)
    return image


@pytest.mark.parametrize("sampling", ["standard", "weighted"])
def test_point_keeps_the_nearest_rows_quiet(sampling):
    """Compare the shape of the bright inner ring to a continuous fan of rays."""
    size = 40
    at = (0.0131, 0.0237)
    px, py = (at[0] + 1.0) * size / 2.0, size - (at[1] + 1.0) * size / 2.0
    rows, columns = np.mgrid[0:size, 0:size]
    distance = np.maximum(abs(columns + 0.5 - px), abs(rows + 0.5 - py))
    ring = (distance >= 2.0) & (distance < 7.0)
    expected = light_around_a_point(px, py, size, samples=8192)[ring]
    sh = json_shot(
        {}, [], [point(*at)], size=(size, size), rays=16_384, depth=1, seed_mode="decorrelated"
    )
    measured = light(sh, frames=range(4), sampling=sampling).sum(axis=3)[:, ring]
    # Each frame gets its own normalisation. Measure the error before
    # averaging frames so that noise cannot cancel out.
    measured *= expected.sum() / measured.sum(axis=1, keepdims=True)
    assert np.sqrt(np.mean((measured / expected - 1.0) ** 2)) < 0.04


@pytest.mark.parametrize("sampling", ["standard", "weighted"])
def test_light_around_a_point_has_no_pattern(sampling):
    """Line space draws a point light's rays as they are: what is left over is noise, not spokes.

    Rays that share a point repeat, from one to the next, whatever the accumulator does to a line
    according to where it falls between pixels. Blocks of the hierarchy that were too long for their
    distance from the light left spokes of up to one part in a hundred around it, and a dotted line
    of eight along each diagonal, where one hierarchy takes over from the other.
    """
    size = 160
    at = (0.0131, 0.0237)
    px, py = (at[0] + 1.0) * size / 2.0, size - (at[1] + 1.0) * size / 2.0
    expected = light_around_a_point(px, py, size)

    sh = json_shot(
        {}, [], [point(*at)], size=(size, size), rays=4_000_000, depth=1, seed_mode="decorrelated"
    )
    frames = light(sh, frames=(0, 1), sampling=sampling).sum(axis=3)

    rows, columns = np.mgrid[0:size, 0:size]
    dx, dy = np.abs(columns + 0.5 - px), np.abs(rows + 0.5 - py)
    far, near = np.maximum(dx, dy), np.minimum(dx, dy)
    ring = (far >= 4.0) & (far < 72.0)
    error = [np.where(ring, frame / np.where(ring, expected, 1.0) * (expected[ring].sum() / frame[ring].sum()) - 1.0, 0.0)
             for frame in frames]  # fmt: skip

    def pattern(where) -> float:
        """The part of the error that two frames with different noise share."""
        return math.sqrt(max(float((error[0][where] * error[1][where]).mean()), 0.0))

    noise = float(np.sqrt(((error[0] - error[1])[ring] ** 2).mean() / 2.0))
    assert 5e-4 < noise < 2e-2  # the frames do differ, and by little enough to see a pattern under
    assert pattern(ring) < 3e-3
    assert pattern(ring & (near > 0.93 * far)) < 6e-3  # along the diagonals


@pytest.mark.parametrize("sampling", ["standard", "weighted"])
def test_the_image_of_a_light_in_a_mirror_has_no_pattern_either(sampling):
    """A lamp three pixels from a flat mirror: above it, its light and that of its image, a lamp
    six pixels further down. The reflected rays share that point as the direct ones share the lamp,
    which the tracer tells line space for every piece of a ray (`test_optics.py`); treated as any
    other segment they left a pattern of one part in a hundred here.
    """
    size, gap = 160, 3.0
    px, mirror_row = 80.3, 120
    py = mirror_row - gap
    expected = light_around_a_point(px, py, size) + light_around_a_point(px, py + 2.0 * gap, size)

    level = 1.0 - mirror_row * 2.0 / size
    mirror = {"type": "segment", "a": [-3.0, level], "b": [3.0, level], "material_id": "mirror"}
    lamp = point(px * 2.0 / size - 1.0, 1.0 - py * 2.0 / size)
    sh = json_shot({"mirror": material("mirror")}, [mirror], [lamp], size=(size, size), rays=4_000_000, depth=2,
                   seed_mode="decorrelated")  # fmt: skip
    frames = light(sh, frames=(0, 1), sampling=sampling).sum(axis=3)

    # Above the lamp and within 39 degrees of straight up, where every ray of both is in one hierarchy.
    rows, columns = np.mgrid[0:size, 0:size]
    up = py - (rows + 0.5)
    cone = (up >= 4.0) & (up < 28.0) & (np.abs(columns + 0.5 - px) < 0.8 * up)
    error = [np.where(cone, frame / np.where(cone, expected, 1.0) * (expected[cone].sum() / frame[cone].sum()) - 1.0, 0.0)
             for frame in frames]  # fmt: skip
    noise = float(np.sqrt(((error[0] - error[1])[cone] ** 2).mean() / 2.0))
    assert 5e-4 < noise < 1e-2
    assert math.sqrt(max(float((error[0][cone] * error[1][cone]).mean()), 0.0)) < 2e-3


@pytest.mark.parametrize("sampling", ["standard", "weighted"])
def test_coloured_glass_filters_white_light_exactly(sampling):
    """White light in coloured glass is every wavelength fading at its own rate.

    Over a distance of 1 / absorption light falls to 1/e and white light
    takes on the glass's colour, so wavelength by wavelength the light left
    after a depth d is (colour / e) ** (absorption * d). The sum over the spectrum is not an
    exponential, and a ray that carries several wavelengths used to be drawn
    as if it were one: right at both ends of its path through the glass and
    up to 13 % off in between.
    """
    amber, absorption = [1.0, 0.55, 0.1], 1.5

    def colour(nm: float) -> float:
        return _lpt2d.color_response(amber, float(nm)) / math.e

    amber_glass = material("glass", ior=1.0, absorption=absorption, color=amber)
    block = {"id": "block", "type": "path", "closed": True, "material_id": "amber",
             "vertices": [[-0.6, -0.3], [0.6, -0.3], [0.6, 0.3], [-0.6, 0.3]]}  # fmt: skip
    sh = shot(
        {"amber": amber_glass},
        [block],
        [beam(radius=0.1, nm=(380.0, 780.0))],
        rays=2_000_000,
        depth=3,
    )
    row = light(sh, sampling=sampling)[H // 2 - 8 : H // 2 + 8].mean(axis=0)
    wavelengths = np.arange(380.5, 780.0, 1.0)
    rgb = np.array([_lpt2d.wavelength_to_rgb(float(nm)) for nm in wavelengths])
    white = row[column(-0.9) : column(-0.7)].mean(axis=0)
    for x in (-0.5, -0.3, 0.0, 0.3, 0.5):
        left = np.array([colour(nm) ** (absorption * (x + 0.6)) for nm in wavelengths])
        expected = (rgb * left[:, None]).mean(axis=0) / rgb.mean(axis=0)
        measured = row[column(x) - 1 : column(x) + 2].mean(axis=0) / white
        assert measured[:2] == pytest.approx(
            expected[:2], rel=0.01
        )  # red and green; blue is all but gone


@pytest.mark.parametrize("sampling", ["standard", "weighted"])
@pytest.mark.parametrize(
    "colour, absorption, left, right",
    [
        ([1.0, 0.1, 0.01], 1.5, -1.0, 1.0),
        ([0.02, 0.01, 1.0], 0.3, -0.5, 0.5),  # both ends outside the view
        ([0.02, 0.01, 1.0], 100.0, -1.0, -0.25),  # transmitted light underflows
        ([0.5, 0.5, 0.5], 2000.0, -1.0, 1.0),  # one common rate
    ],
)
def test_absorbing_slab_by_column(sampling, colour, absorption, left, right):
    """Integrate each of four spectral lines over every pixel, including across interfaces."""
    measured, expected = slab_profile(
        sampling, colour, absorption, left, right, (455.0, 505.0, 560.0, 630.0), 262_144
    )
    np.testing.assert_allclose(measured, expected, atol=0.002)


def test_weighted_absorption_at_low_ray_count():
    """A single wavelength isolates the noise of the cuts along each absorbing piece."""
    measured, expected = slab_profile(
        "weighted", [0.02, 0.01, 1.0], 0.2, -0.5, 0.5, (560.0,), 8192, frames=range(8)
    )
    assert np.sqrt(np.mean((measured - expected) ** 2)) < 0.001


def slab_profile(sampling, colour, absorption, left, right, wavelengths, rays, frames=(0,)):
    width, height = 321, 80
    dx = (right - left) / width
    half = height * dx / 2
    laser = beam(radius=0.01)
    laser["spectrum"] = {"type": "lines", "lines": [[nm, 0.0, 1.0] for nm in wavelengths]}
    glass = material("glass", ior=1.0, absorption=absorption, color=colour)
    slab = {"type": "path", "material_id": "glass", "closed": True,
            "vertices": [[-0.8, -0.4], [0.8, -0.4], [0.8, 0.4], [-0.8, 0.4]]}  # fmt: skip
    sh = json_shot(
        {"glass": glass},
        [slab],
        [laser],
        bounds=(left, -half, right, half),
        size=(width, height),
        rays=rays,
        depth=4,
        intensity=1.0,
    )
    if len(frames) > 1:
        sh.trace.seed_mode = "decorrelated"
    # A column collects the whole beam. Convert length per unit area to
    # the average transmitted power between its two edges.
    measured = light(sh, sampling=sampling, frames=frames).sum(axis=-3) * dx
    edges = np.linspace(left, right, width + 1)
    return measured, slab_transmission(edges, 0.8, wavelengths, colour, absorption)


def slab_transmission(edges, half, wavelengths, colour, absorption):
    """Mean power in each interval along a beam through glass from -half to +half."""
    into = np.clip(edges + half, 0.0, 2 * half)
    before = np.diff(np.minimum(edges, -half))
    after = np.diff(np.maximum(edges, half))
    expected = np.zeros((len(edges) - 1, 3))
    for nm in wavelengths:
        rate = absorption * (1.0 - math.log(max(_lpt2d.color_response(colour, nm), 1e-6)))
        inside = np.exp(-rate * into[:-1]) * -np.expm1(-rate * np.diff(into)) / rate
        energy = before + inside + after * math.exp(-rate * 2 * half)
        expected += energy[:, None] * _lpt2d.wavelength_to_rgb(nm)
    return expected / (len(wavelengths) * np.diff(edges)[:, None])


def test_ears_branches_keep_the_spectrum_and_power_through_coloured_glass():
    # A horizontal beam misses the frame. A short diagonal splitter intercepts
    # one sixty-fourth of it and sends half that power straight up into the glass.
    # Make the turn rare enough that branching pays even with replay cost.
    intercepted, reflected = 1 / 64, 0.5
    radius = 0.25
    d = radius * intercepted
    wavelengths = (455.0, 505.0, 560.0, 630.0)
    colour, absorption = [1.0, 0.55, 0.1], 4.0
    laser = beam(y=-1.0, radius=radius)
    laser["spectrum"] = {"type": "lines", "lines": [[nm, 0.0, 1.0] for nm in wavelengths]}
    sh = json_shot(
        {
            "turn": material("splitter", reflectance=reflected),
            "glass": material("glass", ior=1.0, absorption=absorption, color=colour),
        },
        [
            {"type": "segment", "material_id": "turn", "a": [-d, -1 - d], "b": [d, -1 + d]},
            {
                "type": "path",
                "closed": True,
                "material_id": "glass",
                "vertices": [[-0.8, -0.35], [0.8, -0.35], [0.8, 0.35], [-0.8, 0.35]],
            },
        ],
        [laser],
        bounds=(-1, -0.5625, 1, 0.5625),
        size=(320, 180),
        rays=1_048_576,
        depth=5,
        intensity=1.0,
    )
    plan = plan_ears(sh, rays=4096)
    assert plan.splits > 0 and plan.terminated > 0
    # Integrate across every row from bottom to top. Dividing by the
    # known incident fraction checks even the absolute scale of the beam.
    image = light(sh, sampling=plan)
    edges = np.linspace(-0.5625, 0.5625, 181)
    measured = image[::-1].sum(axis=1) * (2 / 320) / (intercepted * reflected)
    expected = slab_transmission(edges, 0.35, wavelengths, colour, absorption)
    np.testing.assert_allclose(measured, expected, atol=0.005)
