"""R-HRC against the lpt2d tracer on the repo's authored scenes.

Each shot is rendered by lpt2d (linear output) and rasterised to an emission
and opacity grid for R-HRC. The grid can only say "glows" or "blocks", so the
mapping is necessarily lossy:

- point and segment lights become glowing opaque pixels;
- a projector becomes a glowing dot, because grid emitters have no direction;
- glass becomes empty space, because the grid cannot bend light;
- every other surface (mirror, diffuse, absorber) becomes a dark occluder.

R-HRC is scaled to lpt2d by a least-squares fit before measuring the error.

Run: python experiments/rhrc/compare_scenes.py [--out DIR] [scene.json ...]
"""

from __future__ import annotations

import argparse
import json
import math
import os
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

from gpu import fluence_gpu, gpu_env

os.environ.clear()
os.environ.update(gpu_env())
import _lpt2d as lp  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
N = 1024
SS = 2  # supersampling of the rasteriser


def is_glass(m: dict) -> bool:
    return m["transmission"] >= 0.5 and m["metallic"] < 0.5


def transform(points, group):
    if group is None:
        return points
    t = group["transform"]
    c, s = math.cos(t["rotate"]), math.sin(t["rotate"])
    sx, sy = t["scale"]
    tx, ty = t["translate"]
    return [(c * x * sx - s * y * sy + tx, s * x * sx + c * y * sy + ty) for x, y in points]


def outline(shape) -> tuple[list[tuple[float, float]], bool]:
    """World-space polyline of a shape and whether it encloses an area."""
    kind = shape["type"]
    if kind == "segment":
        return [tuple(shape["a"]), tuple(shape["b"])], False
    if kind in ("polygon", "path"):
        pts = [tuple(p) for p in shape.get("vertices", shape.get("points", []))]
        return pts, kind == "polygon" or shape.get("closed", False)
    if kind == "bezier":
        p0, p1, p2 = (np.array(shape[k]) for k in ("p0", "p1", "p2"))
        ts = np.linspace(0, 1, 65)[:, None]
        return [tuple(p) for p in (1 - ts) ** 2 * p0 + 2 * ts * (1 - ts) * p1 + ts**2 * p2], False
    cx, cy = shape["center"]
    if kind == "circle":
        a = np.linspace(0, 2 * math.pi, 257)
        r = shape["radius"]
        return [(cx + r * math.cos(t), cy + r * math.sin(t)) for t in a], True
    if kind == "arc":
        a = shape["angle_start"] + np.linspace(0, shape["sweep"], 129)
        r = shape["radius"]
        return [(cx + r * math.cos(t), cy + r * math.sin(t)) for t in a], False
    if kind == "ellipse":
        a = np.linspace(0, 2 * math.pi, 257)
        c, s = math.cos(shape["rotation"]), math.sin(shape["rotation"])
        pts = [(shape["semi_a"] * math.cos(t), shape["semi_b"] * math.sin(t)) for t in a]
        return [(cx + c * x - s * y, cy + s * x + c * y) for x, y in pts], True
    raise ValueError(f"unknown shape type {kind}")


def rasterise(doc: dict) -> tuple[np.ndarray, np.ndarray, list[str]]:
    """Emission and opacity on an N x N grid spanning the camera's width."""
    x0, y0, x1, y1 = doc["camera"]["bounds"]
    scale = N * SS / (x1 - x0)
    cy = (y0 + y1) / 2
    px = lambda p: ((p[0] - x0) * scale, N * SS / 2 - (p[1] - cy) * scale)
    solid = Image.new("L", (N * SS, N * SS), 0)
    glow = Image.new("F", (N * SS, N * SS), 0.0)
    ds, dg = ImageDraw.Draw(solid), ImageDraw.Draw(glow)
    notes = set()

    items = [(s, None) for s in doc["shapes"]] + [
        (s, g) for g in doc["groups"] for s in g.get("shapes", [])
    ]
    for shape, group in items:
        if is_glass(doc["materials"][shape["material_id"]]):
            notes.add("glass dropped")
            continue
        pts, closed = outline(shape)
        pts = [px(p) for p in transform(pts, group)]
        if closed:
            ds.polygon(pts, fill=255)
        ds.line(pts, fill=255, width=2 * SS)

    lights = [(l, None) for l in doc["lights"]] + [
        (l, g) for g in doc["groups"] for l in g.get("lights", [])
    ]
    for light, group in lights:
        if light["type"] == "segment":
            pts = [px(p) for p in transform([tuple(light["a"]), tuple(light["b"])], group)]
            dg.line(pts, fill=light["intensity"], width=2 * SS)
        else:
            if light["type"] == "projector":
                notes.add("projector as dot")
            (x, y), r = px(transform([tuple(light["position"])], group)[0]), 1.5 * SS
            dg.ellipse([x - r, y - r, x + r, y + r], fill=light["intensity"])

    small = lambda im: np.asarray(im.resize((N, N), Image.BOX), np.float32)
    emission = small(glow)
    opacity = np.maximum(small(solid) / 255 >= 0.5, emission > 0).astype(np.float32)
    return emission, opacity, sorted(notes)


