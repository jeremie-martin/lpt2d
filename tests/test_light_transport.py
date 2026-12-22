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

import copy
import json
import math
from pathlib import Path

import numpy as np
import pytest

import _lpt2d

ROOT = Path(__file__).resolve().parents[1]
W, H = 480, 270
BOUNDS = (-1.2, -0.675, 1.2, 0.675)

MATERIAL = {
    "ior": 1.0, "roughness": 0.0, "metallic": 0.0, "transmission": 0.0, "absorption": 0.0, "cauchy_b": 0.0,
    "albedo": 1.0, "emission": 0.0, "spectral_c0": 0.0, "spectral_c1": 0.0, "spectral_c2": 0.0, "fill": 0.0,
}  # fmt: skip


def material(**fields) -> dict:
    return {**MATERIAL, **fields}


def beam(y: float = 0.0, radius: float = 0.1, nm: tuple[float, float] = (550.0, 550.0), intensity=1.0) -> dict:
    """A collimated beam travelling in +x from the left edge."""
    return {
        "id": "beam", "type": "projector", "position": [-1.1, y], "direction": [1, 0], "source_radius": radius,
        "spread": 0.0, "profile": "uniform", "source": "line", "softness": 0.0, "intensity": intensity,
        "spectrum": {"type": "range", "wavelength_min": nm[0], "wavelength_max": nm[1]},
    }  # fmt: skip


def point(x: float, y: float, intensity: float = 1.0) -> dict:
    return {"id": "point", "type": "point", "position": [x, y], "intensity": intensity,
            "spectrum": {"type": "range", "wavelength_min": 380.0, "wavelength_max": 780.0}}  # fmt: skip


def shot(materials: dict, shapes: list, lights: list, rays: int = 400_000, size=(W, H), depth: int = 12):
    doc = json.loads((ROOT / "scenes" / "prism.json").read_text())
    doc.update(materials=materials, shapes=shapes, lights=lights, groups=[])
    doc["camera"] = {"bounds": list(BOUNDS)}
    doc["canvas"] = {"width": size[0], "height": size[1]}
    doc["trace"].update(rays=rays, depth=depth)
    return _lpt2d.load_shot_json_string(json.dumps(doc))


def light(sh, line_space: bool = True) -> np.ndarray:
    session = _lpt2d.RenderSession(sh.canvas.width, sh.canvas.height, line_space=line_space)
    try:
        assert session.uses_line_space == line_space
        session.render_shot(sh)
        return np.array(session.read_light(), dtype=np.float64)
    finally:
        session.close()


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


PRISM = json.loads((ROOT / "scenes" / "prism.json").read_text())


def prism_shot(mutate=None, rays: int = 400_000, size=(W, H)):
    doc = copy.deepcopy(PRISM)
    doc["canvas"] = {"width": size[0], "height": size[1]}
    doc["trace"]["rays"] = rays
    if mutate:
        mutate(doc)
    return _lpt2d.load_shot_json_string(json.dumps(doc))


@pytest.mark.parametrize("line_space", [True, False])
def test_brightness_scales_with_light_intensity(line_space):
    """Ten times less light is the same image ten times dimmer: nothing is cut off at a threshold."""
    full = light(prism_shot(), line_space)

    def dim(doc):
        doc["lights"][0]["intensity"] = 0.1

    dimmed = light(prism_shot(dim), line_space)
    # Quads trace the same rays and differ only by float rounding in the
    # sums; line space rounds its fixed-point deposits at random, which
    # leaves a little unbiased noise.
    tolerance = 1e-2 if line_space else 1e-3
    assert np.abs(dimmed - 0.1 * full).sum() <= tolerance * 0.1 * full.sum()
    assert dimmed.sum() == pytest.approx(0.1 * full.sum(), rel=1e-3)


