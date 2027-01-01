"""The tracer against optics that can be worked out by hand.

Every check here reads the paths the tracer produces
(`RenderSession.trace_paths`) and compares them with a formula: the law of
reflection, Snell's law with dispersion, the Fresnel equations, the
transmission of a slab, the critical angle, the deviation of a prism, the
focal length of a lens, Beer-Lambert absorption. Nothing is drawn, so what is
tested is the tracer alone, to the accuracy of 32-bit floats and not of
pixels.

The last group has no formula to compare with but a property that must hold
for every kind of shape: a ray that enters glass travels through it, and is
not sent back out by the surface it has just crossed.
"""

from __future__ import annotations

import math

import numpy as np
import pytest
from _render import flux, headings, json_shot, light, make_shot, material
from _render import paths as trace

import _lpt2d
from anim import (
    Group,
    PointLight,
    ProjectorLight,
    Transform2D,
    arc_vertices,
    biconvex_lens,
    emissive,
    hemispherical_lens,
    mirror,
    plan_ears,
    plano_convex_lens,
    thick_arc,
)


def glass(ior: float = 1.5, **fields) -> dict:
    return material("glass", ior=ior, **fields)


WHITE = (380.0, 780.0)
D_LINE, F_LINE, C_LINE = 587.5618, 486.1327, 656.2725  # yellow, blue and red, in nm


def index(ior: float, dispersion: float, nm: float) -> float:
    """The index of a glass known by its two numbers: `ior` at the d line, `dispersion` more at
    the F line than at the C line, and Cauchy's A + B / nm^2 through them."""
    return ior + dispersion * (nm**-2 - D_LINE**-2) / (F_LINE**-2 - C_LINE**-2)


def beam(position, direction, radius: float = 0.0, nm=WHITE, spread: float = 0.0) -> dict:
    """A collimated beam `2 * radius` wide, or a fan of full angle `spread` from a point."""
    nm = (nm, nm) if isinstance(nm, (int, float)) else nm
    return {
        "id": "beam", "type": "projector", "position": list(position), "direction": list(direction),
        "source_radius": radius, "spread": spread, "source": "line", "softness": 0.0,
        "intensity": 1.0, "spectrum": {"type": "range", "wavelength_min": nm[0], "wavelength_max": nm[1]},
    }  # fmt: skip


def polygon(vertices, material_id: str = "glass", corner_radius: float = 0.0, smooth: bool = False,
            closed: bool = True) -> dict:  # fmt: skip
    """A path through `vertices`. One given as (x, y) takes the corner asked for all; one given
    with its own, (x, y, radius) or (x, y, "smooth"), keeps it."""
    corner = ["smooth"] if smooth else [corner_radius] if corner_radius > 0.0 else []
    return {"id": "polygon", "type": "path", "closed": closed, "material_id": material_id,
            "vertices": [list(v) + corner if len(v) == 2 else list(v) for v in vertices]}  # fmt: skip


def arcs(*parts, material_id: str = "glass") -> dict:
    """A closed path of circular arcs, each (centre, radius, start angle, sweep), joined end to
    end by straight edges where one does not start where the last ended."""
    vertices: list = []
    for part in parts:
        vertices += [
            v
            for v in arc_vertices(*part)
            if not vertices or math.dist(v[:2], vertices[-1][:2]) > 1e-6
        ]
    if math.dist(vertices[0][:2], vertices[-1][:2]) < 1e-6:
        vertices.pop()
    return polygon(vertices, material_id)


def box(x0, y0, x1, y1, material_id: str = "glass") -> dict:
    return polygon([(x0, y0), (x1, y0), (x1, y1), (x0, y1)], material_id)


def circle(center, radius, material_id: str = "glass") -> dict:
    return {
        "id": "circle",
        "type": "circle",
        "center": list(center),
        "radius": radius,
        "material_id": material_id,
    }


def paths(
    materials: dict,
    shapes: list,
    lights: list,
    rays: int = 20_000,
    depth: int = 12,
    *,
    sampling="standard",
) -> np.ndarray:
    """The pieces of `rays` paths through a scene (`_render.paths` names the columns)."""
    shot = json_shot(
        materials, shapes, lights, bounds=(-2.0, -2.0, 2.0, 2.0), size=(64, 64), depth=depth
    )
    return trace(shot, rays, sampling=sampling)


def start(s):
    return s[:, 0:2]


def end(s):
    return s[:, 2:4]


def length(s):
    return np.linalg.norm(end(s) - start(s), axis=1)


def starting_on(s, where, tolerance: float = 2e-4):
    """Segments that start where `where(x, y)` is within `tolerance` of zero."""
    return s[np.abs(where(s[:, 0], s[:, 1])) < tolerance]


def refract(d, n, eta):
    """Snell's law for unit direction d meeting a surface with unit normal n against it; eta = n1 / n2."""
    cos_i = -np.dot(d, n)
    k = 1.0 - eta * eta * (1.0 - cos_i * cos_i)
    assert k >= 0.0
    return eta * np.asarray(d) + (eta * cos_i - math.sqrt(k)) * np.asarray(n)


def fresnel(cos_i: float, n1: float, n2: float) -> float:
    """Reflectance of unpolarised light."""
    sin_t = n1 / n2 * math.sqrt(1.0 - cos_i * cos_i)
    if sin_t >= 1.0:
        return 1.0
    cos_t = math.sqrt(1.0 - sin_t * sin_t)
    rs = (n1 * cos_i - n2 * cos_t) / (n1 * cos_i + n2 * cos_t)
    rp = (n2 * cos_i - n1 * cos_t) / (n1 * cos_t + n2 * cos_i)
    return 0.5 * (rs * rs + rp * rp)


def unit(angle: float) -> np.ndarray:
    return np.array([math.cos(angle), math.sin(angle)])


def downwards(incidence: float) -> np.ndarray:
    """Travelling right and down, at `incidence` from the normal of a level surface."""
    return np.array([math.sin(incidence), -math.cos(incidence)])


def _points(xy) -> np.ndarray:
    """Points as the tracer wrote them, each as one number that is equal only for the same floats."""
    return np.ascontiguousarray(xy, dtype=np.float32).view(np.uint64).ravel()


def followed(previous, s) -> int:
    """How many pieces of `previous` end exactly where a piece of `s` starts."""
    return int(np.isin(_points(previous[:, 2:4]), _points(s[:, 0:2])).sum())


def continuing(s, previous):
    """The pieces of `s` that start exactly where a piece of `previous` ends."""
    return s[np.isin(_points(s[:, 0:2]), _points(previous[:, 2:4]))]


# ── Directions ──────────────────────────────────────────────────────────


def test_grouping_by_position_traces_the_same_set_of_rays():
    # In a close view the aperture matters to work ordering. In a wide
    # view it is tiny. Include several full blocks and a partial group.
    wall = {"type": "segment", "a": [1, -2], "b": [1, 2], "material_id": "wall"}
    lamp = beam((-1, 0), (1, 0), radius=0.5, spread=0.3)
    rays = 2**15 + 2**13 + 2**10 + 17

    def ordered(span):
        shot = json_shot(
            {"wall": material("absorber")},
            [wall],
            [lamp],
            bounds=(-span, -span, span, span),
            size=(64, 64),
            depth=1,
        )
        pieces = trace(shot, rays)
        assert len(pieces) == rays
        assert np.unique(pieces[:, 11]).size == rays
        return pieces[pieces[:, 11].argsort()]

    np.testing.assert_array_equal(ordered(2.0), ordered(128.0))


@pytest.mark.parametrize("tilt", [0.2, 0.7, 1.3])
def test_mirror_reflects_at_the_angle_of_incidence(tilt):
    along = unit(tilt)  # the mirror passes through the origin in this direction
    mirror = {
        "type": "segment",
        "a": list(-2 * along),
        "b": list(2 * along),
        "material_id": "mirror",
    }
    s = paths(
        {"mirror": material("mirror")},
        [mirror],
        [beam((-1.5, 0.0), (1, 0), radius=0.2)],
        depth=2,
    )
    reflected = starting_on(s, lambda x, y: x * along[1] - y * along[0])
    assert len(reflected) == 20_000
    normal = np.array([-along[1], along[0]])
    expected = np.array([1.0, 0.0]) - 2.0 * normal[0] * normal
    assert np.abs(headings(reflected) - expected).max() < 2e-6


@pytest.mark.parametrize("share", [0.0, 0.3, 1.0])
def test_a_splitter_reflects_a_share_and_passes_the_rest_unbent(share):
    """Whatever the angle, and with no other effect on the light that goes through."""
    d = downwards(0.9)
    floor = {"type": "segment", "a": [-2.0, 0.0], "b": [2.0, 0.0], "material_id": "splitter"}
    s = paths({"splitter": material("splitter", reflectance=share)}, [floor],
              [beam(-1.5 * d, d, radius=0.05)], depth=2)  # fmt: skip
    arriving, leaving = s[s[:, 3] == 0.0], s[s[:, 1] == 0.0]
    assert len(arriving) == 20_000
    reflected, passed = leaving[leaving[:, 3] > 0.0], leaving[leaving[:, 3] < 0.0]
    assert flux(reflected).sum() + flux(passed).sum() == pytest.approx(
        flux(arriving).sum(), rel=1e-5
    )
    assert flux(reflected).sum() == pytest.approx(share * flux(arriving).sum(), rel=0.03, abs=1e-9)
    assert np.allclose(headings(reflected), [d[0], -d[1]], atol=1e-6)
    assert np.allclose(headings(passed), d, atol=1e-6)


@pytest.mark.parametrize("kind", ["mirror", "splitter", "diffuse"])
@pytest.mark.parametrize("nm", [450.0, 550.0, 650.0])
@pytest.mark.parametrize("sampling", ["standard", "weighted"])
def test_a_coloured_surface_returns_each_wavelength_by_its_reflectance_and_its_colour(
    kind, nm, sampling
):
    brick, share = [0.7, 0.25, 0.15], 0.8
    floor = {"type": "segment", "a": [-2.0, 0.0], "b": [2.0, 0.0], "material_id": "wall"}
    s = paths({"wall": material(kind, reflectance=share, color=brick)}, [floor],
              [beam((0.0, 1.0), (0, -1), radius=0.05, nm=nm)], depth=2, sampling=sampling)  # fmt: skip
    arriving, returned = s[s[:, 3] == 0.0], s[(s[:, 1] == 0.0) & (s[:, 3] > 0.0)]
    assert len(arriving) == 20_000
    expected = share * _lpt2d.color_response(brick, nm)
    assert flux(returned).sum() == pytest.approx(expected * flux(arriving).sum(), rel=0.03)


@pytest.mark.parametrize("kind", ["mirror", "diffuse"])
@pytest.mark.parametrize("reflectance", [0.0, 0.00025, 0.1, 0.25, 0.5, 1.0])
def test_weighted_absorption_preserves_energy_even_for_rare_paths(kind, reflectance):
    wall = {"type": "segment", "a": [-1, 0], "b": [1, 0], "material_id": "wall"}
    rays = 65536
    s = paths(
        {"wall": material(kind, reflectance=reflectance)},
        [wall],
        [beam((0, 1), (0, -1), radius=0.1)],
        rays=rays,
        depth=2,
        sampling="weighted",
    )
    arriving, returned = s[s[:, 3] == 0], s[s[:, 1] == 0]
    assert len(arriving) == rays
    # One Sobol stratum per ray at the first event. At most one stratum
    # crosses the boundary between reflection and absorption.
    weight = max(0.25, reflectance)
    assert len(returned) == pytest.approx(rays * reflectance / weight, abs=1)
    assert flux(returned).sum() / flux(arriving).sum() == pytest.approx(reflectance, abs=1 / rays)


@pytest.mark.parametrize(
    "spectrum",
    [
        {"type": "range", "wavelength_min": 380, "wavelength_max": 780},
        {"type": "range", "wavelength_min": 590, "wavelength_max": 615},
        {"type": "color", "color": [0.1, 0.45, 0.85]},
        {"type": "blackbody", "temperature": 2200.0},
        {"type": "blackbody", "temperature": 12000.0},
    ],
)
def test_weighted_spectrum_after_a_filter_matches_wavelength_integration(spectrum):
    """A coloured reflector forces the tracer to use the sampled wavelengths."""
    lamp = beam((0, 1), (0, -1), radius=0.1) | {"spectrum": spectrum}
    wall = {"type": "segment", "a": [-1, 0], "b": [1, 0], "material_id": "wall"}
    colour = [0.82, 0.48, 0.32]
    rays = 65536
    s = paths(
        {"wall": material("mirror", color=colour)},
        [wall],
        [lamp],
        rays=rays,
        depth=2,
        sampling="weighted",
    )
    reflected = s[s[:, 1] == 0, 4:7].sum(axis=0) / rays
    rgb = np.array(_lpt2d.wxyz_to_rgb()).reshape(3, 3) @ reflected

    lo, hi = spectrum.get("wavelength_min", 380), spectrum.get("wavelength_max", 780)
    nm = lo + (hi - lo) * (np.arange(6400) + 0.5) / 6400
    light = np.array([_lpt2d.wavelength_to_rgb(float(w)) for w in nm])
    response = np.array([_lpt2d.color_response(colour, float(w)) for w in nm])
    if "temperature" in spectrum:
        power = 1.0 / (nm**5 * np.expm1(1.438776877e7 / (nm * spectrum["temperature"])))
        response *= power / power.mean()
    if "color" in spectrum:
        response *= [_lpt2d.color_response(spectrum["color"], float(w)) for w in nm]
    expected = (response[:, None] * light).mean(axis=0)
    assert rgb == pytest.approx(expected, abs=1e-4)


