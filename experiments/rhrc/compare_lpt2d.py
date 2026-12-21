"""R-HRC against the lpt2d tracer on one scene, in two variants.

`occluders`: a point light with absorbing shapes, the only kind of scene both
renderers can express. `optics`: the same shapes as glass and mirror, which
R-HRC can only see as occluders.

Both images are linear (no tonemap, gamma 1). R-HRC is scaled to lpt2d by a
least-squares fit over unclipped pixels before measuring the difference.

Run: python experiments/rhrc/compare_lpt2d.py [--out DIR]
"""

from __future__ import annotations

import argparse
import math
import os
import time
from pathlib import Path

import numpy as np
from PIL import Image

from gpu import gpu_env
from rhrc import fluence

os.environ.clear()
os.environ.update(gpu_env())
import _lpt2d as lp  # noqa: E402

N = 512
LIGHT = (-0.45, 0.35)
CIRCLE = ((0.1, 0.0), 0.18)
BOXES = [(-0.6, -0.5, 0.2, -0.44), (0.6, -0.1, 0.66, 0.7), (-0.2, 0.55, 0.25, 0.62)]


def shot(variant: str, rays: int) -> lp.Shot:
    materials = {
        "absorber": lp.absorber(),
        "glass": lp.glass(1.5),
        "mirror": lp.opaque_mirror(0.95),
    }
    round_mat, box_mat = ("absorber", "absorber") if variant == "occluders" else ("glass", "mirror")
    shapes = [lp.Circle(material_id=round_mat, center=CIRCLE[0], radius=CIRCLE[1])]
    for x0, y0, x1, y1 in BOXES:
        shapes.append(
            lp.Polygon(material_id=box_mat, vertices=[(x0, y0), (x1, y0), (x1, y1), (x0, y1)])
        )
    scene = lp.Scene(shapes=shapes, lights=[lp.PointLight(pos=LIGHT)], materials=materials)
    look = lp.Look(exposure=-2.5, gamma=1.0, tonemap="none", normalize="rays")
    return lp.Shot(
        name=variant,
        scene=scene,
        camera=lp.Camera2D(bounds=[-1, -1, 1, 1]),
        canvas=lp.Canvas(N, N),
        look=look,
        trace=lp.TraceDefaults(rays=rays, batch=min(rays, 200_000)),
    )


def grids() -> tuple[np.ndarray, np.ndarray]:
    """Emission and opacity for the scene, row 0 at the top (y = +1)."""
    c = (np.arange(N) + 0.5) / N * 2 - 1
    x, y = np.meshgrid(c, -c)
    opacity = np.zeros((N, N), np.float32)
    opacity[(x - CIRCLE[0][0]) ** 2 + (y - CIRCLE[0][1]) ** 2 < CIRCLE[1] ** 2] = 1
    for x0, y0, x1, y1 in BOXES:
        opacity[(x > x0) & (x < x1) & (y > y0) & (y < y1)] = 1
    light = (x - LIGHT[0]) ** 2 + (y - LIGHT[1]) ** 2 < (2.5 * 2 / N) ** 2
    opacity[light] = 1
    emission = light.astype(np.float32)
    return emission, opacity


def gray(result) -> np.ndarray:
    a = np.frombuffer(result.pixels, np.uint8).reshape(result.height, result.width, -1)
    return a[..., :3].astype(np.float64).mean(-1) / 255


def timed(fn, repeats=3):
    best, out = math.inf, None
    for _ in range(repeats):
        t = time.perf_counter()
        out = fn()
        best = min(best, (time.perf_counter() - t) * 1e3)
    return out, best


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", type=Path, default=None, help="directory for PNGs")
    args = ap.parse_args()

    emission, opacity = grids()
    f, rhrc_ms = timed(lambda: fluence(emission, opacity))
    print(f"R-HRC {N}x{N} (NumPy, CPU): {rhrc_ms:.0f} ms")

    session = lp.RenderSession(N, N)
    session.render_shot(shot("occluders", 100_000))  # warm up
    free = opacity == 0
    for variant in ("occluders", "optics"):
        ref = gray(session.render_shot(shot(variant, 10_000_000)))
        ok = free & (ref < 0.98)
        scale = (f[ok] * ref[ok]).sum() / (f[ok] ** 2).sum()
        fit = np.clip(f * scale, 0, 1)
        if args.out:
            args.out.mkdir(parents=True, exist_ok=True)
            Image.fromarray((ref * 255).astype(np.uint8)).save(args.out / f"{variant}_lpt2d.png")
            Image.fromarray((fit * 255).astype(np.uint8)).save(args.out / f"{variant}_rhrc.png")
        print(f"\n[{variant}]  (error against lpt2d at 10M rays, light-free pixels)")
        rmse = math.sqrt(((fit - ref)[ok] ** 2).mean())
        print(f"  R-HRC          {rhrc_ms:7.0f} ms   rel RMSE {rmse / ref[ok].mean():.3f}")
        for rays in (10_000_000, 1_000_000, 100_000, 10_000):
            r = session.render_shot(shot(variant, rays))
            times = [session.render_shot(shot(variant, rays)).time_ms for _ in range(3)]
            rmse = math.sqrt(((gray(r) - ref)[ok] ** 2).mean())
            print(f"  lpt2d {rays:>9,} {min(times):7.0f} ms   rel RMSE {rmse / ref[ok].mean():.3f}")


if __name__ == "__main__":
    main()
