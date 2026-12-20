"""Reciprocal Holographic Radiance Cascades (R-HRC), NumPy port.

Source: Orion Reed, https://x.com/OrionReedOne/status/2134462440645808482
(demo: https://orionreed.github.io/radiance/reciprocal-hrc/). The published
reference is 25 lines of PyTorch that define an energy E(emission) and get the
fluence from reverse-mode AD. This port keeps the same upward merge and writes
the downward pass by hand as its exact transpose, so it needs only NumPy.

Input is a pixel grid: `emission` (radiance of each cell) and `opacity`
(0 = empty, 1 = opaque). Output is the fluence at every cell: light arriving
from all directions, with occlusion. There are no surfaces, normals or
materials, so there is no reflection or refraction.

Both grid sides must be powers of two.
"""

from __future__ import annotations

import math

import numpy as np


def _cone(L: int, D: np.ndarray) -> np.ndarray:
    """Angle subtended by slope D/L, clipped to the +-45 degree quadrant."""
    return np.arctan(np.minimum(1.0, (D + 0.5) / L)) - np.arctan(np.maximum(-1.0, (D - 0.5) / L))


def _energy_grad(e: np.ndarray, opacity: np.ndarray) -> tuple[float, np.ndarray]:
    """E(e) for lines running along axis 0 within +-45 degrees, and dE/de.

    A ray is a triple (light leaving its far end, light leaving its near end,
    transmittance). Rays of length L and column offset D are stored as
    rays[D + Lr, component, position along axis 0, column].
    """
    H, W = e.shape
    W1 = W + 1  # one dark opaque column, so column shifts wrap into darkness
    half = np.zeros((3, H, W1), dtype=e.dtype)
    half[0, :, :W] = e
    half[1, :, :W] = e
    half[2, :, :W] = 1.0 - opacity

    rays = np.empty((3, 3, 2 * H, W1), dtype=e.dtype)
    for r in (-1, 0, 1):
        rays[r + 1, :, 0::2] = half
        rays[r + 1, :, 1::2] = np.roll(half, -r, axis=-1)

    cols = np.arange(W1)
    total = 0.0
    tape = []
    L, Lr = 1, 1
    while L <= H:
        D = np.arange(-L, L + 1)
        Ds = np.concatenate([D, D])
        As = np.concatenate([D // 2, (D + 1) // 2])  # the two bent paths
        Bs = Ds - As
        w = (_cone(L, Ds) / 2).astype(e.dtype)[:, None, None]

        P = rays[As + Lr][:, :, 0::2]
        Q = rays[Bs + Lr][:, :, 1::2]
        shift = (cols[None, :] + As[:, None]) % W1
        Q = np.take_along_axis(Q, shift[:, None, None, :], axis=-1)

        P0, P1, P2 = P[:, 0], P[:, 1], P[:, 2]
        Q0, Q1, Q2 = Q[:, 0], Q[:, 1], Q[:, 2]
        total += float((w * P0 * Q1).sum(dtype=np.float64))
        joined = np.stack([Q0 + Q2 * P0, P1 + P2 * Q1, P2 * Q2], axis=1)
        K = len(D)
        tape.append((L, Lr, As, Bs, w, P0, P2, Q1, Q2))
        rays = (joined[:K] + joined[K:]) / 2
        Lr = L
        L *= 2

    # Downward pass: the transpose of the merge above.
    grad = np.zeros((rays.shape[0], 2) + rays.shape[2:], dtype=e.dtype)
    for L, Lr, As, Bs, w, P0, P2, Q1, Q2 in reversed(tape):
        K = 2 * L + 1
        g0 = np.concatenate([grad[:, 0], grad[:, 0]]) / 2
        g1 = np.concatenate([grad[:, 1], grad[:, 1]]) / 2
        gP0 = w * Q1 + g0 * Q2
        gQ1 = w * P0 + g1 * P2
        n = P0.shape[1]
        below = np.zeros((2 * Lr + 1, 2, 2 * n, P0.shape[2]), dtype=e.dtype)
        for k in range(2 * K):
            a, b = As[k] + Lr, Bs[k] + Lr
            below[a, 0, 0::2] += gP0[k]
            below[a, 1, 0::2] += g1[k]
            below[b, 0, 1::2] += np.roll(g0[k], As[k], axis=-1)
            below[b, 1, 1::2] += np.roll(gQ1[k], As[k], axis=-1)
        grad = below

    g_half = np.zeros((2, H, W1), dtype=e.dtype)
    for r in (-1, 0, 1):
        g_half += grad[r + 1, :, 0::2] + np.roll(grad[r + 1, :, 1::2], r, axis=-1)
    return total, (g_half[0] + g_half[1])[:, :W]


def fluence(emission: np.ndarray, opacity: np.ndarray) -> np.ndarray:
    """Fluence at every cell of a (H, W) grid, H and W powers of two."""
    emission = np.ascontiguousarray(emission, dtype=np.float32)
    opacity = np.ascontiguousarray(opacity, dtype=np.float32)
    for n in emission.shape:
        if n & (n - 1):
            raise ValueError(f"grid sides must be powers of two, got {emission.shape}")
    _, g_rows = _energy_grad(emission, opacity)
    _, g_cols = _energy_grad(emission.T, opacity.T)
    return np.where(opacity > 0, 2 * math.pi * emission, (g_rows + g_cols.T) / 2)


def energy(emission: np.ndarray, opacity: np.ndarray) -> float:
    """Total pairwise energy E; fluence is half its gradient."""
    return _energy_grad(emission, opacity)[0] + _energy_grad(emission.T, opacity.T)[0]