@pytest.mark.parametrize("reflectance", [0.2, 0.5, 0.8, 1.0])
def test_weighted_repeated_reflections_follow_the_geometric_series(reflectance):
    """A ray travels half a unit to the first plate, then one per reflection."""
    plates = [
        {"type": "segment", "a": [-1, y], "b": [1, y], "material_id": "plate"} for y in (-0.5, 0.5)
    ]
    depth = 9
    s = paths(
        {"plate": material("mirror", reflectance=reflectance)},
        plates,
        [beam((0, 0), (0, -1), radius=0.1)],
        rays=65536,
        depth=depth,
        sampling="weighted",
    )
    expected = 0.5 + sum(reflectance**i for i in range(1, depth))
    emitted = flux(s[s[:, 1] == 0]).sum()
    assert np.dot(flux(s), length(s)) / emitted == pytest.approx(expected, rel=0.01)


def test_weighted_diffuse_scattering_stratifies_the_cosine_law():
    """A plane reflects into a half circle with uniform sine and no preferred side."""
    floor = {"type": "segment", "a": [-1, 0], "b": [1, 0], "material_id": "wall"}
    rays = 65536
    s = paths(
        {"wall": material("diffuse", reflectance=1.0)},
        [floor],
        [beam((0, 1), (0, -1), radius=0.1)],
        rays=rays,
        depth=2,
        sampling="weighted",
    )
    outgoing = headings(s[s[:, 1] == 0])
    assert len(outgoing) == rays
    assert np.all(outgoing[:, 1] > 0.0)
    # Each dyadic stratum receives one ray, up to float rounding of its heading.
    centres = (np.arange(rays) + 0.5) * 2 / rays - 1
    assert np.max(np.abs(np.sort(outgoing[:, 0]) - centres)) < 1 / rays + 1e-6


def test_splitting_after_a_diffuse_bounce_samples_a_fresh_event():
    # The first reflection travels downwards from a point. Only a narrow
    # range of directions reaches the beam splitter below the view.
    # Reusing the Sobol coordinate of that direction for a sibling's
    # decision, even with a new scramble, can give 75/25 instead of 50/50.
    def strip(name, y, a, b):
        return {"type": "segment", "a": [a, y], "b": [b, y], "material_id": name}

    shot = json_shot(
        {"wall": material("diffuse", reflectance=0.9), "half": material("splitter")},
        [strip("wall", -0.9, -0.08, 0.08), strip("half", -1.4, 0.25, 0.35)],
        [beam((0, -1.2), (0, 1))],
        bounds=(-1.5, -0.84375, 1.5, 0.84375),
        size=(320, 180),
        depth=3,
    )
    plan = plan_ears(shot)
    assert plan.splits > 0
    paths = trace(shot, 16_384, sampling=plan)
    incident = paths[np.isclose(paths[:, 1], -1.2)]
    outgoing = paths[np.isclose(paths[:, 1], -1.4)]
    power = flux(outgoing)
    # For cosine scattering the tangent component is uniform on [-1, 1].
    fraction = (0.35 / math.hypot(0.35, 0.5) - 0.25 / math.hypot(0.25, 0.5)) / 2
    assert power.sum() / flux(incident).sum() == pytest.approx(0.9 * fraction, rel=0.002)
    reflected = headings(outgoing)[:, 1] > 0
    assert power[reflected].sum() / power.sum() == pytest.approx(0.5, abs=0.005)


# What the makers' data sheets give for a few of the glasses a material can be by name: the
# index at the d line, the Abbe number (index - 1) / (n_F - n_C), and for N-BK7 the index at
# the mercury h and g lines and the helium r line.
SHEETS = {
    "N-BK7": (1.51680, 64.17),
    "N-BAK4": (1.56883, 55.98),
    "F2": (1.62004, 36.37),
    "SF10": (1.72825, 28.41),
    "N-SF11": (1.78472, 25.68),
    "fused silica": (1.45846, 67.82),
    "fluorite": (1.43384, 95.0),
    "diamond": (2.4175, 55.3),
    "water": (1.3334, 55.76),
}
BK7_LINES = {404.6561: 1.53024, 435.8343: 1.52668, 706.5188: 1.51289}


@pytest.mark.parametrize("name", list(SHEETS))
def test_a_named_glass_has_the_index_and_dispersion_of_its_data_sheet(name):
    ior, abbe = SHEETS[name]
    m = _lpt2d.Material(kind="glass", glass=name)
    assert m.index(D_LINE) == pytest.approx(ior, abs=2e-5)
    assert (m.index(D_LINE) - 1.0) / (m.index(F_LINE) - m.index(C_LINE)) == pytest.approx(
        abbe, abs=0.02
    )
    # Its two numbers are those, for whoever reads them.
    assert m.ior == pytest.approx(m.index(D_LINE), abs=1e-6)
    assert m.dispersion == pytest.approx(m.index(F_LINE) - m.index(C_LINE), abs=1e-6)


def test_a_named_glass_follows_its_maker_between_the_lines_too():
    """A glass known by two numbers is a line through them in 1 / wavelength^2; a real one
    climbs faster towards the violet, by 0.008 for a dense flint at 380 nm."""
    bk7 = _lpt2d.Material(kind="glass", glass="N-BK7")
    for nm, n in BK7_LINES.items():
        assert bk7.index(nm) == pytest.approx(n, abs=1e-5)
    flint = _lpt2d.Material(kind="glass", glass="SF10")
    assert flint.index(380.0) - index(flint.ior, flint.dispersion, 380.0) == pytest.approx(
        0.0081, abs=3e-4
    )


def named(name: str) -> dict:
    """A glass of the catalogue as authored JSON: its name in place of its two numbers."""
    m = material("glass", glass=name)
    del m["ior"], m["dispersion"]
    return m


@pytest.mark.parametrize("nm", [400.0, 550.0, 700.0])
@pytest.mark.parametrize("incidence", [0.0, 0.5, 1.2])
@pytest.mark.parametrize("which", ["two numbers", "N-SF11", "water"])
def test_refraction_follows_snell_with_dispersion(nm, incidence, which):
    ior, dispersion = 1.52, 0.02
    if which == "two numbers":
        medium, n = glass(ior, dispersion=dispersion), index(ior, dispersion, nm)
    else:
        medium, n = named(which), _lpt2d.Material(kind="glass", glass=which).index(nm)
    d = downwards(incidence)  # onto the top of the block
    origin = np.array([0.0, 0.0]) - 0.8 * d
    s = paths({"glass": medium}, [box(-1.5, -1.0, 1.5, 0.0)],
              [beam(origin, d, radius=0.05, nm=nm)], depth=2)  # fmt: skip
    inside = starting_on(s, lambda x, y: y)
    inside = inside[headings(inside)[:, 1] < 0.0]
    assert len(inside) > 15_000
    expected = refract(d, (0.0, 1.0), 1.0 / n)
    assert np.abs(headings(inside) - expected).max() < 2e-6


@pytest.mark.parametrize(
    "lines",
    [
        [(486.1, 0.0, 1.0), (589.3, 0.0, 2.0)],
        [(550.0, 40.0, 1.0)],
        [(480.0, 20.0, 1.0), (600.0, 50.0, 3.0)],
    ],
)
@pytest.mark.parametrize("sampling", ["standard", "weighted"])
def test_a_light_of_lines_sends_each_line_by_its_share_as_a_bell_of_its_width(lines, sampling):
    """The wavelengths of its rays, read off the angle each is refracted to by a glass whose
    index is known at every wavelength."""
    ior, dispersion, incidence = 1.6, 0.05, 0.9
    d = downwards(incidence)
    lamp = beam(np.array([0.0, 0.0]) - 0.8 * d, d, radius=0.05)
    lamp["spectrum"] = {"type": "lines", "lines": [list(line) for line in lines]}
    s = paths({"glass": glass(ior, dispersion=dispersion)}, [box(-1.5, -1.0, 1.5, 0.0)], [lamp],
              rays=60_000, depth=2, sampling=sampling)  # fmt: skip
    inside = starting_on(s, lambda x, y: y)
    inside = inside[headings(inside)[:, 1] < 0.0]
    assert len(inside) > 40_000
    n = math.sin(incidence) / headings(inside)[:, 0].astype(np.float64)
    nm = ((n - ior) * (F_LINE**-2 - C_LINE**-2) / dispersion + D_LINE**-2) ** -0.5
    # A ray goes on into the glass with one of its wavelengths, carrying what all of them
    # brought across: so what the pieces carry, added up wavelength by wavelength, is what
    # the lamp emits there, times what crosses the surface, times how bright it looks.
    to_wxyz = np.linalg.inv(np.array(_lpt2d.wxyz_to_rgb()).reshape(3, 3))
    cos_i = math.cos(incidence)

    def seen(wavelengths):
        looks = [(to_wxyz @ _lpt2d.wavelength_to_rgb(float(w))).mean() for w in wavelengths]
        crosses = [1.0 - fresnel(cos_i, 1.0, float(index(ior, dispersion, w))) for w in wavelengths]
        return np.array(looks) * np.array(crosses)

    share = np.array([line[2] for line in lines]) / sum(line[2] for line in lines)
    centre = np.array([line[0] for line in lines])
    sigma = np.array([line[1] for line in lines]) / (2.0 * math.sqrt(2.0 * math.log(2.0)))
    carried = flux(inside).astype(np.float64)
    if not sigma.any():
        nearest = np.abs(nm[:, None] - centre).argmin(axis=1)
        assert np.abs(nm - centre[nearest]).max() < 0.02
        expected = share * seen(centre)
        for k in range(len(lines)):
            assert carried[nearest == k].sum() / 60_000 == pytest.approx(expected[k], rel=0.02)
        return
    grid = np.arange(380.0, 780.0, 0.1)
    emitted = sum(
        a * np.exp(-0.5 * ((grid - c) / w) ** 2) / w for a, c, w in zip(share, centre, sigma)
    )
    expected = emitted * seen(grid)
    expected /= expected.sum()
    mean = (expected * grid).sum()
    measured = (carried * nm).sum() / carried.sum()
    assert measured == pytest.approx(mean, abs=0.6)
    assert math.sqrt((carried * (nm - measured) ** 2).sum() / carried.sum()) == pytest.approx(
        math.sqrt((expected * (grid - mean) ** 2).sum()), rel=0.03
    )


@pytest.mark.parametrize("nm", [420.0, 550.0, 680.0])
def test_prism_at_minimum_deviation(nm):
    """An equilateral prism crossed symmetrically deviates by 2 asin(n sin(A/2)) - A."""
    ior, dispersion, apex = 1.54, 0.03, math.radians(60.0)
    n = index(ior, dispersion, nm)
    deviation = 2.0 * math.asin(n * math.sin(apex / 2.0)) - apex
    side = 0.8
    top = (0.0, side * math.sqrt(3.0) / 3.0)
    left = (-side / 2.0, -side * math.sqrt(3.0) / 6.0)
    right = (side / 2.0, -side * math.sqrt(3.0) / 6.0)
    # Symmetric passage: the ray is horizontal inside, so it arrives rising by half the deviation.
    d = unit(deviation / 2.0)
    aim = np.array([(left[0] + top[0]) / 2.0, (left[1] + top[1]) / 2.0])
    s = paths({"glass": glass(ior, dispersion=dispersion)}, [polygon([left, right, top])],
              [beam(aim - 0.9 * d, d, radius=0.02, nm=nm)], depth=3)  # fmt: skip
    out = s[(s[:, 0] > 0.05) & (headings(s)[:, 0] > 0.5) & (length(s) > 1.0)]
    assert len(out) > 15_000
    angle = np.arctan2(headings(out)[:, 1], headings(out)[:, 0])
    assert np.abs(angle + deviation / 2.0).max() < 5e-6


# ── Energy ──────────────────────────────────────────────────────────────


@pytest.mark.parametrize("incidence", [0.0, 0.8, 1.3])
def test_reflected_share_follows_fresnel(incidence):
    n = 1.5
    d = downwards(incidence)
    rays = 200_000
    s = paths({"glass": glass(n)}, [box(-1.5, -1.0, 1.5, 0.0)],
              [beam(np.array([0.0, 0.0]) - 0.8 * d, d, radius=0.05)], rays=rays, depth=2)  # fmt: skip
    second = continuing(s, s[length(s) < 50.0])
    up = headings(second)[:, 1] > 0.0
    assert len(second) == rays  # every ray is either reflected or refracted
    reflectance = fresnel(math.cos(incidence), 1.0, n)
    assert up.mean() == pytest.approx(reflectance, abs=4.0 * math.sqrt(reflectance / rays) + 1e-4)
    assert flux(second) == pytest.approx(flux(s).max(), rel=1e-5)  # and carries all of its light


def test_slab_transmits_and_reflects_all_of_the_light():
    """With every internal bounce counted, a clear slab passes (1 - R) / (1 + R) and returns the rest."""
    n = 1.5
    rays = 200_000
    s = paths({"glass": glass(n)}, [box(-0.2, -1.0, 0.2, 1.0)], [beam((-1.0, 0.0), (1, 0), radius=0.05)],
              rays=rays, depth=64)  # fmt: skip
    leaving = s[length(s) > 50.0]  # followed until far outside the scene
    forward = flux(leaving[headings(leaving)[:, 0] > 0.0]).sum() / rays
    back = flux(leaving[headings(leaving)[:, 0] < 0.0]).sum() / rays
    white = flux(s).max()
    r = fresnel(1.0, 1.0, n)
    assert forward / white == pytest.approx((1.0 - r) / (1.0 + r), abs=3e-3)
    assert back / white == pytest.approx(2.0 * r / (1.0 + r), abs=3e-3)
    assert (forward + back) / white == pytest.approx(1.0, abs=2e-3)


@pytest.mark.parametrize("offset", [-0.03, 0.03])
def test_total_internal_reflection_starts_at_the_critical_angle(offset):
    n = 1.5
    incidence = math.asin(1.0 / n) + offset
    d = unit(math.pi / 2.0 - incidence)  # upwards onto the top of the block, from inside it
    rays = 50_000
    s = paths({"glass": glass(n)}, [box(-2.0, -1.5, 2.0, 0.0)],
              [beam(np.array([0.0, 0.0]) - 0.7 * d, d, radius=0.02)], rays=rays, depth=2)  # fmt: skip
    second = starting_on(s, lambda x, y: y)
    escaped = second[headings(second)[:, 1] > 0.0]
    assert len(second) == rays
    if offset > 0.0:
        assert len(escaped) == 0
    else:
        reflectance = fresnel(math.cos(incidence), n, 1.0)
        assert len(escaped) / rays == pytest.approx(1.0 - reflectance, abs=0.01)
        assert np.abs(headings(escaped) - refract(d, (0.0, -1.0), n)).max() < 2e-5


