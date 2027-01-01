"""Shots and measurements shared by the rendering tests.

Two ways to make a shot. `make_shot` takes the Python scene objects of `anim`.
`json_shot` takes shapes and lights as the dictionaries of the authored JSON
(docs/AUTHORED.md) and goes through the loader, for tests that state every
field of what they trace.
"""

from __future__ import annotations

import json
from functools import cache
from pathlib import Path

import numpy as np
from _aces2 import aces2

import _lpt2d
from anim import Camera2D, Canvas, Look, Scene, Shot, TraceDefaults

ROOT = Path(__file__).resolve().parents[1]

# In a CMake tree the CLI beside the imported module has the same compiler
# and floating-point settings. An installed module has no adjacent CLI.
CLI = Path(_lpt2d.__file__).with_name("lpt2d-cli")
if not CLI.is_file():
    CLI = ROOT / "build" / "lpt2d-cli"

# Invalid in a file and in a session. Only the session can be given infinities and NaNs.
INVALID_LOOKS = [
    (dict(warmth=1.1), "warmth"),
    (dict(shadows=-2.01), "shadows"),
    (dict(highlights=3.01), "highlights"),
    (dict(curve=[0.3, 0.3, 0.75]), "curve"),
    (dict(curve=[0.4, 0.3, 0.8]), "curve"),
    (dict(curve=[0.1, 0.3, 1.0]), "curve"),
    (dict(shadow_tone=[0.75, 0.75]), "shadow_tone"),
    (dict(depth=-0.1), "depth must be >= 0"),
    (dict(color=-1.0), "color must be >= 0"),
    (dict(white=0.0), "white must be > 0"),
    (dict(white_softness=0.0), "white_softness must be > 0"),
    (dict(glow=-1.0), "glow must be >= 0"),
    (dict(glow_spread=1.5), "glow_spread must be between 0 and 1"),
    (dict(background=[0.0, 2.0, 0.0]), "background"),
]

WHITE_COLOUR = [1.0, 1.0, 1.0]
# Every field of each kind of material (docs/AUTHORED.md), at the value that does the least.
MATERIALS = {
    "glass": {
        "ior": 1.5,
        "dispersion": 0.0,
        "absorption": 0.0,
        "color": WHITE_COLOUR,
        "roughness": 0.0,
    },
    "mirror": {"reflectance": 1.0, "color": WHITE_COLOUR, "roughness": 0.0},
    "splitter": {"reflectance": 0.5, "color": WHITE_COLOUR, "roughness": 0.0},
    "diffuse": {"reflectance": 1.0, "color": WHITE_COLOUR},
    "absorber": {"color": WHITE_COLOUR},
}


def material(kind: str, **fields) -> dict:
    """A material of a kind as authored JSON: `material("glass", ior=1.6)`."""
    return {"type": kind, **MATERIALS[kind], "emission": 0.0, "fill": 0.0, **fields}


def scene_json(name: str) -> dict:
    """A built-in scene as a document that can be changed."""
    doc = json.loads((ROOT / "scenes" / f"{name}.json").read_text())
    del doc["trace"]["denoise"]  # what is measured is what is traced
    return doc


def load_json(doc: dict) -> _lpt2d.Shot:
    return _lpt2d.load_shot_json_string(json.dumps(doc))


def scene_shot(name: str, mutate=None, rays: int = 400_000, size=(480, 270)):
    """A built-in scene at a test's size and ray count, `mutate` applied to its document first."""
    doc = scene_json(name)
    doc["canvas"] = {"width": size[0], "height": size[1]}
    doc["trace"]["rays"] = rays
    if mutate:
        mutate(doc)
    return load_json(doc)


def json_shot(
    materials: dict,
    shapes: list,
    lights: list,
    *,
    bounds=(-1.0, -1.0, 1.0, 1.0),
    size=(160, 160),
    rays: int = 300_000,
    depth: int = 12,
    **trace,
) -> _lpt2d.Shot:
    """A shot of `bounds` with the default look. Shapes are given ids, so they need none."""
    doc = scene_json("ring")  # for its look and trace blocks, which are the defaults
    shapes = [{**shape, "id": f"shape_{i}"} for i, shape in enumerate(shapes)]
    doc.update(materials=materials, shapes=shapes, lights=lights, groups=[])
    doc["camera"] = {"bounds": list(bounds)}
    doc["canvas"] = {"width": size[0], "height": size[1]}
    doc["trace"].update(rays=rays, depth=depth, **trace)
    return load_json(doc)


