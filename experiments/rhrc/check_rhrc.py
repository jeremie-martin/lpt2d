"""Checks for the R-HRC port.

1. The merge matches a literal NumPy transcription of the published code.
2. The hand-written downward pass is the gradient of E (finite differences;
   E is quadratic in emission, so central differences are exact).
3. The fluence matches a brute-force ray march on an occluder scene.

Run: python experiments/rhrc/check_rhrc.py
"""

from __future__ import annotations

import math
import time

import numpy as np

from rhrc import _energy_grad, fluence


def _energy_literal(e, opacity):
    """Line-for-line transcription of the published `energy`."""
    cone = lambda L, D: math.atan(min(1, (D + 0.5) / L)) - math.atan(max(-1, (D - 0.5) / L))
    over = lambda p, q: np.stack([q[0] + q[2] * p[0], p[1] + p[2] * q[1], p[2] * q[2]])
    half = np.pad(np.stack([e, e, 1 - opacity]), ((0, 0), (0, 0), (0, 1)))
    rays = {
        r: np.stack([half, np.roll(half, -r, -1)], 2).reshape(3, -1, half.shape[-1])
        for r in (-1, 0, 1)
    }
    total, L = 0.0, 1
    while L <= len(e):
        joins = [
            (D, rays[a][:, ::2], np.roll(rays[D - a][:, 1::2], -a, -1))
            for D in range(-L, L + 1)
            for a in (D // 2, (D + 1) // 2)
        ]
        total += sum(cone(L, D) / 2 * (p[0] * q[1]).sum() for D, p, q in joins)
        rays = {D: sum(over(p, q) for d, p, q in joins if d == D) / 2 for D in range(-L, L + 1)}
        L *= 2
    return total


def reference(emission, opacity, angles=720):
    """Fluence by marching `angles` rays from every cell centre (binary opacity)."""
    H, W = emission.shape
    ys, xs = np.mgrid[0:H, 0:W]
    out = np.zeros((H, W))
    for k in range(angles):
        th = 2 * math.pi * (k + 0.5) / angles
        dx, dy = math.cos(th), math.sin(th)
        alive = np.ones((H, W), bool)
        t = 0.5
        while alive.any() and t < H + W:
            px = np.floor(xs + 0.5 + dx * t).astype(int)
            py = np.floor(ys + 0.5 + dy * t).astype(int)
            inside = (px >= 0) & (px < W) & (py >= 0) & (py < H)
            alive &= inside
            pxc, pyc = np.clip(px, 0, W - 1), np.clip(py, 0, H - 1)
            hit = alive & (opacity[pyc, pxc] > 0)
            out[hit] += emission[pyc, pxc][hit]
            alive &= ~hit
            t += 0.5
    out *= 2 * math.pi / angles
    return np.where(opacity > 0, 2 * math.pi * emission, out)


def test_scene(n=128):
    e = np.zeros((n, n))
    o = np.zeros((n, n))
    ys, xs = np.mgrid[0:n, 0:n]
    light = (xs - n * 0.3) ** 2 + (ys - n * 0.35) ** 2 < (n * 0.04) ** 2
    e[light], o[light] = 1.0, 1.0
    o[(xs - n * 0.55) ** 2 + (ys - n * 0.5) ** 2 < (n * 0.08) ** 2] = 1.0
    o[int(n * 0.7) : int(n * 0.72), int(n * 0.2) : int(n * 0.6)] = 1.0
    o[int(n * 0.15) : int(n * 0.5), int(n * 0.8) : int(n * 0.82)] = 1.0
    return e, o


def main():
    rng = np.random.default_rng(0)
    e = rng.random((16, 16))
    o = (rng.random((16, 16)) < 0.15).astype(float)
    e64, o64 = e.astype(np.float64), o.astype(np.float64)

    E, g = _energy_grad(e64, o64)
    print(f"merge vs literal transcription: {E:.9f} vs {_energy_literal(e64, o64):.9f}")
    assert abs(E - _energy_literal(e64, o64)) < 1e-9 * abs(E)

    worst = 0.0
    for _ in range(40):
        i, j = rng.integers(16, size=2)
        d = np.zeros_like(e64)
        d[i, j] = 0.5
        fd = (_energy_grad(e64 + d, o64)[0] - _energy_grad(e64 - d, o64)[0]) / 1.0
        worst = max(worst, abs(fd - g[i, j]))
    print(f"downward pass vs finite differences: max abs error {worst:.2e}")
    assert worst < 1e-9

    e, o = test_scene(128)
    t = time.perf_counter()
    f = fluence(e, o)
    dt = time.perf_counter() - t
    ref = reference(e, o)
    free = o == 0
    err = np.abs(f - ref)[free]
    print(
        f"128x128 vs brute force: rel RMSE {math.sqrt((err**2).mean()) / ref[free].mean():.3f}, "
        f"mean ratio {f[free].mean() / ref[free].mean():.3f}, R-HRC {dt * 1e3:.0f} ms"
    )


if __name__ == "__main__":
    main()