@pytest.mark.parametrize("line_space", [True, False])
def test_absorption_fades_along_the_path(line_space):
    """Inside an absorbing medium light follows exp(-absorption * distance), pixel by pixel."""
    absorption = 2.0
    slab = {"id": "slab", "type": "polygon", "material_id": "slab",
            "vertices": [[-0.8, -0.3], [1.0, -0.3], [1.0, 0.3], [-0.8, 0.3]]}  # fmt: skip
    image = light(shot({"slab": material(transmission=1.0, absorption=absorption)}, [slab], [beam()]), line_space)
    rows = slice(H // 2 - 8, H // 2 + 8)
    profile = image[rows, :, 1].mean(axis=0)
    before = profile[column(-1.05) : column(-0.85)].mean()
    for x in (-0.7, -0.3, 0.0, 0.3, 0.9):
        expected = math.exp(-absorption * (x + 0.8))
        assert profile[column(x)] / before == pytest.approx(expected, rel=0.03), x
    # Past the slab the beam keeps what it left with.
    assert profile[column(1.1)] / before == pytest.approx(math.exp(-absorption * 1.8), rel=0.03)


def test_refraction_does_not_depend_on_the_primitive():
    """A glass disc outlined by curves focuses a beam as a circle does."""
    glass = {"glass": material(ior=1.5, transmission=1.0)}
    n, radius = 16, 0.3
    points = []
    for i in range(n):
        a0, am = 2 * math.pi * i / n, 2 * math.pi * (i + 0.5) / n
        points.append([radius * math.cos(a0), radius * math.sin(a0)])
        control = radius / math.cos(math.pi / n)
        points.append([control * math.cos(am), control * math.sin(am)])
    points.append(points[0])
    circle = {"id": "disc", "type": "circle", "center": [0, 0], "radius": radius, "material_id": "glass"}
    path = {"id": "disc", "type": "path", "points": points, "closed": False, "material_id": "glass"}
    lights = [beam(radius=0.2)]
    reference = light(shot(glass, [circle], lights))
    assert psnr(light(shot(glass, [path], lights)), reference) >= 40.0


def test_refraction_does_not_depend_on_winding():
    """Reversing the direction a glass edge is drawn in changes nothing."""
    # Quads, so that only the tracer is compared: line space rounds each
    # segment at random, seeded by its coordinates, which differ in the last bit.
    reference = light(prism_shot(), line_space=False)

    def reverse(doc):
        for shape in doc["shapes"]:
            if shape["material_id"] == "prism_glass":
                shape["a"], shape["b"] = shape["b"], shape["a"]

    assert psnr(light(prism_shot(reverse), line_space=False), reference) >= 60.0


def test_light_inside_glass_starts_inside():
    """Rays from a light inside a glass disc meet its surface from within: the steep ones stay trapped."""
    disc = {"id": "disc", "type": "circle", "center": [0, 0], "radius": 0.3, "material_id": "glass"}
    lights = [point(0.27, 0.0)]
    ys, xs = np.mgrid[0:H, 0:W]
    scale = W / (BOUNDS[2] - BOUNDS[0])
    within = np.hypot(xs + 0.5 - W / 2, ys + 0.5 - H / 2) < 0.29 * scale
    free = light(shot({}, [], lights))[within].sum()
    glass = light(shot({"glass": material(ior=1.5, transmission=1.0)}, [disc], lights))[within].sum()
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

    whole = light(prism_shot(batch(400_000)), line_space=False)
    split = light(prism_shot(batch(50_000)), line_space=False)
    assert np.abs(whole - split).sum() <= 1e-4 * whole.sum()


@pytest.mark.parametrize("scene", ["prism", "lens"])
def test_line_space_is_closer_to_the_exact_image_than_quads(scene):
    """Against the same rays supersampled four times, line space beats the quad pipeline's blur."""
    doc = json.loads((ROOT / "scenes" / f"{scene}.json").read_text())
    rays = 1_000_000

    def at(size):
        d = copy.deepcopy(doc)
        d["canvas"] = {"width": size[0], "height": size[1]}
        d["trace"]["rays"] = rays
        return _lpt2d.load_shot_json_string(json.dumps(d))

    fine = light(at((W * 4, H * 4)), line_space=False)
    exact = fine.reshape(H, 4, W, 4, 3).mean(axis=(1, 3))
    lines = psnr(light(at((W, H))), exact)
    quads = psnr(light(at((W, H)), line_space=False), exact)
    assert lines >= 40.0
    assert lines >= quads - 1.0


def test_fan_through_a_lens_stays_whole():
    """A fan of rays from a point, refracted by a smooth lens, has no gaps in it.

    Directions built on the GPU from an angle were not exactly unit length
    (its sine and cosine are approximate), and the circle intersection lost
    accuracy over the distance from the light. For some angles the hit point
    then lay far enough off the lens for the ray to meet the same surface
    twice, which cut dark lines through every beam that crossed a lens.
    """
    doc = json.loads((ROOT / "scenes" / "lens.json").read_text())
    doc["shapes"] = []
    doc["groups"] = [g for g in doc["groups"] if g["id"] == "biconvex"]
    doc["lights"] = [lamp for lamp in doc["lights"] if lamp["id"] == "beam_top"]
    doc["camera"] = {"bounds": [-0.6, 0.1, 1.0, 1.0]}
    doc["canvas"] = {"width": 1920, "height": 1080}
    doc["trace"].update(rays=1_000_000, depth=2)  # the beam to the lens, and its first piece inside
    image = light(_lpt2d.load_shot_json_string(json.dumps(doc)), line_space=False).mean(axis=2)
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


def test_light_around_a_point_has_no_pattern():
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

    doc = json.loads((ROOT / "scenes" / "prism.json").read_text())
    doc.update(materials={}, shapes=[], lights=[point(*at)], groups=[])
    doc["camera"] = {"bounds": [-1.0, -1.0, 1.0, 1.0]}
    doc["canvas"] = {"width": size, "height": size}
    doc["trace"].update(rays=4_000_000, depth=1, seed_mode="decorrelated")
    sh = _lpt2d.load_shot_json_string(json.dumps(doc))
    session = _lpt2d.RenderSession(size, size)
    try:
        frames = []
        for frame in (0, 1):
            session.render_shot(sh, frame)
            frames.append(np.array(session.read_light(), dtype=np.float64).sum(axis=2))
    finally:
        session.close()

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


def test_the_image_of_a_light_in_a_mirror_has_no_pattern_either():
    """A lamp three pixels from a flat mirror: above it, its light and that of its image, a lamp
    six pixels further down. The reflected rays share that point as the direct ones share the lamp,
    which the tracer tells line space for every piece of a ray (`test_optics.py`); treated as any
    other segment they left a pattern of one part in a hundred here.
    """
    size, gap = 160, 3.0
    px, mirror_row = 80.3, 120
    py = mirror_row - gap
    expected = light_around_a_point(px, py, size) + light_around_a_point(px, py + 2.0 * gap, size)

    doc = json.loads((ROOT / "scenes" / "prism.json").read_text())
    level = 1.0 - mirror_row * 2.0 / size
    mirror = {"id": "mirror", "type": "segment", "a": [-3.0, level], "b": [3.0, level], "material_id": "mirror"}
    doc.update(materials={"mirror": dict(doc["materials"]["wall_mirror"], roughness=0.0, albedo=1.0)},
               shapes=[mirror], lights=[point(px * 2.0 / size - 1.0, 1.0 - py * 2.0 / size)], groups=[])  # fmt: skip
    doc["camera"] = {"bounds": [-1.0, -1.0, 1.0, 1.0]}
    doc["canvas"] = {"width": size, "height": size}
    doc["trace"].update(rays=4_000_000, depth=2, seed_mode="decorrelated")
    sh = _lpt2d.load_shot_json_string(json.dumps(doc))
    session = _lpt2d.RenderSession(size, size)
    try:
        frames = []
        for frame in (0, 1):
            session.render_shot(sh, frame)
            frames.append(np.array(session.read_light(), dtype=np.float64).sum(axis=2))
    finally:
        session.close()

    # Above the lamp and within 39 degrees of straight up, where every ray of both is in one hierarchy.
    rows, columns = np.mgrid[0:size, 0:size]
    up = py - (rows + 0.5)
    cone = (up >= 4.0) & (up < 28.0) & (np.abs(columns + 0.5 - px) < 0.8 * up)
    error = [np.where(cone, frame / np.where(cone, expected, 1.0) * (expected[cone].sum() / frame[cone].sum()) - 1.0, 0.0)
             for frame in frames]  # fmt: skip
    noise = float(np.sqrt(((error[0] - error[1])[cone] ** 2).mean() / 2.0))
    assert 5e-4 < noise < 1e-2
    assert math.sqrt(max(float((error[0][cone] * error[1][cone]).mean()), 0.0)) < 2e-3


@pytest.mark.parametrize("line_space", [False, True])
def test_coloured_glass_filters_white_light_exactly(line_space):
    """White light in coloured glass is every wavelength fading at its own rate.

    The glass's colour is what white light has become after a distance of
    1 / absorption, so wavelength by wavelength the light left after a depth
    d is colour ** (absorption * d). The sum over the spectrum is not an
    exponential, and a ray that carries several wavelengths used to be drawn
    as if it were one: right at both ends of its path through the glass and
    up to 13 % off in between.
    """
    coeffs, absorption = (-3.0, 9.0, 0.0), 1.5  # amber

    def colour(nm: float) -> float:
        t = (nm - 380.0) / 400.0
        x = coeffs[0] + coeffs[1] * t + coeffs[2] * t * t
        return 0.5 + x / (2.0 * math.sqrt(1.0 + x * x))

    amber = material(transmission=1.0, absorption=absorption, spectral_c0=coeffs[0], spectral_c1=coeffs[1],
                     spectral_c2=coeffs[2])  # fmt: skip
    block = {"id": "block", "type": "polygon", "material_id": "amber",
             "vertices": [[-0.6, -0.3], [0.6, -0.3], [0.6, 0.3], [-0.6, 0.3]]}  # fmt: skip
    sh = shot({"amber": amber}, [block], [beam(radius=0.1, nm=(380.0, 780.0))], rays=2_000_000, depth=3)
    row = light(sh, line_space=line_space)[H // 2 - 8 : H // 2 + 8].mean(axis=0)
    wavelengths = np.arange(380.5, 780.0, 1.0)
    rgb = np.array([_lpt2d.wavelength_to_rgb(float(nm)) for nm in wavelengths])
    white = row[column(-0.9) : column(-0.7)].mean(axis=0)
    for x in (-0.5, -0.3, 0.0, 0.3, 0.5):
        left = np.array([colour(nm) ** (absorption * (x + 0.6)) for nm in wavelengths])
        expected = (rgb * left[:, None]).mean(axis=0) / rgb.mean(axis=0)
        measured = row[column(x) - 1 : column(x) + 2].mean(axis=0) / white
        assert measured[:2] == pytest.approx(expected[:2], rel=0.01)  # red and green; blue is all but gone