def make_shot(
    shapes=(),
    lights=(),
    materials=None,
    *,
    groups=(),
    rays=300_000,
    size=(160, 160),
    bounces=12,
    **look,
) -> Shot:
    """A shot of the square [-1, 1] x [-1, 1]; extra keywords are fields of the look."""
    return Shot(
        scene=Scene(
            shapes=list(shapes), lights=list(lights), groups=list(groups), materials=materials or {}
        ),
        camera=Camera2D(bounds=[-1.0, -1.0, 1.0, 1.0]),
        canvas=Canvas(*size),
        look=Look(**look),
        trace=TraceDefaults(rays=rays, depth=bounces, denoise=False),
    )


def render(shot, *, frame: int = 0) -> _lpt2d.RenderResult:
    shot = _cpp(shot)
    session = _lpt2d.RenderSession(shot.canvas.width, shot.canvas.height)
    try:
        return session.render_shot(shot, frame)
    finally:
        session.close()


def _cpp(shot) -> _lpt2d.Shot:
    return shot.to_cpp() if isinstance(shot, Shot) else shot


def light(
    shot, *, frames=(0,), sampling: str | _lpt2d.SamplingPlan | _lpt2d.EarsPlan = "weighted"
) -> np.ndarray:
    """The light of a render before the look: (H, W, 3), linear, per traced ray.

    With several `frames`, one array for each, rendered in one session.
    """
    shot = _cpp(shot)
    session = _lpt2d.RenderSession(shot.canvas.width, shot.canvas.height, sampling=sampling)
    try:
        images = []
        for frame in frames:
            session.render_shot(shot, frame)
            images.append(np.array(session.read_light(), dtype=np.float64))
    finally:
        session.close()
    return images[0] if len(images) == 1 else np.array(images)


@cache
def _paths_session(sampling):
    return _lpt2d.RenderSession(64, 64, sampling=sampling)


def paths(
    shot, rays: int, *, sampling: str | _lpt2d.SamplingPlan | _lpt2d.EarsPlan = "weighted"
) -> np.ndarray:
    """Straight pieces of traced paths, undrawn: start x, y, end x, y, colour at the start (3) and at
    the end (3), how far behind the start the ray meets its neighbours, and the ray's number."""
    return np.array(_paths_session(sampling).trace_paths(_cpp(shot), rays), dtype=np.float64)


def faded(pieces: np.ndarray, start: np.ndarray, part: np.ndarray) -> np.ndarray:
    """What is left of each piece's first colour, on average over the stretch that begins at
    `start` and is `part` long (both as shares of the piece). In a medium that absorbs, light
    falls along a piece as exp(rate t) from its first colour to its last, every channel alike."""
    first, last = pieces[:, 4:7].sum(axis=1), pieces[:, 7:10].sum(axis=1)
    fades = (last < first) & (first > 0.0)
    # Inspection returns endpoint colours. They cannot recover the optical
    # depth after underflow. Test very dense media by analytic integration.
    rate = np.where(
        fades, np.log(np.maximum(last, 1e-30 * first) / np.where(fades, first, 1.0)), 0.0
    )
    over = rate[:, None] * part
    with np.errstate(divide="ignore", invalid="ignore"):
        mean = np.where(np.abs(over) > 1e-12, np.expm1(over) / over, 1.0)
    return np.exp(rate[:, None] * start) * mean


