"""The denoiser in NumPy (src/shaders/denoise.comp, tools/denoiser/model.py), with the engine's own numbers."""

from __future__ import annotations

import re

import numpy as np
from _render import ROOT


def _numbers() -> tuple[list[int], float, np.ndarray, np.ndarray]:
    text = (ROOT / "src/core/denoise_weights.inc").read_text()

    def after(name: str) -> str:
        return re.search(rf"{name}(?:\[[^=]*)? = ([^;]*);", text)[1]

    found = [re.findall(r"[\d.]+(?:e-?\d+)?", after(k)) for k in ("kPlanes", "kTaps", "kWeights")]
    planes, taps = [int(v) for v in found[0]], np.array(found[1], float).reshape(-1, 2)
    weights = np.array(found[2], np.uint16).view(np.float16).astype(np.float64)
    return planes, float(after("kOwnNoise").rstrip("f")), taps, weights


def _leaky(x: np.ndarray) -> np.ndarray:
    return np.maximum(x, 0.1 * x)


def _blocks(x: np.ndarray, size: int = 4) -> np.ndarray:
    """[h, w, c] as [h / size, w / size, size * size, c]."""
    h, w, c = x.shape
    x = x.reshape(h // size, size, w // size, size, c).transpose(0, 2, 1, 3, 4)
    return x.reshape(h // size, w // size, size * size, c)


def _smooth(x: np.ndarray, h: int, w: int) -> np.ndarray:
    """Four times as large, linear between the middles of the blocks; the first h rows and w columns."""
    for axis, size in ((0, h), (1, w)):
        at = np.clip((np.arange(size) + 0.5) / 4 - 0.5, 0, x.shape[axis] - 1)
        low = at.astype(int)
        high = np.minimum(low + 1, x.shape[axis] - 1)
        part = (at - low).reshape((-1, 1, 1) if axis == 0 else (1, -1, 1))
        x = np.take(x, low, axis) * (1 - part) + np.take(x, high, axis) * part
    return x


def denoised(light: np.ndarray, bodies: np.ndarray, a_ray: float, exposure: float) -> np.ndarray:
    """What `read_light(exposure)` is, from `read_light()` and `denoiser_input()`."""
    planes, own_noise, taps, weights = _numbers()
    at = 0

    def take(*shape: int) -> np.ndarray:
        nonlocal at
        at += int(np.prod(shape))
        return weights[at - int(np.prod(shape)) : at].reshape(shape)

    def convolve(x: np.ndarray, to: int, side: int = 1, stride: int = 1) -> np.ndarray:
        bias, of = take(4 * to), x.shape[2]
        kernel = take(to, of // 4, side, side, 4, 4)  # [out][in][y][x][of the in][of the out]
        kernel = kernel.transpose(2, 3, 1, 4, 0, 5).reshape(side, side, of, 4 * to)
        x = np.pad(x, ((side // 2,) * 2, (side // 2,) * 2, (0, 0)))
        h, w = ((n - side) // stride + 1 for n in x.shape[:2])
        out = np.broadcast_to(bias, (h, w, 4 * to)).copy()
        for dy, dx in np.ndindex(side, side):
            out += x[dy::stride, dx::stride][:h, :w] @ kernel[dy, dx]
        return out

    h, w = light.shape[:2]
    a_ray = a_ray * 2.0**exposure
    image = light.astype(np.float64) * 2.0**exposure
    # The engine keeps half floats: what is beyond them is dimmed to fit, its colour kept.
    image *= np.minimum(1, 6e4 / np.maximum(np.abs(image).max(2, keepdims=True), 1e-30))
    multiple = 4 << (len(planes) - 1)
    fill = ((0, -h % multiple), (0, -w % multiple))
    whole = np.pad(image, (*fill, (0, 0)), "edge")
    labels = np.pad(bodies, fill, "edge")

    # What the network reads, and its first layer.
    cells = _blocks(whole)
    mean = cells.mean(2)
    noise = a_ray * (0.4 * np.abs(mean) + 4e-4)
    total = noise.sum(2, keepdims=True)
    off = cells - mean[:, :, None]
    found = (off**2).sum(3).mean(2)[:, :, None]
    root = np.sign(cells) * (np.sqrt(np.abs(cells) + 1e-3) - np.sqrt(1e-3))
    seen = 2 / np.log(9) * np.sign(root) * np.log1p(8 * np.abs(root))
    edges = np.zeros((*labels.shape, 2))
    edges[:, :-1, 0] = labels[:, 1:] != labels[:, :-1]
    edges[:-1, :, 1] = labels[1:] != labels[:-1]
    differs = np.clip(off / np.sqrt(noise)[:, :, None], -4, 4)
    pixels = np.concatenate([seen, differs, _blocks(edges)], 3)
    of_block = np.concatenate(
        [
            np.log(noise + 1e-12) / 8 + 1,
            np.clip(np.log((found + 1e-12) / (total + 1e-12)), -8, 8) / 4,
        ],
        2,
    )
    x = take(4 * planes[0]) + np.einsum(
        "hwpic,opicd->hwod",
        pixels.reshape(*pixels.shape[:3], 2, 4),
        take(planes[0], 16, 2, 4, 4),
    ).reshape(*mean.shape[:2], -1)
    x = x + np.einsum("hwc,ocd->hwod", of_block, take(planes[0], 4, 4)).reshape(x.shape)
    x = _leaky(x)

    kept = []
    for level, size in enumerate(planes):
        if level:
            x = _leaky(convolve(x, size, 3, 2))
        x = x + _leaky(convolve(x, size, 3))
        kept.append(x)
    for level in reversed(range(len(planes) - 1)):
        x = convolve(x, planes[level]).repeat(2, 0).repeat(2, 1) + kept[level]
        x = x + _leaky(convolve(x, planes[level], 3))
    answer = convolve(x, len(taps))
    assert at == len(weights)

    # The filter it steers.
    scale = np.exp(
        _smooth(0.5 * np.log((total + 1e-12) / (3 * (noise + own_noise * total) + 1e-12)), h, w)
    )
    level = np.log(total[:, :, 0] + 1e-12)
    for i, (corner, side) in enumerate(taps):
        said = answer[:, :, 4 * i : 4 * i + 3].copy()
        said[:, :, 0] = np.clip(said[:, :, 0] - level, -30, 60)
        said[:, :, 1] = np.clip(said[:, :, 1] - 2 * level, -30, 60)
        said = _smooth(said, h, w)
        likeness, straight = np.exp(said[:, :, 0]), np.exp(said[:, :, 1])
        wall = 1 / (1 + np.exp(-said[:, :, 2]))
        new, weight = 4 * image, np.full((h, w), 4.0)
        for across, down, tap in ((-1, -1, corner), (0, -1, side), (1, -1, corner), (-1, 0, side)):
            sides = []
            for sign in (1, -1):
                ys = np.clip(np.arange(h) + sign * (down << i), 0, h - 1)
                xs = np.clip(np.arange(w) + sign * (across << i), 0, w - 1)
                there = image[np.ix_(ys, xs)]
                same = bodies[np.ix_(ys, xs)] == bodies
                sides.append((there, scale * (image - there), same))
            bend = ((sides[0][1] + sides[1][1]) ** 2).sum(2)
            for there, step, same in sides:
                like = np.maximum(
                    np.exp(-likeness * (step**2).sum(2)), 1 / (1 + straight * bend**2)
                )
                like = tap * like * np.where(same, 1, wall)
                new += like[:, :, None] * there
                weight += like
        image = new / weight[:, :, None]
    return image / 2.0**exposure
