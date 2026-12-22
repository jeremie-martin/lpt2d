"""Shots and measurements shared by the rendering tests."""

from __future__ import annotations

import math
from typing import NamedTuple

import numpy as np

import _lpt2d
from anim import Camera2D, Canvas, Look, Scene, Shot, TraceDefaults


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


class Comparison(NamedTuple):
    psnr: float
    ssim: float
    max_diff: int


def _box_mean(image: np.ndarray, size: int) -> np.ndarray:
    """Mean over `size` x `size` windows, for each channel of an (H, W, C) image."""
    windows = np.lib.stride_tricks.sliding_window_view(image, (size, size), axis=(0, 1))
    return windows.mean(axis=(-2, -1))


def compare_pixels(a, b) -> Comparison:
    """PSNR and SSIM between the 8-bit pixels of two `RenderResult`s of the same size."""
    if (a.width, a.height) != (b.width, b.height):
        raise ValueError(f"sizes differ: {a.width}x{a.height} and {b.width}x{b.height}")
    x, y = (
        np.frombuffer(r.pixels, dtype=np.uint8).reshape(r.height, r.width, 3).astype(np.float64)
        for r in (a, b)
    )
    mse = float(np.mean((x - y) ** 2))
    psnr = math.inf if mse == 0.0 else 10.0 * math.log10(255.0**2 / mse)

    # SSIM (Wang et al. 2004) with an 11-pixel box window.
    c1, c2, size = (0.01 * 255.0) ** 2, (0.03 * 255.0) ** 2, 11
    mx, my = _box_mean(x, size), _box_mean(y, size)
    vx, vy = _box_mean(x * x, size) - mx * mx, _box_mean(y * y, size) - my * my
    cov = _box_mean(x * y, size) - mx * my
    ssim = (2 * mx * my + c1) * (2 * cov + c2) / ((mx**2 + my**2 + c1) * (vx + vy + c2))
    return Comparison(psnr, float(ssim.mean()), int(np.abs(x - y).max()))