def exact_light(
    shot,
    rays: int | None = None,
    *,
    sampling: str | _lpt2d.SamplingPlan | _lpt2d.EarsPlan = "weighted",
) -> np.ndarray:
    """What `light(shot)` tends to, with nothing between the rays and the pixels: every piece
    of every path gives each pixel its colour times the length of it inside that pixel, over
    the pixel's area and the number of rays. The same rays as a render of the shot traces, or
    the first `rays` of them.

    Along a piece the colour is its first, falling to its last as light does in a medium that
    absorbs (`faded`).
    """
    shot = _cpp(shot)
    width, height = shot.canvas.width, shot.canvas.height
    frame = shot.camera.bounds
    (x_min, y_min), (x_max, y_max) = frame.min, frame.max
    # The camera's bounds are shown whole, in the middle of a canvas of another shape.
    scale = min(width / (x_max - x_min), height / (y_max - y_min))
    margin = (0.5 * (width - scale * (x_max - x_min)), 0.5 * (height - scale * (y_max - y_min)))
    rays = rays or shot.trace.rays
    pieces = paths(shot, rays, sampling=sampling)
    start = (pieces[:, 0:2] - (x_min, y_min)) * scale + margin
    step = (pieces[:, 2:4] - pieces[:, 0:2]) * scale
    # The part of each piece inside the image, as a range of its parameter (Liang-Barsky).
    low, high = np.zeros(len(pieces)), np.ones(len(pieces))
    with np.errstate(divide="ignore", invalid="ignore"):
        for axis, size in ((0, width), (1, height)):
            a, b = (0.0 - start[:, axis]) / step[:, axis], (size - start[:, axis]) / step[:, axis]
            still = step[:, axis] == 0.0
            inside = (start[:, axis] >= 0.0) & (start[:, axis] <= size)
            low = np.maximum(low, np.where(still, np.where(inside, 0.0, 2.0), np.minimum(a, b)))
            high = np.minimum(high, np.where(still, 1.0, np.maximum(a, b)))
    keep = high > low
    pieces, start, step, low, high = pieces[keep], start[keep], step[keep], low[keep], high[keep]
    length = np.linalg.norm(step, axis=1)
    # Pieces that cross about as many pixel edges are worked together.
    crossings = np.abs(step[:, 0]) + np.abs(step[:, 1])
    order = np.argsort(crossings * (high - low))
    image = np.zeros((height * width, 3))
    for chunk in np.array_split(order, max(1, len(order) // 20_000)):
        s0, d, lo, hi = start[chunk], step[chunk], low[chunk][:, None], high[chunk][:, None]
        cuts = [lo, hi]
        for axis in (0, 1):
            a, b = s0[:, axis] + d[:, axis] * lo[:, 0], s0[:, axis] + d[:, axis] * hi[:, 0]
            first = np.floor(np.minimum(a, b))[:, None] + 1.0
            edges = first + np.arange(int(np.max(np.abs(b - a))) + 2)[None, :]
            with np.errstate(divide="ignore", invalid="ignore"):
                t = (edges - s0[:, axis, None]) / d[:, axis, None]
            cuts.append(
                np.where((t > lo) & (t < hi), t, hi)
            )  # an edge it does not reach adds nothing
        t = np.sort(np.concatenate(cuts, axis=1), axis=1)
        middle, part = 0.5 * (t[:, 1:] + t[:, :-1]), t[:, 1:] - t[:, :-1]
        x = np.clip((s0[:, 0, None] + d[:, 0, None] * middle).astype(np.int64), 0, width - 1)
        y = np.clip((s0[:, 1, None] + d[:, 1, None] * middle).astype(np.int64), 0, height - 1)
        index = ((height - 1 - y) * width + x).ravel()  # the top row first
        weight = part * length[chunk][:, None] * faded(pieces[chunk], t[:, :-1], part)
        for c in range(3):
            colour = pieces[chunk, 4 + c, None]
            image[:, c] += np.bincount(index, (weight * colour).ravel(), minlength=height * width)
    # Each ray carries the intensity of all the lights between them, and a length in pixels over
    # a pixel's area is a length in the world times the scale.
    scene = shot.scene
    assert all(m.emission == 0.0 for m in scene.materials.values()), "lights only"
    assert scene.sky.intensity == 0.0, "lights only"
    lights = [*scene.lights, *(light for group in scene.groups for light in group.lights)]
    # trace_paths reports unit-power rays. The global trace intensity is
    # applied at readout, separately from each lamp's share of the rays.
    power = shot.trace.intensity * sum(light.intensity for light in lights)
    xyz = image * scale * power / rays
    return (xyz @ np.array(_lpt2d.wxyz_to_rgb()).T).reshape(height, width, 3)


def pixels(result: _lpt2d.RenderResult) -> np.ndarray:
    return np.frombuffer(result.pixels, dtype=np.uint8).reshape(result.height, result.width, 3)


LUMINANCE = np.array([0.2126, 0.7152, 0.0722])
# The gaussians of a glow: standard deviation in heights of the frame, share of the light.
CLOSE_GLOW = ((0.0056, 0.5), (0.014, 0.3), (0.031, 0.2))
WIDE_GLOW = ((0.061, 0.6), (0.153, 0.4))


def spread(image: np.ndarray, gaussians) -> np.ndarray:
    """The sum of `image` blurred by each gaussian, exactly; beyond its borders it is mirrored."""
    height = image.shape[0]
    tile = np.concatenate([image, image[::-1]], 0)
    tile = np.concatenate([tile, tile[:, ::-1]], 1)
    h, w = tile.shape[:2]
    f2 = np.fft.fftfreq(h)[:, None] ** 2 + np.fft.rfftfreq(w)[None] ** 2
    kernel = sum(
        share * np.exp(-2.0 * (np.pi * size * height) ** 2 * f2) for size, share in gaussians
    )
    blurred = np.fft.irfft2(
        np.fft.rfft2(tile, axes=(0, 1)) * kernel[..., None], s=(h, w), axes=(0, 1)
    )
    return np.maximum(blurred[:height, : image.shape[1]], 0.0)


def easing(share: np.ndarray) -> np.ndarray:
    """A colour's way from grey, 1 being the edge of the gamut: kept up to 0.75, slowed, on the edge from 1.25."""
    late = np.clip(share - 0.75, 0.0, 0.5)
    return np.where(late == 0.0, 1.0, (np.minimum(share, 1.25) - late**2) / np.maximum(share, 0.75))


def smoothstep(low, high, x):
    t = np.clip((x - low) / (high - low), 0.0, 1.0)
    return t**2 * (3 - 2 * t)


def brightness(x, curve):
    """Hermite interpolation through the three handles with harmonic mean slopes."""
    y = np.array([0.0, *curve, 1.0])
    d = np.diff(y)
    m = np.r_[d[0], 2 / (1 / d[:-1] + 1 / d[1:]), d[-1]]
    i = np.minimum((4 * x).astype(int), 3)
    t = 4 * x - i
    return y[i] + d[i] * smoothstep(0, 1, t) + t * (1 - t) * ((1 - t) * m[i] - t * m[i + 1])


def tone(point):
    angles = np.arange(3) * (2 * np.pi / 3)
    rgb = point[0] * np.cos(angles) + point[1] * np.sin(angles)
    return rgb - rgb @ LUMINANCE


def agx(c):
    """Sobotka AgX Base, input linear BT.709, undo the sRGB view's 2.2 power."""
    inset = c @ [
        [0.842479062253094, 0.0423282422610123, 0.0423756549057051],
        [0.0784335999999992, 0.878468636469772, 0.0784336],
        [0.0792237451477643, 0.0791661274605434, 0.879142973793104],
    ]
    x = np.clip((np.log2(np.maximum(inset, 1e-10)) + 12.47393) / 16.499999, 0, 1)
    pivot = 10 / 16.5
    power = np.where(x < pivot, 3, 3.25)
    edge = np.where(x < pivot, pivot, 1 - pivot)
    scale = (0.5**-power - (2 * edge) ** -power) ** (-1 / power)
    d = 2 * (x - pivot)
    return np.clip(0.5 + d / (1 + (abs(d) / scale) ** power) ** (1 / power), 0, 1) ** 2.2


def neutral(c):
    """Khronos PBR Neutral specification, linear Rec.709 in and out."""
    x = c.min(-1, keepdims=True)
    c = c - np.where(x <= 0.08, x - x**2 / 0.16, 0.04)
    peak = c.max(-1, keepdims=True)
    p = np.maximum(0.76, peak)
    compressed = 1 - 0.24**2 / (p - 0.52)
    g = 1 / (1 + 0.15 * (p - compressed))
    return np.where(peak <= 0.76, c, compressed * (c / p * g + 1 - g))


def develop(c, look):
    """Depth and film response. Gains match 18% grey at the default depth."""
    if look.style == "film":
        stops = np.log2(np.maximum(c @ LUMINANCE, 1e-6)) - np.log2(look.white)
        c = c * np.exp2(2.5 * smoothstep(0, 1, stops / look.white_softness + 0.4))[..., None]
    c = c * c / (c + max(look.depth, 1e-5))
    if look.style == "agx":
        return agx(c * 0.67746118)
    if look.style == "aces2":
        return aces2(c * 1.54814901)
    if look.style == "neutral":
        return neutral(c * 1.16167142)
    c = 0.18 * (c / 0.18) ** 1.05
    y = c * (1.0 + c / look.white**2) / (1.0 + c)
    return y / (1.0 + y**8) ** 0.125


def shown(light: np.ndarray, look: Look, fill: np.ndarray | float = 0.0) -> np.ndarray:
    """What the display stage (postprocess.frag) makes of light, in levels of 0 to 255 before they
    are dithered and rounded. Written from what each step means, in double precision."""
    # A colour outside the display's gamut goes towards grey, gently, until no channel is negative.
    grey = np.maximum(light @ LUMINANCE, 0.0)[..., None]
    share = (grey - light.min(-1, keepdims=True)) / np.maximum(grey, 1e-12)
    c = np.maximum(grey + (light - grey) * easing(share), 0.0)
    balance = np.exp2([look.warmth, -look.tint, -look.warmth])
    c = (c + fill) * 2.0**look.exposure * balance / (balance @ LUMINANCE)
    c = np.minimum(c, 1e10)
    if look.glow > 0.0:
        most = c.max(-1, keepdims=True)
        excess = np.maximum(c - 1.0, 0.0) * np.minimum(1.0, 40.0 / np.maximum(most, 1e-6))
        close, wide = spread(excess, CLOSE_GLOW), spread(excess, WIDE_GLOW)
        c = c + look.glow * ((1.0 - look.glow_spread) * 1.2 * close + look.glow_spread * 2.0 * wide)
    ev = np.log2(np.maximum(c @ LUMINANCE, 1e-6))
    gain = look.shadows * (1 - smoothstep(-6, -2, ev)) + look.highlights * smoothstep(-2, 3, ev)
    c = c * np.exp2(gain)[..., None]
    c = develop(np.minimum(c, 1e12), look)
    # Colour, and into the gamut along the line to grey.
    grey = np.clip(c @ LUMINANCE, 0.0, 1.0)[..., None]
    away = (c - grey) * look.color
    bend = 4 * np.max(np.abs(np.array(look.curve) - Look().curve))
    if bend:
        mapped = brightness(np.sqrt(grey), look.curve) ** 2
        away = away * mapped / np.maximum(grey, 1e-20)
        grey = mapped
    high = smoothstep(0.25, 0.8, np.sqrt(grey))
    offset = (1 - high) * tone(look.shadow_tone) + high * tone(look.highlight_tone)
    away += grey * (1 - grey) * offset
    share = np.maximum(away / np.maximum(1.0 - grey, 1e-6), -away / np.maximum(grey, 1e-6))
    # Round the maximum where two or three channels compete at the display edge.
    grade = np.linalg.norm([bend, look.warmth, look.tint]) + np.abs(gain)[..., None]
    grade += np.linalg.norm(offset, axis=-1, keepdims=True)
    minimum = 0.0 if look.style == "film" else 0.1
    w = minimum + (0.4 - minimum) * smoothstep(0, 0.4, grade)
    lo, mid, hi = np.split(np.sort(share, axis=-1), 3, axis=-1)
    two = np.maximum(0, w - (hi - mid))
    three = np.maximum(0, w - (hi + mid - 2 * lo))
    distance = hi + (3 * two**2 + three**2) / np.maximum(12 * w, 1e-20)
    c = np.clip(grey + away * easing(distance), 0.0, 1.0)
    c = c + np.array(look.background) * (1.0 - c)
    c = np.where(c <= 0.0031308, 12.92 * c, 1.055 * np.maximum(c, 1e-9) ** (1.0 / 2.4) - 0.055)
    return 255.0 * look.opacity * c


def unshown(levels: np.ndarray, look: Look) -> np.ndarray:
    """The grey light a grey of that level (0 to 255) shows, not exposed: `shown` backwards, a
    glow being light like any other."""
    grey = np.concatenate([[0.0], np.geomspace(1e-6, 1e3, 20_000)])
    ramp = shown(np.repeat(grey[:, None], 3, axis=1), look.with_overrides(glow=0.0))[:, 1]
    return np.interp(levels, ramp, grey)


def headings(pieces: np.ndarray) -> np.ndarray:
    d = pieces[:, 2:4] - pieces[:, 0:2]
    return d / np.linalg.norm(d, axis=1, keepdims=True)


def flux(pieces: np.ndarray) -> np.ndarray:
    """What each piece carries where it starts; a ray of white light sets out with 1."""
    return pieces[:, 4:7].mean(axis=1)