def render_linear(path: Path, height: int, rays: int | None = None):
    """lpt2d render with a linear look, exposure lowered until little clips."""
    shot = lp.load_shot(str(path))
    shot.canvas = lp.Canvas(N, height)
    if rays:
        shot.trace.rays = rays
    session = lp.RenderSession(N, height)
    exposure = shot.look.exposure
    while True:
        shot.look = lp.Look(exposure=exposure, gamma=1.0, tonemap="none", normalize="rays")
        result = session.render_shot(shot)
        px = np.frombuffer(result.pixels, np.uint8).reshape(height, N, -1)[..., :3]
        gray = px.astype(np.float64).mean(-1) / 255
        if (gray > 0.98).mean() < 0.01:
            return gray, result.time_ms, shot.trace.rays
        exposure -= 1.0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("scenes", nargs="*", type=Path)
    ap.add_argument("--out", type=Path, default=None, help="directory for side-by-side PNGs")
    args = ap.parse_args()
    paths = args.scenes or sorted((ROOT / "scenes").glob("*.json")) + [
        ROOT / "evaluation/scenes/solid_surface_gallery.json"
    ]

    print(
        f"{'scene':<24}{'lpt2d ms':>10}{'lpt2d 1M':>10}{'R-HRC ms':>10}{'rel RMSE':>10}{'1M RMSE':>9}  notes"
    )
    for path in paths:
        doc = json.loads(path.read_text())
        x0, y0, x1, y1 = doc["camera"]["bounds"]
        height = min(N, round(N * (y1 - y0) / (x1 - x0) / 2) * 2)
        ref, ref_ms, _ = render_linear(path, height)
        low, low_ms, _ = render_linear(path, height, rays=1_000_000)

        emission, opacity, notes = rasterise(doc)
        f, info = fluence_gpu(emission, opacity)
        top = (N - height) // 2
        f = f[top : top + height, :, 0].astype(np.float64)
        free = opacity[top : top + height] == 0

        ok = free & (ref < 0.98)
        scale = (f[ok] * ref[ok]).sum() / max((f[ok] ** 2).sum(), 1e-12)
        fit = np.clip(f * scale, 0, 1)
        rel = lambda a: math.sqrt(((a - ref)[ok] ** 2).mean()) / max(ref[ok].mean(), 1e-9)
        # The 1M-ray image may have been exposed differently; fit it the same way.
        low = np.clip(low * (low[ok] * ref[ok]).sum() / max((low[ok] ** 2).sum(), 1e-12), 0, 1)
        print(
            f"{path.stem:<24}{ref_ms:>10.0f}{low_ms:>10.0f}{float(info['median_ms']):>10.1f}"
            f"{rel(fit):>10.2f}{rel(low):>9.2f}  {', '.join(notes)}"
        )
        if args.out:
            args.out.mkdir(parents=True, exist_ok=True)
            show = lambda a: (
                255 * np.clip(a / max(np.quantile(ref, 0.995), 1e-6), 0, 1) ** 0.5
            ).astype(np.uint8)
            Image.fromarray(np.hstack([show(ref), show(fit)])).save(args.out / f"{path.stem}.png")


if __name__ == "__main__":
    main()
