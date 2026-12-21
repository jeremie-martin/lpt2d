"""Quad drawing against line-space accumulation on the authored scenes.

Both paths trace exactly the same rays; only how segments become pixels
differs. Reports frame time and fidelity (evaluation.compare_images).

The quad renders are slow, so --cache keeps them (image and time) between
runs; delete the directory after changing anything that affects them.

Run: python experiments/rhrc/compare_linespace.py [--rays N] [--cache DIR] [--out DIR] [scene.json ...]
"""

from __future__ import annotations

import argparse
import os
import sys
from pathlib import Path

import numpy as np
from PIL import Image

from gpu import gpu_env

os.environ.update(gpu_env())
os.environ.pop("DISPLAY", None)
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

import _lpt2d as lp  # noqa: E402
from evaluation.compare import compare_images  # noqa: E402


def render(path: Path, line_space: bool, rays: int | None, repeats: int):
    """Fastest of `repeats` frames after a warm-up: (pixels, milliseconds)."""
    shot = lp.load_shot(str(path))
    if rays:
        shot.trace.rays = rays
    session = lp.RenderSession(shot.canvas.width, shot.canvas.height, line_space=line_space)
    try:
        session.render_shot(shot)  # warm up
        best = min((session.render_shot(shot) for _ in range(repeats)), key=lambda r: r.time_ms)
        pixels = np.frombuffer(best.pixels, np.uint8).reshape(best.height, best.width, 3).copy()
        return pixels, best.time_ms
    finally:
        session.close()


def quads(path: Path, rays: int | None, repeats: int, cache: Path | None):
    if cache is None:
        return render(path, False, rays, repeats)
    image, timing = (
        cache / f"{path.stem}_{rays or 'authored'}.png",
        cache / f"{path.stem}_{rays or 'authored'}.ms",
    )
    if not image.exists():
        cache.mkdir(parents=True, exist_ok=True)
        pixels, ms = render(path, False, rays, repeats)
        Image.fromarray(pixels).save(image)
        timing.write_text(f"{ms}\n")
    return np.asarray(Image.open(image)), float(timing.read_text())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("scenes", nargs="*", type=Path)
    ap.add_argument("--rays", type=int, default=None)
    ap.add_argument("--repeats", type=int, default=2)
    ap.add_argument("--cache", type=Path, default=None, help="keep quad renders here between runs")
    ap.add_argument("--out", type=Path, default=None, help="save both renders of every scene here")
    args = ap.parse_args()
    paths = args.scenes or sorted((ROOT / "scenes").glob("*.json"))

    print(
        f"{'scene':<16}{'quads ms':>10}{'linespace ms':>14}{'speedup':>9}{'PSNR dB':>9}{'SSIM':>8}{'max diff':>10}  verdict"
    )
    for path in paths:
        a, a_ms = quads(path, args.rays, args.repeats, args.cache)
        b, b_ms = render(path, True, args.rays, args.repeats)
        cmp = compare_images(a, b)
        print(
            f"{path.stem:<16}{a_ms:>10.0f}{b_ms:>14.0f}{a_ms / b_ms:>9.1f}"
            f"{cmp.psnr:>9.1f}{cmp.ssim:>8.4f}{cmp.max_diff:>10}  {cmp.verdict.value}",
            flush=True,
        )
        if args.out:
            args.out.mkdir(parents=True, exist_ok=True)
            Image.fromarray(a).save(args.out / f"{path.stem}_quads.png")
            Image.fromarray(b).save(args.out / f"{path.stem}_linespace.png")


if __name__ == "__main__":
    main()
