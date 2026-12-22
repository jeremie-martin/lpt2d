"""PSNR and SSIM between two 8-bit renders, for `tests/test_line_space.py`.

Accuracy proper is measured on the light itself, against the same rays drawn
at four times the resolution: see `tests/test_light_transport.py`.
"""

from __future__ import annotations

import math
from typing import NamedTuple

import numpy as np


class Comparison(NamedTuple):
    psnr: float
    ssim: float
    max_diff: int


def _box_mean(image: np.ndarray, size: int) -> np.ndarray:
    """Mean over `size` x `size` windows, for each channel of an (H, W, C) image."""
    windows = np.lib.stride_tricks.sliding_window_view(image, (size, size), axis=(0, 1))
    return windows.mean(axis=(-2, -1))


def compare_render_results(a, b) -> Comparison:
    """Compare the pixels of two `RenderResult`s of the same size."""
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