@pytest.mark.parametrize("regions", [32, 33, 65, 993, 1024])
def test_nested_glass_at_region_word_boundaries(regions):
    """The beam sees air, the host, the insert, the host again and air again."""
    # Smaller circles away from the beam put the insert and host in the
    # last two bits used, including the first and last word boundaries.
    shapes = [
        circle((0.08 * (i % 32 - 16), 1.5 + 0.08 * (i // 32)), 0.02) for i in range(regions - 2)
    ]
    shapes.extend(
        [
            circle((0.0, 0.0), 1.0),
            {
                "type": "ellipse",
                "center": [0.0, 0.0],
                "semi_a": 0.5,
                "semi_b": 0.3,
                "rotation": 0.0,
                "material_id": "insert",
            },
        ]
    )
    # Total optical depth 1.2 keeps every path above the roulette threshold.
    rays = 64
    s = paths(
        {"glass": glass(1.0, absorption=0.4), "insert": glass(1.0, absorption=0.8)},
        shapes,
        [beam((-1.5, 0.0), (1, 0))],
        rays=rays,
        depth=5,
    )
    for x, loss in [(-1.5, 0.0), (-1.0, 0.2), (-0.5, 0.8), (0.5, 0.2), (1.0, 0.0)]:
        pieces = s[np.isclose(s[:, 0], x, atol=1e-5)]
        assert len(pieces) == rays
        fade = pieces[:, 7:10].sum(axis=1) / pieces[:, 4:7].sum(axis=1)
        assert fade == pytest.approx(math.exp(-loss), rel=1e-5)


@pytest.mark.parametrize("absorption", [0.5, 3.0])
def test_absorption_is_exponential_in_the_distance(absorption):
    s = paths({"glass": glass(1.5, absorption=absorption)}, [box(-0.4, -1.0, 0.4, 1.0)],
              [beam((-1.0, 0.0), (1, 0), radius=0.05)], depth=2)  # fmt: skip
    inside = starting_on(s, lambda x, y: x + 0.4)
    inside = inside[headings(inside)[:, 0] > 0.0]
    assert length(inside) == pytest.approx(0.8, abs=1e-6)
    assert inside[:, 7:10] / inside[:, 4:7] == pytest.approx(math.exp(-absorption * 0.8), rel=1e-5)


@pytest.mark.parametrize("nm", [420.0, 480.0, 550.0, 620.0, 700.0])
def test_coloured_glass_dims_light_and_gives_it_its_colour_over_one_absorption_length(nm):
    """Each wavelength is left with (colour(wavelength) / e) ** (absorption * distance)."""
    amber, absorption = [1.0, 0.55, 0.1], 1.5
    colour = _lpt2d.color_response(amber, nm) / math.e
    amber = glass(1.0, absorption=absorption, color=amber)
    s = paths(
        {"glass": amber},
        [box(-0.6, -1.0, 0.6, 1.0)],
        [beam((-1.0, 0.0), (1, 0), radius=0.05, nm=nm)],
        depth=2,
    )
    inside = starting_on(s, lambda x, y: x + 0.6)
    assert len(inside) == 20_000
    assert inside[:, 7:10].sum(axis=1) / inside[:, 4:7].sum(axis=1) == pytest.approx(
        colour ** (absorption * 1.2), rel=1e-4
    )


# ── Lenses ──────────────────────────────────────────────────────────────


def paraxial_focus(s) -> float:
    """Where rays leaving a lens meet its axis, y = 0, in the limit of rays close to it.

    A ray at height h meets the axis short of the focus by an amount that
    grows as h squared, so the crossings are fitted with a line in h squared
    and read at zero.
    """
    d = headings(s)
    crossing = s[:, 0] - s[:, 1] * d[:, 0] / d[:, 1]
    slope, focus = np.polyfit(s[:, 1] ** 2, crossing, 1)
    assert np.abs(crossing - (focus + slope * s[:, 1] ** 2)).max() < 2e-3 * abs(focus)
    return focus


def lens_shapes(kind: str, radius: float) -> list:
    if kind == "circle":
        return [circle((0.0, 0.0), radius)]
    if kind == "ellipse":
        return [{"type": "ellipse", "center": [0.0, 0.0], "semi_a": radius, "semi_b": radius, "rotation": 0.4,
                 "material_id": "glass"}]  # fmt: skip
    assert kind == "arcs"  # a path of two half circles
    return [arcs(((0.0, 0.0), radius, 0.3, math.pi), ((0.0, 0.0), radius, 0.3 + math.pi, math.pi))]


@pytest.mark.parametrize("kind", ["circle", "ellipse", "arcs"])
@pytest.mark.parametrize("n", [1.3, 1.5, 1.8])
def test_ball_lens_focal_length(kind, n):
    """Rays near the axis of a ball of radius R meet at n R / (2 (n - 1)) from its centre."""
    radius = 0.4
    s = paths(
        {"glass": glass(n)},
        lens_shapes(kind, radius),
        [beam((-1.5, 0.0), (1, 0), radius=0.04)],
        depth=3,
    )
    out = s[
        (s[:, 0] > 0.0) & (headings(s)[:, 0] > 0.9) & (length(s) > 1.0) & (np.abs(s[:, 1]) > 5e-4)
    ]
    assert len(out) > 10_000
    assert paraxial_focus(out) == pytest.approx(n * radius / (2.0 * (n - 1.0)), rel=1e-4)


def test_thick_biconvex_lens_focal_length():
    """The lensmaker's equation for a thick lens, with the back focus measured from its last surface."""
    n, r1, r2, thickness = 1.5, 0.6, 0.45, 0.2
    lens = arcs(
        ((-thickness / 2 + r1, 0.0), r1, math.pi - 0.4, 0.8),
        ((thickness / 2 - r2, 0.0), r2, -0.4, 0.8),
    )
    s = paths({"glass": glass(n)}, [lens], [beam((-1.5, 0.0), (1, 0), radius=0.04)], depth=3)
    out = s[(s[:, 0] > 0.0) & (length(s) > 1.0) & (np.abs(s[:, 1]) > 2e-3)]
    assert len(out) > 10_000
    power = (n - 1.0) * (1.0 / r1 + 1.0 / r2 - (n - 1.0) * thickness / (n * r1 * r2))
    back_focus = (1.0 - (n - 1.0) * thickness / (n * r1)) / power
    assert paraxial_focus(out) - thickness / 2 == pytest.approx(back_focus, rel=1e-4)


@pytest.mark.parametrize(
    ("lens", "last_surface", "back_focus"),
    [
        (lambda: biconvex_lens((0.0, 0.0), 0.4, 0.2, 0.6, 0.45, "glass"), 0.1,
         lambda n: (1.0 - (n - 1.0) * 0.2 / (n * 0.6))
         / ((n - 1.0) * (1.0 / 0.6 + 1.0 / 0.45 - (n - 1.0) * 0.2 / (n * 0.6 * 0.45)))),
        # Flat face first: the curved one does all the bending, from inside the glass.
        (lambda: plano_convex_lens((0.0, 0.0), 0.4, 0.1, 0.5, "glass"), 0.05, lambda n: 0.5 / (n - 1.0)),
        # Curved face first: the focus is nearer by the thickness as seen through the glass.
        (lambda: plano_convex_lens((0.0, 0.0), 0.4, 0.1, 0.5, "glass", curved_side="left"), 0.05,
         lambda n: 0.5 / (n - 1.0) - 0.1 / n),
        (lambda: hemispherical_lens((0.0, 0.0), 0.4, "glass"), 0.2, lambda n: 0.4 / (n - 1.0)),
    ],
    ids=["biconvex", "plano_convex", "convex_plano", "hemisphere"],
)  # fmt: skip
def test_lenses_from_the_builders_focus_where_the_lensmaker_says(lens, last_surface, back_focus):
    """The lenses of `anim.builders` are single closed polygons whose faces are smooth corners;
    a beam along the axis meets it at the thick lens's back focus, measured from the last face."""
    n = 1.5
    body = lens()
    shape = polygon(body.vertices)
    s = paths({"glass": glass(n)}, [shape], [beam((-1.5, 0.0), (1, 0), radius=0.04)], depth=3)
    out = s[(s[:, 0] > 0.0) & (length(s) > 1.0) & (np.abs(s[:, 1]) > 2e-3)]
    assert len(out) > 10_000
    assert paraxial_focus(out) - last_surface == pytest.approx(back_focus(n), rel=1e-4)


@pytest.mark.parametrize("kind", ["absorber", "diffuse", "mirror"])
def test_an_opaque_surface_inside_glass_is_what_it_is_in_air(kind):
    """A plate inside glass, met beyond the glass's critical angle: nothing about the plate
    reflects totally. An absorber returns nothing, the others the share they return anywhere."""
    plate = {"type": "segment", "a": [-0.5, 0.0], "b": [0.5, 0.0], "material_id": "plate"}
    lamp = beam(
        (-0.3, 0.1), (math.cos(0.3), -math.sin(0.3)), radius=0.01
    )  # 73 degrees from the normal

    def returned(inside_glass: bool) -> float:
        shapes = [plate] + ([circle((0.0, 0.0), 0.9)] if inside_glass else [])
        fields = {} if kind == "absorber" else {"reflectance": 0.5}
        s = paths({"glass": glass(1.5), "plate": material(kind, **fields)}, shapes, [lamp], depth=2)
        first = s[s[:, 3] == 0.0]
        assert len(first) == 20_000
        return len(continuing(s, first)) / len(first)

    expected = 0.0 if kind == "absorber" else 0.5
    assert returned(False) == pytest.approx(expected, abs=0.012)
    assert returned(True) == pytest.approx(expected, abs=0.012)


# ── Surfaces that are not the glass's own ───────────────────────────────


def coated(shape: dict, surface: str) -> dict:
    return shape | {"surface_id": surface}


def in_order(s):
    """The pieces come in no fixed order."""
    return s[np.lexsort(s.T)]


def test_a_surface_of_glass_gives_its_roughness_and_nothing_else():
    """Bodies in, over and beside one another, coloured, dispersive and rough, are met ray for ray
    alike when their surface is another glass, of the same roughness."""
    fields = {"dispersion": 0.03, "absorption": 1.0, "color": [1.0, 0.5, 0.2]}
    body, other = glass(1.7, **fields), glass(1.3, absorption=0.4)
    long = [(0.9 + 0.3 * math.cos(a), 0.3 * math.sin(a)) for a in np.linspace(0.0, 6.2, 40)]
    shapes = [
        circle((0.0, 0.0), 0.6, "other"),
        polygon([(-0.3, -0.2), (0.3, -0.2), (0.2, 0.3)], "body", corner_radius=0.05),
        {"type": "ellipse", "center": [-0.6, 0.0], "semi_a": 0.4, "semi_b": 0.2, "rotation": 0.4,
         "material_id": "body"},
        polygon(long, "body"),  # tried in runs
    ]  # fmt: skip
    lamp = [beam((-1.8, 0.05), (1.0, 0.0), radius=0.3)]
    rough = {"body": body | {"roughness": 0.2}, "other": other | {"roughness": 0.2}}
    clear = {"body": body, "other": other}
    frost = {
        "frost": glass(2.4, roughness=0.2, dispersion=0.05, absorption=3.0, color=[0.1, 1.0, 0.1])
    }
    plain = in_order(paths(rough, shapes, lamp))
    over = in_order(paths(clear | frost, [coated(s, "frost") for s in shapes], lamp))
    assert len(plain) > 100_000
    np.testing.assert_array_equal(plain, over)


def test_half_silvered_glass_reflects_its_share_and_bends_and_absorbs_the_rest():
    share, absorption, incidence = 0.3, 2.0, 0.7
    d = downwards(incidence)
    s = paths(
        {"glass": glass(1.5, absorption=absorption), "half": material("splitter", reflectance=share)},
        [coated(box(-1.9, -0.2, 1.9, 0.2), "half")], [beam((0.0, 0.2) - 0.5 * d, d)], depth=3)  # fmt: skip
    met = starting_on(s, lambda x, y: np.hypot(x, y - 0.2), 1e-5)
    assert len(met) == 20_000
    up = headings(met)[:, 1] > 0.0
    assert up.mean() == pytest.approx(share, abs=0.012)
    assert headings(met)[up] == pytest.approx(np.tile([d[0], -d[1]], (up.sum(), 1)), abs=1e-5)
    bent = refract(d, (0.0, 1.0), 1.0 / 1.5)
    inside = met[~up]
    assert headings(inside) == pytest.approx(np.tile(bent, (len(inside), 1)), abs=1e-5)
    fade = inside[:, 7:10] / inside[:, 4:7]
    assert fade == pytest.approx(math.exp(-absorption * 0.4 / -bent[1]), rel=1e-5)
    # The far side does the same from within: a share stays, the rest goes on as it came.
    far = starting_on(s, lambda x, y: y + 0.2, 1e-5)
    back = headings(far)[:, 1] > 0.0
    assert back.mean() == pytest.approx(share, abs=0.015)
    assert headings(far)[~back] == pytest.approx(np.tile(d, ((~back).sum(), 1)), abs=1e-5)


def test_white_light_that_enters_through_a_silvered_surface_is_spread_by_the_glass():
    """The surface treats every wavelength alike and the glass behind it does not: light is bent
    by the index at its own wavelength from the first, as through the glass's own surface."""
    incidence, block = 1.0, box(-1.9, -0.6, 1.9, 0.0)

    def sines(shape: dict) -> np.ndarray:
        s = paths({"glass": glass(1.5, dispersion=0.04), "half": material("splitter")}, [shape],
                  [beam(-0.5 * downwards(incidence), downwards(incidence))], depth=2)  # fmt: skip
        return np.sort(headings(s[(np.abs(s[:, 1]) < 1e-6) & (s[:, 3] < -0.1)])[:, 0])

    own, through_silver = sines(block), sines(coated(block, "half"))
    assert len(own) > 17_000 and len(through_silver) > 9_000
    violet, red = (math.sin(incidence) / index(1.5, 0.04, nm) for nm in (380.0, 780.0))
    assert through_silver.min() > violet - 1e-5 and through_silver.max() < red + 1e-5
    # As many up to every angle, within what chance leaves between two such samples.
    share = np.searchsorted(own, through_silver) / len(own)
    assert np.abs(share - np.arange(len(share)) / len(share)).max() < 0.025


@pytest.mark.parametrize("kind", ["absorber", "diffuse", "mirror"])
@pytest.mark.parametrize("side", ["outside", "inside"])
def test_an_opaque_side_of_a_block_is_what_it_is_alone_from_either_side(kind, side):
    """Silver, paint and black, met at 73 degrees from the normal: beyond the critical angle
    from within, where the glass by itself would return all of it."""
    down = 1.0 if side == "inside" else -1.0
    way = (math.cos(0.3), down * math.sin(0.3))
    block = box(-1.5, -0.6, 1.5, 0.0)
    block["vertices"][2] += [0.0, "plate"]  # the edge that sets out from the third vertex: the top
    fields = {} if kind == "absorber" else {"reflectance": 0.5}
    s = paths({"glass": glass(1.5), "plate": material(kind, **fields)}, [block],
              [beam((-0.3, -0.1 * down), way, radius=0.01)], depth=2)  # fmt: skip
    first = s[s[:, 3] == 0.0]
    after = s[s[:, 1] == 0.0]
    assert len(first) == 20_000
    assert (headings(after)[:, 1] * down < 0.0).all()  # none on the other side
    returned = 0.0 if kind == "absorber" else 0.5
    assert len(after) / len(first) == pytest.approx(returned, abs=0.012)
    if kind == "mirror":
        assert headings(after) == pytest.approx(
            np.tile([way[0], -way[1]], (len(after), 1)), abs=1e-5
        )


def smoothstep(x):
    return x * x * (3.0 - 2.0 * x)


# Glass that light goes straight into and out of: what it returns is what its surface returns.
UNSEEN = _lpt2d.Material(kind="glass", ior=1.0, absorption=1e-6)


def cornered(angle: float, radius: float, before: str, after: str, clockwise: bool):
    """A triangle with one rounded corner of `angle`, the edges on either side of it with surfaces
    of their own; and of its arc the centre and the directions from there to its two ends."""
    a, b = unit(-math.pi / 2 - angle / 2), unit(-math.pi / 2 + angle / 2)
    top = np.array([0.0, 0.5])
    # Counter-clockwise: up the right side to the corner, down the left one.
    vertices = [[*(top + 0.9 * b), 0.0, before], [*top, radius, after], [*(top + 0.9 * a)]]
    if clockwise:  # each edge now sets out from its other end
        vertices = [[*(top + 0.9 * a), 0.0, after], [*top, radius, before], [*(top + 0.9 * b)]]
    path = _lpt2d.Path(
        id="block", vertices=[tuple(v) for v in vertices], closed=True, material_id="body"
    )
    centre = top - np.array([0.0, radius / math.sin(angle / 2)])
    return path, centre, (np.pi - angle) / 2


def along_the_corner(s, centre, half, placed=None):
    """How far along the arc each piece starts, as a share of its turn, before the group moved
    it, and whether it goes inside from there; of those that start on the arc."""
    p, d = start(s), headings(s)
    if placed is not None:
        scale, (c, r) = np.array(placed.scale), (math.cos(placed.rotate), math.sin(placed.rotate))
        back = np.array([[c, -r], [r, c]])  # row vectors: turned back, then unstretched
        p, d = (p - placed.translate) @ back / scale, d @ back / scale
    off = p - centre
    share = (np.arctan2(-off[:, 0], off[:, 1]) + half) / (2.0 * half)
    on = (share > 0.0) & (share < 1.0) & (np.hypot(*off.T) > 1e-3)
    inwards = np.hypot(*(off + 1e-3 * d).T) < np.hypot(*off.T)
    return share[on], inwards[on], on


@pytest.mark.parametrize("angle", [math.pi / 2, 0.5, 2.5])
@pytest.mark.parametrize("clockwise", [False, True])
@pytest.mark.parametrize("scale", [(1.0, 1.0), (-1.0, 1.0), (1.3, -0.6)])
def test_round_a_corner_one_surface_gives_way_to_the_other(angle, clockwise, scale):
    """A mirrored edge and a clear one: from the middle of the corner's circle, the share of the
    rays the corner sends back falls as 1 - smoothstep of the turn along it. It starts at all of
    them and ends at none, whichever way the path is written, in a mirrored group too, and one
    stretched has at each point what was there before."""
    path, centre, half = cornered(angle, 0.1, "silver", "", clockwise)
    placed = Transform2D(translate=(0.1, -0.05), rotate=0.4, scale=scale)
    group = Group(id="g", transform=placed, shapes=[path],
                  lights=[PointLight(id="lamp", position=centre.tolist())])  # fmt: skip
    shot = make_shot(materials={"body": UNSEEN, "silver": mirror(1.0)}, groups=[group], bounces=2)
    share, inwards, _ = along_the_corner(trace(shot, 300_000), centre, half, placed)
    bins = np.linspace(0.0, 1.0, 13)
    count, _ = np.histogram(share, bins)
    returned, _ = np.histogram(share[inwards], bins)
    assert count.min() > 1000
    # The mean of smoothstep over a bin.
    whole = np.diff(bins**3 - bins**4 / 2.0) / np.diff(bins)
    assert returned / count == pytest.approx(1.0 - whole, abs=4.5 * 0.5 / math.sqrt(count.min()))
    assert inwards[share < 0.02].mean() > 0.99 and inwards[share > 0.98].mean() < 0.01


def test_a_corner_between_two_edges_of_one_surface_is_that_surface():
    path, centre, half = cornered(math.pi / 2, 0.12, "silver", "silver", False)
    shot = make_shot([path], [PointLight(id="lamp", position=centre.tolist())],
                     {"body": UNSEEN, "silver": mirror(1.0)}, bounces=2)  # fmt: skip
    share, inwards, _ = along_the_corner(trace(shot, 20_000), centre, half)
    assert len(share) > 4000 and inwards.all()


@pytest.mark.parametrize("other", ["", "also glowing"])
def test_a_shining_surface_fades_round_a_corner_as_it_gives_way(other):
    """Light per unit length along the corner, against that along the edge that shines: the share
    of that surface there is; and all of it where the other edge shines as much."""
    path, centre, half = cornered(math.pi / 2, 0.2, "glowing", other, False)
    shot = make_shot([path], materials={"body": UNSEEN, "glowing": emissive(1.0), "also glowing": emissive(1.0)},
                     bounces=1)  # fmt: skip
    s = trace(shot, 400_000)
    share, inwards, on = along_the_corner(s, centre, half)
    assert not inwards.any()
    # The straight part of the edge that shines: 0.9 long, less what the corner cuts off it.
    edge = start(s)[:, 0] > centre[0] + 0.2 * math.sin(half) + 1e-6
    level = flux(s)[edge].sum() / (0.9 - 0.2)
    bins = np.linspace(0.0, 1.0, 9)
    light, _ = np.histogram(share, bins, weights=flux(s)[on])
    whole = 1.0 - np.diff(bins**3 - bins**4 / 2.0) / np.diff(bins) if not other else np.ones(8)
    assert light / (0.2 * 2.0 * half / 8.0) / level == pytest.approx(whole, abs=0.03)


@pytest.mark.parametrize("where", ["inside", "outside"])
def test_no_ray_gets_past_where_surfaces_join(where):
    """A block whose edges are mirrors, no two in a row the same one, so that every corner goes
    from one to the other: a lamp inside keeps all its light in, and of beams aimed at the very
    points where straight edge and corner meet, all goes back."""
    size, radius = 0.5, 0.15
    corners = [
        (-size, -size, 0.0),
        (size, -size, radius),
        (size, size, "smooth"),
        (-size, size, radius),
    ]
    block = polygon([[*v, name] for v, name in zip(corners, ("one", "two") * 2)])
    materials = {"glass": glass(1.5), "one": material("mirror"), "two": material("mirror")}
    if where == "inside":
        rays, depth = 100_000, 60
        lamp = beam((0.03, 0.02), (1.0, 0.0), spread=2.0 * math.pi)
        s = paths(materials, [block], [lamp], rays=rays, depth=depth)
        assert len(s) == rays * depth
        assert np.abs(s[:, :4]).max() < size + 1e-6
        return
    for join in ((size - radius, -size), (size, -size + radius), (-size + radius, size)):
        towards = -np.array(join) / math.hypot(*join)
        s = paths(
            materials, [block], [beam(np.array(join) - towards, towards, radius=1e-5)], depth=2
        )
        assert len(s) == 40_000
        after = s[length(s) > 1.5]  # off to where nothing stops them
        assert len(after) == 20_000
        middle = start(after) + 0.05 * headings(after)
        assert (np.abs(middle).max(axis=1) > size - 1e-6).all()


class StretchedArc:
    """The curve of a smooth corner from its definition in docs/OUTLINES.md, with nothing from the
    tracer: an arc of a circle that touches two edges of length 1, with the corner's angle between
    them, stretched evenly until those are the corner's own."""

    def __init__(self, p0, vertex, p2):
        self.vertex = np.array(vertex)
        self.edges = np.array([p0, p2]) - self.vertex
        self.half = 0.5 * math.acos(
            self.edges[0] @ self.edges[1] / np.prod(np.hypot(*self.edges.T))
        )
        self.turn = math.pi - 2.0 * self.half
        c, s = math.cos(self.half), math.sin(self.half)
        self.stretch = np.linalg.inv([[-s, -c], [s, -c]]) @ self.edges  # row vectors
        self.centre, self.radius = np.array([0.0, -1.0 / c]), s / c

    def at(self, x):
        """The point after the share x of the arc's angle."""
        angle = (x - 0.5) * self.turn
        on = self.centre + self.radius * np.stack([np.sin(angle), np.cos(angle)], axis=1)
        return self.vertex + on @ self.stretch

    def share(self, points):
        off = (points - self.vertex) @ np.linalg.inv(self.stretch) - self.centre
        return 0.5 + np.arctan2(off[:, 0], off[:, 1]) / self.turn


@pytest.mark.parametrize(
    ("p0", "vertex", "p2", "back"),
    [
        ((0.0, 0.0), (0.4, 0.0), (0.5, 0.9), (-0.7, 0.7)),
        ((0.6, -0.5), (0.5, 0.6), (-0.6, 0.5), (-0.7, -0.6)),
        ((-0.8, 0.0), (0.0, 0.0), (0.2, 0.1), (-0.7, 0.7)),
    ],
)
@pytest.mark.parametrize("backwards", [False, True])
def test_a_smooth_corner_with_unequal_edges_gives_way_as_the_document_says(p0, vertex, p2, back, backwards):  # fmt: skip
    """The light a corner that glows sends out at each place, and the share one of silver returns."""
    vertices = [(*p0, 0.0, ""), (*vertex, "smooth", "coat"), (*p2, 0.0, ""), (*back, 0.0, "")]
    if backwards:
        vertices = [(*back, 0.0, ""), (*p2, 0.0, "coat"), (*vertex, "smooth", ""), (*p0, 0.0, "")]
    path = _lpt2d.Path(id="b", vertices=vertices, closed=True, material_id="body")
    curve = StretchedArc(p0, vertex, p2)

    def on_the_curve(s):
        x = curve.share(start(s))
        on = (x > 0.001) & (x < 0.999)
        on &= np.hypot(*(curve.at(x) - start(s)).T) < 2e-5
        return s[on], x[on]

    bins = np.linspace(0.0, 1.0, 11)
    glowing = {"body": UNSEEN, "coat": emissive(1.0)}
    s, x = on_the_curve(trace(make_shot([path], materials=glowing, bounces=1), 400_000))
    light, _ = np.histogram(x, bins, weights=flux(s))
    fine = np.linspace(0.0, 1.0, 1001)
    steps = np.hypot(*np.diff(curve.at(fine), axis=0).T) * smoothstep(0.5 * (fine[1:] + fine[:-1]))
    expected = steps.reshape(10, -1).sum(axis=1) / steps.sum()
    assert light / light.sum() == pytest.approx(expected, abs=0.006)

    lamp = _lpt2d.SegmentLight(id="lamp", a=[-0.9, -0.95], b=[0.95, -0.9])
    silver = {"body": UNSEEN, "coat": mirror(1.0)}
    everything = trace(make_shot([path], [lamp], silver, bounces=3), 400_000)
    s, x = on_the_curve(everything)
    arrived = dict(zip(_points(everything[:, 2:4]).tolist(), headings(everything)))
    came = np.array([arrived[p] for p in _points(s[:, 0:2]).tolist()])
    returned = np.abs(headings(s) - came).max(axis=1) > 1e-4
    count, _ = np.histogram(x, bins)
    seen = count > 1500
    assert seen.sum() >= 5
    share = np.histogram(x[returned], bins)[0][seen] / count[seen]
    expected = np.histogram(x, bins, weights=smoothstep(x))[0][seen] / count[seen]
    assert share == pytest.approx(expected, abs=0.05)


@pytest.mark.parametrize("coat", ["glow", "silver"])
def test_a_corner_that_comes_into_line_changes_nothing_at_once(coat):
    """A smooth corner of unequal edges, 1 and 9 long, bent less and less and then not at all: at
    each place the same share of the second surface, the one the curve tends to."""
    bins = np.linspace(0.0, 1.0, 11)
    middle = 0.5 * (bins[1:] + bins[:-1])
    u = middle / (0.1 + np.sqrt(0.01 + 0.8 * middle))  # x / 10 = 2 u (1 - u) / 10 + u^2
    assert (0.2 * u * (1.0 - u) + u * u) == pytest.approx(middle)
    for h in (0.02, 2e-4, 2e-6, 0.0):
        path = _lpt2d.Path(id="b", vertices=[(-0.5, 0.0), (-0.4, 0.0, "smooth", "coat"), (0.5, h * 0.1), (0.0, 0.5)],
                           closed=True, material_id="body")  # fmt: skip
        lamps = [] if coat == "glow" else [ProjectorLight(id="lamp", position=[0.0, -0.5], direction=[0.0, 1.0],
                                                          source_radius=0.5, spread=0.0)]  # fmt: skip
        shot = make_shot([path], lamps, {"body": UNSEEN, "coat": emissive(1.0) if coat == "glow" else mirror(1.0)},
                         bounces=1 if coat == "glow" else 2)  # fmt: skip
        s = trace(shot, 200_000)
        s = s[np.abs(s[:, 1]) < 0.01]  # from the curve
        s = s[(headings(s)[:, 1] < 0.0) if coat == "glow" else np.ones(len(s), bool)]
        x = s[:, 0] + 0.5
        if coat == "glow":
            light, _ = np.histogram(x, bins, weights=flux(s))
            assert light / light.sum() == pytest.approx(
                smoothstep(u) / smoothstep(u).sum(), abs=0.004
            )
        else:
            count, _ = np.histogram(x, bins)
            back, _ = np.histogram(x[headings(s)[:, 1] < 0.0], bins)
            assert back / count == pytest.approx(smoothstep(u), abs=0.02)


@pytest.mark.parametrize("own", [False, True])
@pytest.mark.parametrize("side", ["outside", "inside"])
@pytest.mark.parametrize("kind", ["absorber", "diffuse", "splitter", "mirror"])
def test_a_surface_does_the_same_at_grazing_incidence(kind, side, own):
    """A ten-thousandth of a radian above a surface, where the square of the cosine is lost
    against 1 in a float: black still reflects nothing and paint still scatters."""
    if own and side == "inside":
        return
    down = -1.0 if side == "outside" else 1.0
    block = box(-1.5, -0.6, 1.5, 0.0, "plate" if own else "glass")
    if not own:
        block["vertices"][2] += [0.0, "plate"]
    fields = {} if kind == "absorber" else {"reflectance": 0.5}
    index_ = 1.0 if kind == "splitter" else 1.5
    s = paths({"glass": glass(index_, absorption=1e-3), "plate": material(kind, **fields)}, [block],
              [beam((-0.25, -5e-5 * down), (1.0, 1e-4 * down))], depth=2)  # fmt: skip
    after = s[(s[:, 1] == 0.0) & (np.abs(s[:, 0] - 0.25) < 0.01)]
    assert len(s) - len(after) == 20_000
    assert len(after) / 20_000 == pytest.approx(
        {"absorber": 0.0, "splitter": 1.0}.get(kind, 0.5), abs=0.015
    )
    steep = np.abs(headings(after)[:, 1])
    if kind == "diffuse":
        assert steep.mean() == pytest.approx(math.pi / 4.0, abs=0.01)
        assert (headings(after)[:, 1] * down < 0.0).all()
    if kind == "splitter":
        back = headings(after)[:, 1] * down < 0.0
        assert back.mean() == pytest.approx(0.5, abs=0.015)


@pytest.mark.parametrize("listed", [(0, 1), (1, 0)])
def test_a_hollow_in_glass_is_empty_space(listed):
    """Glass of index 1 that takes no light in is what empty space is: inside other glass it is a
    hollow, where no light fades and at whose side it is bent as at the outside."""
    shapes = [box(-1.0, -1.0, 1.0, 1.0, "host"), box(-0.5, -0.5, 0.5, 0.5, "hollow")]
    d = np.array([math.cos(0.4), math.sin(0.4)])
    for coat in ("", "clear"):
        inner = shapes[1] | ({"surface_id": coat} if coat else {})
        s = paths({"host": glass(1.5, absorption=2.0), "hollow": glass(1.0), "clear": material("splitter", reflectance=0.0)},
                  [[shapes[0], inner][i] for i in listed], [beam((0.0, 0.0), d, radius=0.05)], depth=2)  # fmt: skip
        first = s[np.abs(s[:, 2] - 0.5) < 1e-6]
        assert len(first) == 20_000
        np.testing.assert_array_equal(first[:, 4:7], first[:, 7:10])
        on = s[(np.abs(s[:, 0] - 0.5) < 1e-6) & (s[:, 2] > 0.5)]
        assert len(on) > 18_000
        assert np.abs(headings(on) - refract(d, (-1.0, 0.0), 1.0 / 1.5)).max() < 2e-6
        assert (on[:, 7:10] / on[:, 4:7]) == pytest.approx(
            np.exp(-2.0 * length(on))[:, None] * np.ones(3), rel=1e-4
        )


def test_a_ray_is_of_one_wavelength_only_where_that_matters():
    """Around a mirrored room of clear glass, glass that spreads light: none of it is reached, and
    white light in the room stays white, ray for ray as without it."""
    room, lamp = box(-0.5, -0.5, 0.5, 0.5) | {"surface_id": "silver"}, beam((0.1, 0.0), (1.0, 0.3))
    materials = {"glass": glass(1.5), "silver": material("mirror"), "flint": glass(1.6, dispersion=0.04)}  # fmt: skip
    alone = in_order(paths(materials, [room], [lamp], rays=2_000, depth=5))
    held = in_order(
        paths(materials, [room, box(-1.0, -1.0, 1.0, 1.0, "flint")], [lamp], rays=2_000, depth=5)
    )
    np.testing.assert_array_equal(alone, held)


def test_the_colour_and_the_power_of_a_corner_that_glows():
    """Between a red edge and a blue one: each edge sends out its emission times its length in its
    own colour, and the corner half its length of each. In a picture, the light on a wide ring
    about the block made small is that of lamps of those colours and as much power."""
    path, centre, half = cornered(math.pi / 2, 0.2, "red", "blue", False)
    red, blue = (1.0, 0.1, 0.0), (0.0, 0.1, 1.0)
    materials = {"body": UNSEEN, "red": emissive(2.0, color=red), "blue": emissive(3.0, color=blue)}
    straight, corner = 0.9 - 0.2, 0.2 * 2.0 * half

    def lamp(colour, intensity):
        spectrum = _lpt2d.LightSpectrum.colored(colour)
        return PointLight(id="lamp", position=[0.0, 0.0], intensity=intensity, spectrum=spectrum)

    def on_a_ring(shot):
        y, x = (np.mgrid[0:160, 0:160] + 0.5) / 80.0 - 1.0
        return light(shot)[np.abs(np.hypot(x, y) - 0.7) < 0.2].mean(axis=0)

    small = Transform2D(scale=(0.02, 0.02))
    seen = on_a_ring(
        make_shot(groups=[Group(id="g", transform=small, shapes=[path])], materials=materials)
    )
    power = 0.02 * (straight + 0.5 * corner)
    lamps = sum(
        on_a_ring(make_shot([], [lamp(c, i * power)])) for c, i in ((red, 2.0), (blue, 3.0))
    )
    assert seen == pytest.approx(lamps, rel=0.01)

    # And where on the block each part of it sets out.
    s = trace(make_shot([path], [], materials, bounces=1), 400_000)
    on = np.abs(np.hypot(*(start(s) - centre).T) - 0.2) < 1e-6
    right = start(s)[:, 0] > 0.0
    parts = np.array([s[of, 4:7].sum(axis=0) for of in (~on & right, ~on & ~right, on)])
    white = [trace(make_shot([], [lamp(c, 1.0)], bounces=1), 1_000)[0, 4:7] for c in (red, blue)]
    of_red, of_blue = 2.0 * white[0], 3.0 * white[1]
    expected = np.array([straight * of_red, straight * of_blue, 0.5 * corner * (of_red + of_blue)])
    assert parts / parts.sum() == pytest.approx(expected / expected.sum(), abs=0.002)


@pytest.mark.parametrize("incidence", [0.4, 0.9])
def test_a_splitter_on_glass_keeps_all_the_light_within_it_too(incidence):
    """From inside the glass, below the critical angle and beyond it: what comes back and what goes
    on are together what arrived, and beyond it all comes back."""
    d = np.array([math.sin(incidence), math.cos(incidence)])
    block = box(-1.5, -0.6, 1.5, 0.0) | {"surface_id": "half"}
    s = paths({"glass": glass(1.5), "half": material("splitter", reflectance=0.3)}, [block],
              [beam(-0.3 * d, d, radius=0.02)], depth=2)  # fmt: skip
    arriving, leaving = s[s[:, 3] == 0.0], s[s[:, 1] == 0.0]
    back = headings(leaving)[:, 1] < 0.0
    assert len(arriving) == len(leaving) == 20_000
    whole = flux(arriving).sum()
    assert flux(leaving).sum() == pytest.approx(whole, rel=1e-5)
    beyond = 1.5 * math.sin(incidence) > 1.0
    assert flux(leaving[back]).sum() / whole == pytest.approx(1.0 if beyond else 0.3, abs=0.012)


# ── Rough surfaces ──────────────────────────────────────────────────────
def off_a_rough_plate(
    alpha: float, incidence: float, rays: int, plate: dict | None = None, *, sampling="standard"
) -> np.ndarray:
    """The angles to the normal, positive on the far side from the source, at which the rays of
    a thin beam leave a rough plate on y = 0 that they meet at `incidence`: the mirror
    direction is `incidence`. Below the plate the angle is beyond a quarter turn."""
    plate = plate or material("mirror", roughness=alpha)
    shapes = [{"type": "segment", "a": [-50.0, 0.0], "b": [50.0, 0.0], "material_id": "plate"}]
    source = (-math.sin(incidence), math.cos(incidence))
    lamp = beam(source, (-source[0], -source[1]), radius=1e-4)
    s = paths({"plate": plate}, shapes, [lamp], rays=rays, depth=2, sampling=sampling)
    first = s[s[:, 1] > 0.5 * source[1]]
    assert len(first) == rays
    d = headings(continuing(s, first))
    return np.arctan2(d[:, 0], d[:, 1])


def ggx_lambda(alpha: float, angle):
    return 0.5 * (np.sqrt(1.0 + (alpha * np.tan(angle)) ** 2) - 1.0)


def once_off_ggx(alpha: float, incidence: float, out):
    """The density, per radian of `out`, of light that leaves a GGX surface after one facet:
    the facets that face half way, as much as they show towards the source, less what Smith's
    shadowing takes going in and out at the heights the two share."""
    facet = 0.5 * (out - incidence)
    slopes = alpha**2 / (2.0 * (alpha**2 + np.tan(facet) ** 2) ** 1.5) / np.cos(facet) ** 3
    shown = np.cos(facet + incidence) / math.cos(incidence)
    return 0.5 * slopes * shown / (1.0 + ggx_lambda(alpha, incidence) + ggx_lambda(alpha, out))


@pytest.mark.parametrize(
    ("alpha", "incidence", "most"), [(0.05, 0.0, 0.002), (0.15, 0.7, 0.03), (0.3, 1.1, 0.15)]
)
@pytest.mark.parametrize("sampling", ["standard", "weighted"])
def test_a_rough_mirror_spreads_light_as_ggx_facets_do(alpha, incidence, most, sampling):
    """The light that leaves after one facet goes where the microfacet model sends it, shadowing
    included; the rest, at most `most` of it here, met another facet and is added to that."""
    rays = 400_000
    out = off_a_rough_plate(alpha, incidence, rays, sampling=sampling)
    edges = np.linspace(-math.pi / 2, math.pi / 2, 181)
    seen = np.histogram(out, edges)[0] / rays
    fine = np.linspace(-math.pi / 2, math.pi / 2, 180 * 64 + 1)[:-1] + math.pi / (2 * 180 * 64)
    expected = once_off_ggx(alpha, incidence, fine).reshape(180, 64).mean(axis=1) * (
        edges[1] - edges[0]
    )
    again = 1.0 - expected.sum()  # what meets a second facet
    assert 0.0 <= again < most
    # Light that met two facets can only add, and by no more than there is of it.
    noise = 5.0 * np.sqrt(expected / rays) + 1e-5
    assert np.all(seen > expected - noise)
    assert np.all(seen < expected + noise + again)
    assert np.count_nonzero(np.abs(out) < math.pi / 2) == rays
    assert np.abs(seen - expected).sum() < again + 0.02


@pytest.mark.parametrize(("alpha", "incidence"), [(0.2, 0.3), (0.6, 1.2), (1.0, 0.0), (1.0, 1.5)])
def test_a_rough_mirror_loses_no_light_among_its_facets(alpha, incidence):
    """However rough and however low the light: every ray leaves, on the side it came from."""
    out = off_a_rough_plate(alpha, incidence, 100_000)
    assert len(out) == 100_000
    assert np.all(np.abs(out) < math.pi / 2)


def test_a_rough_mirror_sends_light_back_the_way_it_can_come():
    """From a to b is as bright as from b to a (Helmholtz), with the light of every number of
    facets counted: what leaves per radian, over the cosine it leaves at, is the same."""
    alpha, a, b, half = 0.7, 0.25, 1.05, 0.06
    rays = 2_000_000
    there = np.mean(np.abs(off_a_rough_plate(alpha, a, rays) - b) < half) / math.cos(b)
    back = np.mean(np.abs(off_a_rough_plate(alpha, b, rays) - a) < half) / math.cos(a)
    assert there > 0.05
    assert there == pytest.approx(back, rel=0.02)


def test_rough_glass_reflects_and_refracts_and_keeps_all_its_light():
    """Every ray goes on, most of them into the glass about the direction Snell's law gives;
    the share turned back is about what a smooth face returns."""
    n, alpha, incidence, rays = 1.5, 0.1, 0.5, 200_000
    block = polygon([(-50.0, 0.0), (50.0, 0.0), (50.0, -50.0), (-50.0, -50.0)], "plate")
    source = (-math.sin(incidence), math.cos(incidence))
    lamp = beam(source, (-source[0], -source[1]), radius=1e-4)
    s = paths({"plate": glass(n, roughness=alpha)}, [block], [lamp], rays=rays, depth=2)
    first = s[s[:, 1] > 0.5 * source[1]]
    after = continuing(s, first)
    assert len(first) == len(after) == rays
    d = headings(after)
    back = d[:, 1] > 0.0
    refracted = math.asin(math.sin(incidence) / n)
    cos_i, cos_t = math.cos(incidence), math.cos(refracted)
    smooth = 0.5 * (
        ((cos_i - n * cos_t) / (cos_i + n * cos_t)) ** 2
        + ((n * cos_i - cos_t) / (n * cos_i + cos_t)) ** 2
    )
    assert back.mean() == pytest.approx(smooth, rel=0.1)
    inward = np.arctan2(d[~back, 0], -d[~back, 1])
    assert np.median(inward) == pytest.approx(refracted, abs=0.01)
    # A facet tilted by t turns the refracted ray by about t (1 - cos_i / (n cos_t)): narrower than a mirror's 2t.
    spread = np.subtract(*np.percentile(inward, [75, 25]))
    assert spread == pytest.approx(
        2.0 * math.atan(alpha / math.sqrt(3.0)) * (1.0 - cos_i / (n * cos_t)), rel=0.15
    )


def test_roughness_is_of_a_surface_and_glass_inside_the_same_glass_has_none():
    """Where a rough glass overlaps more of itself there is no interface: light goes straight on."""
    rough = glass(1.5, roughness=0.5)
    outer = polygon([(-2.0, -1.0), (2.0, -1.0), (2.0, 1.0), (-2.0, 1.0)], "glass")
    inner = circle((0.5, 0.0), 0.3)
    lamp = beam((-1.0, 0.1), (1.0, 0.0), radius=0.05)
    s = paths({"glass": rough}, [outer, inner], [lamp], rays=5_000, depth=3)
    first = s[s[:, 0] == -1.0]
    through = continuing(s, continuing(s, first))
    assert len(through) == len(first) == 5_000
    assert np.all(np.abs(headings(through)[:, 1]) < 1e-6)
    assert np.all(through[:, 2] == 2.0)


# ── Where rays meet ─────────────────────────────────────────────────────


def behind(s):
    """How far behind its start a piece's ray meets its neighbours, as the tracer says."""
    return s[:, 10]


def alone(s):
    """Whether each piece's ray meets its neighbours nowhere, or has none."""
    return behind(s) > 1e29


@pytest.mark.parametrize("sampling", ["standard", "weighted"])
@pytest.mark.parametrize("red_width", [0, 10])
def test_dispersive_transmission_keeps_the_focus_of_each_sharp_line(sampling, red_width):
    # From the centre of a circle every incidence is normal. Both
    # wavelengths still form radial fans after choosing one of them.
    at = (0.0131, 0.0237)
    source = beam(at, (1, 0), spread=2 * math.pi)
    source["spectrum"] = {"type": "lines", "lines": [[455, 0, 1], [615, red_width, 1]]}
    s = paths(
        {"glass": glass(1.55, dispersion=0.06)},
        [circle(at, 0.125)],
        [source],
        depth=2,
        rays=2048,
        sampling=sampling,
    )
    outside = s[np.linalg.norm(end(s) - at, axis=1) > 1]
    assert len(outside) > 1800
    if red_width:
        # A continuous red band remains dispersed. Only the blue line
        # has positive probability of meeting its exact neighbours.
        blue = outside[:, 6] > outside[:, 4]
        assert 0.1 < blue.mean() < 0.9
        assert np.all(alone(outside[~blue]))
        outside = outside[blue]
    image = start(outside) - behind(outside)[:, None] * headings(outside)
    assert np.abs(image - at).max() < 1e-5


def meeting_behind(s, apart: int = 100):
    """The same, measured: where the rays `apart` to either side of each cross.

    For pieces that are one family of rays, in the order of where they start. The lines p + t d
    of a family touch its envelope where the change of p + t d from ray to ray is along d.
    """
    s = s[np.argsort(s[:, 1])]
    p, d = start(s), headings(s)
    dp, dd, d = p[2 * apart :] - p[: -2 * apart], d[2 * apart :] - d[: -2 * apart], d[apart:-apart]
    return s[apart:-apart], (dp[:, 0] * d[:, 1] - dp[:, 1] * d[:, 0]) / (
        dd[:, 0] * d[:, 1] - dd[:, 1] * d[:, 0]
    )


OVAL = {"type": "ellipse", "center": [0.0, 0.0], "semi_a": 0.6, "semi_b": 0.3, "rotation": 0.5,
        "material_id": "glass"}  # fmt: skip


@pytest.mark.parametrize("light", ["beam", "point"])
@pytest.mark.parametrize("kind", ["circle", "arcs", "oval"])
def test_a_ray_knows_where_it_meets_its_neighbours(kind, light):
    """Through a curved surface and out again, far from the axis: the wavefront's radius is the
    distance to where neighbouring rays actually cross."""
    shapes = [dict(OVAL)] if kind == "oval" else lens_shapes(kind, 0.4)
    # Narrow enough on the oval that the rays leave it in the order they entered: `meeting_behind`
    # takes neighbours by where they start.
    width = 0.1 if kind == "oval" else 0.2
    source = (
        beam((-1.5, 0.1), (1, 0), radius=width)
        if light == "beam"
        else beam((-1.5, 0.1), (1, 0), spread=width)
    )
    s = paths({"glass": glass(1.5)}, shapes, [source], depth=3)
    first = s[s[:, 0] == -1.5]
    assert len(first) == 20_000
    # A beam's rays meet nowhere; a point's where they start.
    assert np.all(alone(first) if light == "beam" else behind(first) == 0.0)
    inside = continuing(s, first)
    inside = inside[headings(inside)[:, 0] > 0.3]
    out = continuing(s, inside)
    out = out[(headings(out)[:, 0] > 0.3) & (length(out) > 0.5)]
    for pieces in (inside, out):
        assert len(pieces) > 10_000
        pieces, measured = meeting_behind(pieces)
        near = np.abs(measured) < 20.0  # further than that, two rays hardly turn towards each other
        error = np.abs(behind(pieces) - measured)[near] / (np.abs(measured[near]) + 0.01)
        assert np.median(error) < 5e-4
        assert np.percentile(error, 90) < 5e-3


def test_a_flat_mirror_puts_the_meeting_point_as_far_behind_as_the_light_is_in_front():
    s = paths({"mirror": material("mirror")}, [box(-1.0, -1.2, 1.0, -1.0, "mirror")],
              [beam((0.1, 0.3), (0, -1), spread=1.0)], depth=2)  # fmt: skip
    reflected = s[s[:, 1] == -1.0]
    assert len(reflected) > 15_000
    image = start(reflected) - behind(reflected)[:, None] * headings(reflected)
    assert np.abs(image - (0.1, -2.3)).max() < 1e-4


def test_a_curved_mirror_follows_the_mirror_equation():
    """Light from u in front of a convex mirror of radius R seems to come from v behind it,
    with 1 / v = 1 / u + 2 / R, for rays close to the axis."""
    radius, u = 0.5, 0.8
    s = paths({"mirror": material("mirror")}, [circle((0.0, 0.0), radius, "mirror")],
              [beam((-radius - u, 0.0), (1, 0), spread=0.02)], depth=2)  # fmt: skip
    reflected = s[np.abs(np.hypot(s[:, 0], s[:, 1]) - radius) < 1e-4]
    assert len(reflected) > 15_000
    assert np.allclose(behind(reflected), 1.0 / (1.0 / u + 2.0 / radius), rtol=5e-4)


def test_a_scattered_ray_has_no_neighbours():
    """After a rough or a diffuse surface, and from a light that has a size."""
    for wall in (material("mirror", roughness=0.2), material("diffuse", reflectance=0.8)):
        s = paths({"wall": wall}, [box(-1.0, -1.2, 1.0, -1.0, "wall")], [beam((0.1, 0.3), (0, -1), spread=1.0)],
                  depth=2)  # fmt: skip
        after = s[s[:, 1] == -1.0]
        assert len(after) > 10_000
        assert np.all(alone(after))
    s = paths({}, [], [{"id": "bar", "type": "segment", "a": [-0.5, 0.0], "b": [0.5, 0.0], "intensity": 1.0,
                        "spectrum": {"type": "range", "wavelength_min": 380.0, "wavelength_max": 780.0}}])  # fmt: skip
    assert len(s) == 20_000
    assert np.all(alone(s))


# ── Media ───────────────────────────────────────────────────────────────


def test_overlapping_shapes_of_one_glass_are_one_piece_of_glass():
    """Inside two overlapping discs of the same glass there is no surface to bend or reflect at."""
    discs = [circle((-0.15, 0.0), 0.4), circle((0.15, 0.0), 0.4)]
    s = paths({"glass": glass(1.5)}, discs, [beam((-1.5, 0.1), (1, 0), radius=0.05)], depth=4)
    entering = starting_on(s, lambda x, y: np.hypot(x + 0.15, y) - 0.4)
    entering = entering[
        (entering[:, 0] < -0.3) & (headings(entering)[:, 0] > 0.0) & (length(entering) < 1.0)
    ]
    assert len(entering) > 15_000
    # Each such piece ends on the second disc's left side, inside the first disc ...
    assert np.hypot(entering[:, 2] - 0.15, entering[:, 3]) == pytest.approx(0.4, abs=1e-5)
    assert entering[:, 2].max() < 0.0
    # ... where every ray goes straight on, to the first disc's right side, and straight on again.
    direction = {p.tobytes(): d for p, d in zip(np.float32(end(entering)), headings(entering))}
    for _ in range(2):
        onward = continuing(s, entering)
        assert len(onward) == len(entering)
        before = np.array([direction[p.tobytes()] for p in np.float32(start(onward))])
        assert np.abs(headings(onward) - before).max() < 2e-6
        direction = {p.tobytes(): d for p, d in zip(np.float32(end(onward)), headings(onward))}
        entering = onward


def test_a_ray_through_the_point_where_two_outlines_cross_still_knows_what_it_is_in():
    """Rays aimed at the very point where two discs of one glass cross meet one outline there
    and have the other, by rounding, just behind them or just ahead. Whichever it is, they
    leave the glass further on by Snell's law: what a ray is in is found from what lies ahead
    of it each time it sets out, and a crossing that rounding hid cannot be carried along."""
    centres, radius, n = ((-0.15, 0.0), (0.15, 0.0)), 0.4, 1.5
    crossing = np.array([0.0, math.sqrt(radius**2 - 0.15**2)])
    lights = []
    for k in range(96):
        towards = unit(math.pi * (0.03 + 0.94 * k / 95))  # from every side above, left to right
        lights.append({**beam(crossing + 1.2 * towards, -towards), "id": f"beam{k}"})
    s = paths({"glass": glass(n)}, [circle(c, radius) for c in centres], lights, rays=96 * 40)

    def in_glass(points):
        return np.any([np.hypot(*(points - c).T) < radius for c in centres], axis=0)

    arrived = {p.tobytes(): piece for p, piece in zip(np.float32(end(s)), s)}
    leaving = s[
        (length(s) > 3.0) & np.array([p.tobytes() in arrived for p in np.float32(start(s))])
    ]
    before = np.array([arrived[p.tobytes()] for p in np.float32(start(leaving))])
    # Those that come out of the glass, away from the two points where the outlines cross.
    out = in_glass(0.5 * (start(before) + end(before))) & (np.abs(start(leaving)[:, 1]) < 0.3)
    leaving, before = leaving[out], before[out]
    assert len(leaving) > 1000
    at = start(leaving).astype(np.float64)
    nearest = np.argmin([np.abs(np.hypot(*(at - c).T) - radius) for c in centres], axis=0)
    normal = (at - np.array(centres)[nearest]) / radius
    d_in, d_out = headings(before), headings(leaving)
    sine_in = normal[:, 0] * d_in[:, 1] - normal[:, 1] * d_in[:, 0]
    sine_out = normal[:, 0] * d_out[:, 1] - normal[:, 1] * d_out[:, 0]
    assert np.abs(n * sine_in - sine_out).max() < 2e-5


def test_a_ray_that_enters_coloured_glass_through_such_a_point_fades_by_wavelength():
    """White light is followed as one ray until wavelength matters. It matters inside coloured
    glass, and a ray can be inside it without having met its surface: through the point where
    its outline crosses that of clear glass, by the clear one's."""
    centres, radius = ((-0.15, 0.0), (0.15, 0.0)), 0.4
    crossing = np.array([0.0, math.sqrt(radius**2 - 0.15**2)])
    lights = []
    for k in range(96):
        towards = unit(math.pi * (0.03 + 0.94 * k / 95))
        lights.append({**beam(crossing + 1.2 * towards, -towards), "id": f"beam{k}"})
    materials = {"clear": glass(1.5), "red": glass(1.5, absorption=3.0, color=[0.9, 0.2, 0.1])}
    discs = [circle(centres[0], radius, "clear"), circle(centres[1], radius, "red")]
    s = paths(materials, discs, lights, rays=96 * 40)
    middle = 0.5 * (start(s) + end(s))
    inside = s[
        (np.hypot(*(start(s) - crossing).T) < 1e-4)
        & (np.hypot(*(middle - centres[1]).T) < radius)
        & (length(s) > 0.2)
    ]
    assert len(inside) > 500
    # Each piece in there is one wavelength's, which is of no white: white has its three
    # channels equal, and no single wavelength has them within a third of one another.
    channels = inside[:, 4:7]
    assert (channels.min(axis=1) / channels.max(axis=1)).max() < 0.35
    # And each fades as the glass's colour says for its wavelength: least for the reddest.
    fading = -np.log(inside[:, 7:10].mean(axis=1) / flux(inside)) / length(inside)
    least = 3.0 * (1.0 - math.log(_lpt2d.color_response([0.9, 0.2, 0.1], 780.0)))
    assert fading.min() == pytest.approx(least, rel=0.01)
    assert fading.max() > 2.5 * least


def test_glass_inside_water_refracts_by_the_ratio_of_the_two():
    water, crown = 1.33, 1.6
    incidence = 0.6
    d = downwards(incidence)
    shapes = [box(-1.5, -1.5, 1.5, 0.5, "water"), box(-1.0, -1.0, 1.0, 0.0, "glass")]
    s = paths({"water": glass(water), "glass": glass(crown)}, shapes,
              [beam(np.array([0.0, 0.0]) - 0.3 * d, d, radius=0.02)], depth=2)  # fmt: skip
    inside = starting_on(s, lambda x, y: y)
    inside = inside[headings(inside)[:, 1] < 0.0]
    assert len(inside) > 15_000
    assert np.abs(headings(inside) - refract(d, (0.0, 1.0), water / crown)).max() < 2e-6


@pytest.mark.parametrize("towards", [1.0, -1.0])
def test_where_two_glasses_overlap_the_smaller_is_the_medium(towards):
    """Whichever of the two a ray entered first: in the overlap there is the smaller shape's glass,
    so the only surface inside is the smaller shape's own."""
    water, crown = 1.33, 1.6
    shapes = [box(-1.0, -0.5, 0.2, 0.5, "water"), box(-0.2, -0.4, 1.0, 0.4, "glass")]
    d = np.array([towards * math.cos(0.15), math.sin(0.15)])
    s = paths({"water": glass(water), "glass": glass(crown)}, shapes,
              [beam(np.array([0.0, 0.0]) - 1.5 * d, d, radius=0.02)], depth=4)  # fmt: skip
    first, index = (-1.0, water) if towards > 0 else (1.0, crown)
    inside = starting_on(s, lambda x, y: x - first)
    inside = inside[headings(inside)[:, 0] * towards > 0.0]
    assert len(inside) > 15_000
    within = refract(d, (-towards, 0.0), 1.0 / index)
    assert np.abs(headings(inside) - within).max() < 2e-6
    # The edge of the larger shape that lies inside the smaller is no surface ...
    if towards < 0:
        assert np.abs(inside[:, 2] - 0.2).max() < 1e-6
        onward = continuing(s, inside)
        assert len(onward) == len(inside)  # nothing is reflected there either
        assert np.abs(headings(onward) - within).max() < 2e-6
        inside = onward
    # ... and the edge of the smaller is one between the two glasses.
    assert np.abs(inside[:, 2] + 0.2).max() < 1e-6
    onward = continuing(s, inside)
    onward = onward[headings(onward)[:, 0] * towards > 0.0]
    assert len(onward) > 0.95 * len(inside)
    ratio = water / crown if towards > 0 else crown / water
    assert np.abs(headings(onward) - refract(within, (-towards, 0.0), ratio)).max() < 2e-6


def test_a_light_that_straddles_a_surface_starts_each_ray_in_its_own_medium():
    """Half of a wide beam starts inside a block of glass: that half leaves by Snell's law, glass to air."""
    block = polygon([(-1.0, -1.0), (1.0, -1.0), (0.5, 0.0), (-1.0, 0.0)])
    d = np.array([1.0, 0.0])
    s = paths({"glass": glass(1.5)}, [block], [beam((0.0, 0.0), d, radius=0.3)], depth=2)
    outward = np.array([1.0, 0.5]) / math.hypot(1.0, 0.5)
    leaving = starting_on(s, lambda x, y: (x - 0.5) + 0.5 * y)
    leaving = leaving[headings(leaving) @ outward > 0.0]
    assert 0.45 * 20_000 < len(leaving) < 0.55 * 20_000
    assert np.abs(headings(leaving) - refract(d, -outward, 1.5)).max() < 2e-6
    # The other half starts in air and meets nothing.
    born = s[np.abs(s[:, 0]) < 1e-6]
    assert len(born) == 20_000
    assert (length(born[born[:, 1] > 0.0]) > 100.0).all()


@pytest.mark.parametrize("nesting", [1, 9, 40])
def test_media_nest_as_deep_as_shapes_do(nesting):
    """Any number of discs of one glass inside one another are one ball of that glass: a ray
    leaves turned by twice the difference of its two angles at the surface. (A ray used to follow
    eight media at once, and with a ninth left the ball one disc early.)"""
    n, radius, rays = 1.5, 0.9, 2_000
    lamp = beam((-1.5, 0.2), (1, 0), radius=0.3)
    discs = [circle((0.0, 0.0), radius - 0.4 * i / nesting) for i in range(nesting)]
    # To the ball, in through every disc, across the smallest, out through every disc, away.
    s = paths({"glass": glass(n)}, discs, [lamp], rays=rays, depth=2 * nesting + 1)
    height = dict(zip(s[s[:, 0] == -1.5][:, 11], s[s[:, 0] == -1.5][:, 1]))
    out = s[(length(s) > 50.0) & (s[:, 0] > 0.0)]
    assert len(out) > 0.8 * rays
    h = np.array([height[ray] for ray in out[:, 11]])
    turned = -2.0 * (np.arcsin(h / radius) - np.arcsin(h / (n * radius)))
    assert np.abs(np.arctan2(headings(out)[:, 1], headings(out)[:, 0]) - turned).max() < 1e-5


def test_the_medium_is_that_of_the_smallest_shape_around_whatever_the_order_in_the_scene():
    """Water in glass in water in glass: at each surface the index is the one of the disc just
    inside it, whether the discs are listed from the outside in, from the inside out or mixed."""
    water, crown = 1.33, 1.52
    radii = [0.9, 0.7, 0.5, 0.3]
    listed = [
        circle((0.0, 0.0), r, "water" if i % 2 == 0 else "glass") for i, r in enumerate(radii)
    ]
    lamp = beam((-1.5, 0.25), (1, 0), radius=0.0)
    expected = None
    for order in ([0, 1, 2, 3], [3, 2, 1, 0], [2, 0, 3, 1]):
        s = paths({"water": glass(water), "glass": glass(crown)}, [listed[i] for i in order], [lamp],
                  rays=200, depth=3)  # fmt: skip
        # Into the water, then into the glass: Snell twice, from the heights at which it meets the discs.
        first = s[np.isclose(np.hypot(s[:, 0], s[:, 1]), 0.9, atol=1e-5) & (s[:, 0] < 0.0)]
        inward = first[np.isclose(np.hypot(first[:, 2], first[:, 3]), 0.7, atol=1e-5)]
        assert len(inward) > 0
        at = inward[0, 0:2] / 0.9
        d = refract(np.array([1.0, 0.0]), -at if at[0] > 0 else at * np.sign(-at[0]), 1.0 / water)
        assert np.allclose(headings(inward), d, atol=2e-6)
        second = s[np.isclose(np.hypot(s[:, 0], s[:, 1]), 0.7, atol=1e-5) & (s[:, 0] < 0.0)]
        second = second[np.isclose(np.hypot(second[:, 2], second[:, 3]), 0.5, atol=1e-5)]
        at2 = second[0, 0:2] / 0.7
        assert np.allclose(headings(second), refract(d, at2, water / crown), atol=2e-6)
        chosen = np.sort(s.view(np.float64).reshape(len(s), -1)[:, :4], axis=0)
        expected = chosen if expected is None else expected
        assert chosen.shape == expected.shape and np.allclose(chosen, expected, atol=1e-6)


# ── Every kind of shape lets a ray through ──────────────────────────────


def shapes_of(kind: str) -> list:
    if kind == "circle":
        return [circle((0.0, 0.0), 0.4)]
    if kind == "ellipse":
        return [{"type": "ellipse", "center": [0.0, 0.0], "semi_a": 0.5, "semi_b": 0.3, "rotation": 0.5,
                 "material_id": "glass"}]  # fmt: skip
    if kind == "arcs":  # a circle in three arcs
        return [
            arcs(
                *(
                    ((0.0, 0.0), 0.4, 0.2 + i * 2.0 * math.pi / 3.0, 2.0 * math.pi / 3.0)
                    for i in range(3)
                )
            )
        ]
    if kind == "lens":  # two arcs and the short edges between their ends
        return [arcs(((0.3, 0.0), 0.5, math.pi - 0.6, 1.2), ((-0.3, 0.0), 0.5, -0.6, 1.2))]
    if kind == "polygon":
        return [polygon([(-0.4, -0.3), (0.4, -0.35), (0.3, 0.4), (-0.35, 0.3)])]
    if kind == "rounded polygon":
        return [polygon([(-0.4, -0.3), (0.4, -0.35), (0.3, 0.4), (-0.35, 0.3)], corner_radius=0.12)]
    if kind == "smooth polygon":
        ring = [
            (0.4 * math.cos(a), 0.4 * math.sin(a))
            for a in np.linspace(0.0, 2.0 * math.pi, 24, endpoint=False)
        ]
        return [polygon(ring, smooth=True)]
    assert kind == "curve"
    # A closed curve that touches the middle of each side of a quadrilateral.
    return [polygon([(0.5, 0.35), (-0.4, 0.45), (-0.45, -0.4), (0.4, -0.3)], smooth=True)]


KINDS = [
    "circle",
    "ellipse",
    "arcs",
    "lens",
    "polygon",
    "rounded polygon",
    "smooth polygon",
    "curve",
]


@pytest.mark.parametrize("kind", ["circle", "ellipse", "arcs", "polygon"])
@pytest.mark.parametrize("source", [(-1.0, 0.0), (0.0, 1.0), (-1.0, -1.0), (64.0, 64.0)])
def test_spatial_index_preserves_paths_across_axes_and_at_distance(kind, source):
    """The same beams with and without the index, including its distant-origin fallback."""
    # The extra circles lie outside the beam. Their only effect should be to
    # move this scene from direct traversal to the index.
    extra = [circle((-1.5 + 0.025 * i, 1.5), 0.01) for i in range(32)]
    lamp = beam(source, -np.array(source) / math.hypot(*source), radius=0.2)

    def pieces(padding):
        s = paths(
            {"glass": glass(1.0, absorption=0.4)},
            shapes_of(kind) + padding,
            [lamp],
            rays=256,
            depth=3,
        )
        # The GPU appends the pieces in no particular order.
        return s[np.lexsort(s.T)]

    direct = pieces([])
    assert len(direct) == 3 * 256
    np.testing.assert_array_equal(pieces(extra), direct)


@pytest.mark.parametrize("kind", KINDS)
@pytest.mark.parametrize("source", [(-1.4, 0.05), (-0.9, 0.6), (0.3, -1.7)])
def test_a_ray_that_enters_glass_crosses_it(kind, source):
    """A fan from a point, wide enough to cover the shape: whatever enters travels through it.

    A ray turned back by the surface it has just crossed shows up as a piece
    of almost no length, and a ray that is lost as a piece nothing follows.
    """
    rays = 200_000
    to_centre = -np.array(source) / np.linalg.norm(source)
    s = paths(
        {"glass": glass(1.5)},
        shapes_of(kind),
        [beam(source, to_centre, spread=0.9)],
        rays=rays,
        depth=3,
    )
    first = s[np.hypot(s[:, 0] - source[0], s[:, 1] - source[1]) < 1e-6]
    assert len(first) == rays
    arriving = first[length(first) < 50.0]
    assert len(arriving) > rays // 10
    assert followed(arriving, s) == len(arriving)  # reflected or refracted, every one goes on
    second = continuing(s, arriving)
    inside = second[np.einsum("ij,ij->i", headings(second), end(second) - np.array(source)) > 0.0]
    inside = inside[length(inside) < 50.0]
    assert len(inside) > 0.2 * len(arriving)
    # Short pieces are real only where a ray clips the edge of the shape; none is shorter than a float allows.
    assert (length(inside) < 1e-3).mean() < 2e-3
    assert followed(inside, s) == len(inside)


# ── Outlines ─────────────────────────────────────────────────────────────


def ring(radius: float, count: int, turn: float = 0.0) -> list:
    return [
        (radius * math.cos(a + turn), radius * math.sin(a + turn))
        for a in np.linspace(0.0, 2.0 * math.pi, count, endpoint=False)
    ]


def star(points: int = 7) -> list:
    out, inner = ring(0.8, points, 0.1), ring(0.35, points, 0.1 + math.pi / points)
    return [v for pair in zip(out, inner, strict=True) for v in pair]


def closed_shapes(kind: str, material_id: str) -> list:
    if kind == "star":
        return [polygon(star(), material_id)]
    if kind == "rounded star":  # inward corners are rounded like outward ones
        return [polygon(star(), material_id, corner_radius=0.06)]
    if kind == "smooth star":
        return [polygon(star(), material_id, smooth=True)]
    if kind == "mixed":
        return [
            polygon(
                [
                    (*v, c) if c else v
                    for v, c in zip(star(5), [0, 0.1, "smooth", 0.1, 0] * 2, strict=True)
                ],
                material_id,
            )
        ]
    if kind == "arcs":  # a circle in three arcs that share their end points
        return [{"type": "arc", "center": [0.0, 0.0], "radius": 0.7, "angle_start": a, "sweep": 2.0 * math.pi / 3.0,
                 "material_id": material_id} for a in (0.2, 0.2 + 2.0 * math.pi / 3.0, 0.2 + 4.0 * math.pi / 3.0)]  # fmt: skip
    assert kind == "path"  # through four points, curving past four more between them
    points = [(0.7, 0.0), (0.9, 0.8, "smooth"), (0.0, 0.5), (-0.9, 0.9, "smooth"), (-0.6, 0.0),
              (-0.8, -0.9, "smooth"), (0.0, -0.6), (0.6, -0.9, "smooth")]  # fmt: skip
    return [polygon(points, material_id)]


@pytest.mark.parametrize("kind", ["star", "rounded star", "smooth star", "mixed", "arcs", "path"])
def test_no_light_leaves_a_closed_mirror(kind):
    """A lamp inside a closed outline of perfect mirror: after 60 bounces each, not one ray is outside.

    The pieces of an outline share their end points, and a ray that passes
    through such a point meets exactly one of them.
    """
    rays, depth = 100_000, 60
    mirror = material("mirror")
    lamp = beam((0.03, 0.02), (1.0, 0.0), spread=2.0 * math.pi)
    s = paths({"mirror": mirror}, closed_shapes(kind, "mirror"), [lamp], rays=rays, depth=depth)
    assert len(s) == rays * depth
    assert length(s).max() < 2.0
    assert np.abs(s[:, :4]).max() < 1.0


@pytest.mark.parametrize("sides", [3, 6, 11])
def test_smooth_regular_polygon_is_its_inscribed_circle(sides):
    """Every corner smooth, a regular polygon has no straight part left and is a circle."""
    circumradius = 0.6
    inradius = circumradius * math.cos(math.pi / sides)
    shape = polygon(ring(circumradius, sides, 0.3), "wall", smooth=True)
    lamp = beam((0.1, -0.05), (1.0, 0.0), spread=2.0 * math.pi)
    s = paths({"wall": material("absorber")}, [shape], [lamp], rays=50_000, depth=2)
    assert np.hypot(*end(s).T) == pytest.approx(inradius, abs=2e-6)


def test_rounded_corner_is_a_circle_of_its_radius():
    """A beam into the corner of a rounded square lands on a circle of the corner's radius."""
    radius = 0.2
    shape = polygon(
        [(-0.5, -0.5), (0.5, -0.5), (0.5, 0.5), (-0.5, 0.5)], "wall", corner_radius=radius
    )
    toward = np.array([-1.0, -1.0]) / math.sqrt(2.0)
    s = paths(
        {"wall": material("absorber")}, [shape], [beam((1.2, 1.2), toward, radius=0.12)], depth=2
    )
    centre = np.array([0.5 - radius, 0.5 - radius])
    assert len(s) == 20_000
    assert np.linalg.norm(end(s) - centre, axis=1) == pytest.approx(radius, abs=2e-6)


def test_an_open_line_has_the_corners_of_a_closed_one():
    """Lines joined end to end are one open path, and its corners are cut as a polygon's are:
    rounded, a circle of the corner's radius; smooth between its two ends, with the vertex as
    far from one as from the other, the circle that touches both lines there."""
    radius = 0.2
    bent = polygon([(-0.5, 0.5), (0.5, 0.5, radius), (0.5, -0.5)], "wall", closed=False)
    toward = np.array([1.0, 1.0]) / math.sqrt(2.0)
    s = paths(
        {"wall": material("absorber")}, [bent], [beam((0.0, 0.0), toward, radius=0.12)], depth=2
    )
    assert len(s) == 20_000
    assert np.linalg.norm(end(s) - (0.5 - radius), axis=1) == pytest.approx(radius, abs=2e-6)

    bow = polygon([(-0.5, 0.0), (0.0, 0.5, "smooth"), (0.5, 0.0)], "wall", closed=False)
    lamp = beam((0.0, -0.2), (0.0, 1.0), spread=2.0 * math.pi)
    s = paths({"wall": material("absorber")}, [bow], [lamp], depth=2)
    stopped = s[length(s) < 5.0]
    # A quarter of the circle about (0, -0.5) through both ends, seen from inside it.
    seen = 2.0 * math.atan2(0.5, 0.2) / (2.0 * math.pi)
    assert len(stopped) == pytest.approx(seen * len(s), rel=0.01)
    assert np.linalg.norm(end(stopped) - (0.0, -0.5), axis=1) == pytest.approx(
        math.sqrt(0.5), abs=2e-6
    )


RING, THICKNESS = 0.5, 0.15


def reflected_by_thick_arc(side: str, sharp: bool = False) -> tuple[np.ndarray, np.ndarray]:
    """Directions a beam leaves a mirror in that is half a ring, and those a true circle would give
    at the same points. The ring is a polygon (`anim.thick_arc`) whose curved sides are smooth
    corners; with `sharp` the same vertices are joined by straight edges."""
    arc = thick_arc((0.0, 0.0), RING, THICKNESS, math.pi / 2, math.pi, "mirror")
    if sharp:
        arc.vertices = [v[:2] for v in arc.vertices]
    x, dx, r = {
        "concave": (0.9, -1.0, RING - THICKNESS / 2),
        "convex": (-0.9, 1.0, RING + THICKNESS / 2),
    }[side]
    lamp = ProjectorLight(
        id="beam", position=[x, 0.0], direction=[dx, 0.0], source_radius=0.2, spread=0.0
    )
    s = trace(make_shot([arc], [lamp], {"mirror": mirror(1.0)}, bounces=2), 20_000)
    reflected = s[np.abs(s[:, 0] - x) > 1e-5]
    assert len(reflected) == 20_000
    if not sharp:  # every ray was turned back on the circle itself
        assert np.hypot(reflected[:, 0], reflected[:, 1]) == pytest.approx(r, abs=2e-6)
    ny = reflected[:, 1] / r
    nx = -np.sqrt(1.0 - ny * ny)
    return headings(reflected), np.stack([dx - 2 * dx * nx * nx, -2 * dx * nx * ny], axis=1)


def degrees_apart(actual: np.ndarray, expected: np.ndarray) -> np.ndarray:
    return np.degrees(np.arccos(np.clip((actual * expected).sum(axis=1), -1.0, 1.0)))


@pytest.mark.parametrize("side", ["concave", "convex"])
def test_smooth_corners_reflect_as_the_circle_they_lie_on(side):
    """The normal of a curved piece of an outline is that of its conic, from either side."""
    assert degrees_apart(*reflected_by_thick_arc(side)).max() < 0.002


@pytest.mark.parametrize("side", ["concave", "convex"])
def test_sharp_corners_reflect_in_one_direction_per_edge(side):
    actual, expected = reflected_by_thick_arc(side, sharp=True)
    assert degrees_apart(actual, expected).mean() > 0.5
    assert len(np.unique(np.round(actual, 3), axis=0)) <= 12


# ── Surfaces that shine ──────────────────────────────────────────────────

GLOW = {"glow": material("absorber", emission=1.0)}


def uniform(values, low, high, weights=None, bins: int = 20):
    """Whether `values` are spread evenly over [low, high], to 3 % a bin."""
    counts, _ = np.histogram(values, bins=bins, range=(low, high), weights=weights)
    return counts == pytest.approx(np.full(bins, counts.sum() / bins), rel=0.03)


def test_glowing_disc_shines_from_its_whole_surface_outwards_by_lamberts_law():
    rays, radius = 200_000, 0.5
    s = paths(GLOW, [circle((0.0, 0.0), radius, "glow")], [], rays=rays, depth=2)
    assert len(s) == rays
    assert np.hypot(*start(s).T) == pytest.approx(radius, abs=1e-6)  # on the surface itself
    normal = start(s) / radius
    cosine = np.einsum("ij,ij->i", headings(s), normal)
    assert cosine.min() > 0.0  # none into the disc
    assert flux(s).sum() == pytest.approx(rays, rel=5e-3)
    assert uniform(np.arctan2(*start(s).T[::-1]), -math.pi, math.pi)
    # Lambert: brightness proportional to the cosine, so the sine is spread evenly.
    sine = normal[:, 0] * headings(s)[:, 1] - normal[:, 1] * headings(s)[:, 0]
    assert uniform(sine, -1.0, 1.0)


def test_glowing_ellipse_shines_evenly_along_its_length():
    """Light per unit length is the same everywhere, although the ellipse is not traced by arc length."""
    rays, a, b = 200_000, 0.8, 0.25
    shape = {
        "type": "ellipse",
        "center": [0.0, 0.0],
        "semi_a": a,
        "semi_b": b,
        "rotation": 0.0,
        "material_id": "glow",
    }
    s = paths(GLOW, [shape], [], rays=rays, depth=2)
    assert (start(s)[:, 0] / a) ** 2 + (start(s)[:, 1] / b) ** 2 == pytest.approx(1.0, abs=1e-5)
    assert flux(s).sum() == pytest.approx(rays, rel=5e-3)
    # Length along the ellipse from its right end, numerically.
    t = np.linspace(0.0, 2.0 * math.pi, 200_001)
    along = np.concatenate(
        [[0.0], np.cumsum(np.hypot(np.diff(a * np.cos(t)), np.diff(b * np.sin(t))))]
    )
    where = np.interp(
        np.arctan2(start(s)[:, 1] / b, start(s)[:, 0] / a) % (2.0 * math.pi), t, along
    )
    assert uniform(where, 0.0, along[-1], weights=flux(s))


def traced_boundary(shape: dict, per_curve: int = 100) -> np.ndarray:
    """The outline a shape is traced as, as a fine closed polyline."""
    pieces, closed = _lpt2d.trace_outline(json_shot(GLOW, [shape], []).scene.shapes[0])
    assert closed
    points = []
    for x0, y0, x1, y1, x2, y2, w in pieces:
        p0, p1, p2 = np.array([x0, y0]), np.array([x1, y1]), np.array([x2, y2])
        u = np.linspace(0.0, 1.0, per_curve, endpoint=False)[:, None]
        if w == 0.0:
            points.append(p0 + u * (p2 - p0))
            continue
        b0, b1, b2 = (1.0 - u) ** 2, 2.0 * w * u * (1.0 - u), u**2
        points.append((b0 * p0 + b1 * p1 + b2 * p2) / (b0 + b1 + b2))
    return np.concatenate(points)


@pytest.mark.parametrize("kind", ["rounded star", "smooth star", "path"])
def test_glowing_outline_shines_evenly_along_its_length_and_only_outwards(kind):
    """Straight and curved pieces alike give light in proportion to their length, none of it inwards."""
    rays = 200_000
    shapes = closed_shapes(kind, "glow")
    s = paths(GLOW, shapes, [], rays=rays, depth=2)
    assert flux(s).sum() == pytest.approx(rays, rel=5e-3)
    boundary = traced_boundary(shapes[0])
    edges = np.roll(boundary, -1, axis=0) - boundary
    lengths = np.linalg.norm(edges, axis=1)
    along = np.concatenate([[0.0], np.cumsum(lengths)])
    middles = boundary + 0.5 * edges
    # The edge whose middle is nearest to where each ray starts: least |m|^2 - 2 p.m.
    nearest = np.concatenate(
        [
            ((middles**2).sum(axis=1) - 2.0 * part @ middles.T).argmin(axis=1)
            for part in np.array_split(start(s), 40)
        ]
    )
    edge = edges[nearest] / lengths[nearest, None]
    within = np.clip(
        np.einsum("ij,ij->i", start(s) - boundary[nearest], edge), 0.0, lengths[nearest]
    )
    assert uniform(along[nearest] + within, 0.0, along[-1], weights=flux(s))
    # Outwards: the outline runs counter-clockwise, so its inside is on the left of each edge.
    inwards = edge[:, 0] * headings(s)[:, 1] - edge[:, 1] * headings(s)[:, 0] > 0.01
    assert (
        inwards.mean() < 1e-4
    )  # none, but for a ray at a corner being matched to the wrong side of it


def test_glowing_line_shines_on_both_sides_by_lamberts_law():
    rays = 200_000
    line = {"type": "segment", "a": [-0.5, 0.0], "b": [0.5, 0.0], "material_id": "glow"}
    s = paths(GLOW, [line], [], rays=rays, depth=2)
    assert np.abs(start(s)[:, 1]).max() == 0.0
    assert uniform(start(s)[:, 0], -0.5, 0.5)
    up = headings(s)[:, 1] > 0.0
    assert up.mean() == pytest.approx(0.5, abs=0.005)
    assert uniform(headings(s)[up, 0], -1.0, 1.0)
    assert uniform(headings(s)[~up, 0], -1.0, 1.0)


def test_a_long_outline_is_met_where_the_same_one_in_short_parts_is():
    # Pieces of a long outline are tried in runs, by a circle around each (`GPURun`); those of a
    # short one always. A wave, whole and cut into parts, sends every ray the same way.
    x = np.linspace(-1.5, 1.5, 121)
    points = np.column_stack([x, 0.3 * np.sin(5.0 * x) - 0.6]).tolist()

    def wave(first, last):
        return polygon(points[first : last + 1], "mirror", closed=False) | {"id": f"from {first}"}

    whole, parts = (
        paths({"mirror": material("mirror")}, shapes, [beam((-0.6, 1.0), (0.4, -1.0), 0.6)])
        for shapes in ([wave(0, 120)], [wave(i, i + 20) for i in range(0, 120, 20)])
    )
    assert len(whole) > 40_000  # rays that meet the wave once or more
    # The pieces come in no fixed order.
    whole, parts = (s[np.lexsort(s.T)] for s in (whole, parts))
    np.testing.assert_array_equal(whole, parts)


@pytest.mark.parametrize("turn", [2e-3, 9e-4, 2e-4])
def test_a_nearly_flat_mirror_is_a_curve_and_not_facets(turn):
    """A smooth path through points on a very large circle turns the light a little more all along it.
    `turn` is the angle from one point to the next: traced as facets, the light would come back
    in as many directions as there are facets, with stripes between them."""
    count, step = 17, 0.1
    radius = step / turn
    angles = (np.arange(count) - (count - 1) / 2) * turn
    points = [(float(radius * np.sin(a)), float(radius * (1 - np.cos(a)))) for a in angles]
    sheet = {"id": "sheet", "type": "path", "closed": False, "material_id": "m",
             "vertices": [points[0], *[(*p, "smooth") for p in points[1:-1]], points[-1]]}  # fmt: skip
    shot = json_shot({"m": material("mirror")}, [sheet], [beam((0, 1), (0, -1), 0.6)])
    pieces = trace(shot, 4000)
    back = pieces[pieces[:, 3] > pieces[:, 1]]
    assert len(back) > 3000
    x, d = back[:, 0], back[:, 2:4] - back[:, 0:2]
    # At x the sheet has turned by asin(x / radius), and the light by twice that.
    assert np.abs(np.arctan2(-d[:, 0], d[:, 1]) - 2 * np.arcsin(x / radius)).max() < 0.1 * turn
