"""Shots and measurements shared by the rendering tests.

Two ways to make a shot. `make_shot` takes the Python scene objects of `anim`.
`json_shot` takes shapes and lights as the dictionaries of the authored JSON
(docs/AUTHORED.md) and goes through the loader, for tests that state every
field of what they trace.
"""

from __future__ import annotations

import json
from pathlib import Path

import numpy as np

import _lpt2d
from anim import Camera2D, Canvas, Look, Scene, Shot, TraceDefaults

ROOT = Path(__file__).resolve().parents[1]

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
    "absorber": {},
}


def material(kind: str, **fields) -> dict:
    """A material of a kind as authored JSON: `material("glass", ior=1.6)`."""
    return {"type": kind, **MATERIALS[kind], "emission": 0.0, "fill": 0.0, **fields}


def scene_json(name: str) -> dict:
    """A built-in scene as a document that can be changed."""
    return json.loads((ROOT / "scenes" / f"{name}.json").read_text())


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
    doc = scene_json("prism")  # for its look and trace blocks, which are the defaults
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
    depth=12,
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
        trace=TraceDefaults(rays=rays, depth=depth),
    )


def render(shot, *, frame: int = 0, analyze: bool = False, **options) -> _lpt2d.RenderResult:
    shot = _cpp(shot)
    session = _lpt2d.RenderSession(shot.canvas.width, shot.canvas.height, **options)
    try:
        return session.render_shot(shot, frame, analyze)
    finally:
        session.close()


def _cpp(shot) -> _lpt2d.Shot:
    return shot.to_cpp() if isinstance(shot, Shot) else shot


def light(shot, *, line_space: bool = True, frames=(0,)) -> np.ndarray:
    """The light of a render before the look: (H, W, 3), linear, per traced ray.

    With several `frames`, one array for each, rendered in one session.
    """
    shot = _cpp(shot)
    session = _lpt2d.RenderSession(shot.canvas.width, shot.canvas.height, line_space=line_space)
    try:
        assert session.uses_line_space == line_space
        images = []
        for frame in frames:
            session.render_shot(shot, frame)
            images.append(np.array(session.read_light(), dtype=np.float64))
    finally:
        session.close()
    return images[0] if len(images) == 1 else np.array(images)


_paths_session = None


def paths(shot, rays: int) -> np.ndarray:
    """Straight pieces of traced paths, undrawn: start x, y, end x, y, colour at the start (3) and at
    the end (3), how far behind the start the ray meets its neighbours, and the ray's number."""
    global _paths_session
    if _paths_session is None:
        _paths_session = _lpt2d.RenderSession(64, 64, line_space=False)
    return np.array(_paths_session.trace_paths(_cpp(shot), rays), dtype=np.float64)


def pixels(result: _lpt2d.RenderResult) -> np.ndarray:
    return np.frombuffer(result.pixels, dtype=np.uint8).reshape(result.height, result.width, 3)


def headings(pieces: np.ndarray) -> np.ndarray:
    d = pieces[:, 2:4] - pieces[:, 0:2]
    return d / np.linalg.norm(d, axis=1, keepdims=True)


def flux(pieces: np.ndarray) -> np.ndarray:
    """What each piece carries where it starts; a ray of white light sets out with 1."""
    return pieces[:, 4:7].mean(axis=1)
