"""Quad drawing against line-space accumulation on the authored scenes.

Both paths trace exactly the same rays; only how segments become pixels
differs. Reports frame time and fidelity (evaluation.compare_render_results).

Run: python experiments/rhrc/compare_linespace.py [--rays N] [--out DIR] [scene.json ...]
"""

from __future__ import annotations

import argparse
import os
import sys
from pathlib import Path

from gpu import gpu_env

tuning = {k: v for k, v in os.environ.items() if k.startswith("LPT2D_")}
os.environ.clear()
os.environ.update(gpu_env())
os.environ.update(tuning)  # LPT2D_LINESPACE_LMAX, LPT2D_LINESPACE_FLUSH
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

import _lpt2d as lp  # noqa: E402
from evaluation import compare_render_results  # noqa: E402


def render(path: Path, linespace: bool, rays: int | None, repeats: int):
    os.environ["LPT2D_LINESPACE"] = "1" if linespace else "0"
    shot = lp.load_shot(str(path))
    if rays:
        shot.trace.rays = rays
    session = lp.RenderSession(shot.canvas.width, shot.canvas.height)
    session.render_shot(shot)  # warm up
    results = [session.render_shot(shot) for _ in range(repeats)]
    return min(results, key=lambda r: r.time_ms)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("scenes", nargs="*", type=Path)
    ap.add_argument("--rays", type=int, default=None)
    ap.add_argument("--repeats", type=int, default=2)
    ap.add_argument("--out", type=Path, default=None)
    args = ap.parse_args()
    paths = args.scenes or sorted((ROOT / "scenes").glob("*.json"))

    print(f"{'scene':<16}{'quads ms':>10}{'linespace ms':>14}{'speedup':>9}{'PSNR dB':>9}{'SSIM':>8}  verdict")
    for path in paths:
        quads = render(path, False, args.rays, args.repeats)
        lines = render(path, True, args.rays, args.repeats)
        cmp = compare_render_results(quads, lines)
        print(
            f"{path.stem:<16}{quads.time_ms:>10.0f}{lines.time_ms:>14.0f}{quads.time_ms / lines.time_ms:>9.1f}"
            f"{cmp.psnr:>9.1f}{cmp.ssim:>8.4f}  {cmp.verdict.value}"
        )
        if args.out:
            from PIL import Image

            args.out.mkdir(parents=True, exist_ok=True)
            for name, r in (("quads", quads), ("linespace", lines)):
                Image.frombytes("RGB", (r.width, r.height), bytes(r.pixels)).save(args.out / f"{path.stem}_{name}.png")


if __name__ == "__main__":
    main()
