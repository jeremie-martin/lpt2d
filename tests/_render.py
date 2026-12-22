"""Shots and measurements shared by the rendering tests."""

from __future__ import annotations

import numpy as np

import _lpt2d
from anim import Camera2D, Canvas, Look, Scene, Shot, TraceDefaults


def make_shot(
    shapes=(), lights=(), materials=None, *, groups=(), rays=300_000, size=(160, 160), depth=12, **look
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


def render(shot: Shot, *, frame: int = 0, analyze: bool = False, **options) -> _lpt2d.RenderResult:
    session = _lpt2d.RenderSession(shot.canvas.width, shot.canvas.height, **options)
    try:
        return session.render_shot(shot.to_cpp(), frame, analyze)
    finally:
        session.close()


def light(shot: Shot, **options) -> np.ndarray:
    """The light of a render before the look: (H, W, 3), linear, per traced ray."""
    session = _lpt2d.RenderSession(shot.canvas.width, shot.canvas.height, **options)
    try:
        session.render_shot(shot.to_cpp())
        return np.array(session.read_light(), dtype=np.float64)
    finally:
        session.close()


def paths(shot: Shot, rays: int) -> np.ndarray:
    """Straight pieces of traced paths: start x, y, end x, y, colour at the start, at the end."""
    session = _lpt2d.RenderSession(64, 64, line_space=False)
    try:
        return np.array(session.trace_paths(shot.to_cpp(), rays), dtype=np.float64)
    finally:
        session.close()


def pixels(result: _lpt2d.RenderResult) -> np.ndarray:
    return np.frombuffer(result.pixels, dtype=np.uint8).reshape(result.height, result.width, 3)


def headings(pieces: np.ndarray) -> np.ndarray:
    d = pieces[:, 2:4] - pieces[:, 0:2]
    return d / np.linalg.norm(d, axis=1, keepdims=True)


def flux(pieces: np.ndarray) -> np.ndarray:
    """What each piece carries where it starts; a ray of white light sets out with 1."""
    return pieces[:, 4:7].mean(axis=1)
