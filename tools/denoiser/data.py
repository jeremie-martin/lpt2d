"""Make what the denoiser is trained on: the light of shots with few rays, and with very many.

python tools/denoiser/data.py data/train shots/*.json
python tools/denoiser/data.py data/judged other_shots/*.json --whole --size 1920x1080 --target 64000000

One file a shot, traced with the default sampler. Crops of it, each of a few rays (`light`) and of
very many (`target`), in units of the display's white (linear sRGB times the look's exposure) as half
floats; `bodies` the number of the bodies a pixel is in; `a_ray` what one ray brings to a pixel it
goes once across. With `--whole`, for judge.py: the whole frame, of very many rays, twice (`t1`, `t2`).

What is there already, of the same shot and settings, is not made again, and several runs can share a
folder, each with its `--part I/N`, from `0/N` on. A shot takes a second or two on a large GPU.
"""

from __future__ import annotations

import argparse
import hashlib
from pathlib import Path

import numpy as np

import _lpt2d
from anim import Shot

CROP, CORNERS = 256, 3  # so many crops of each ray count
FEWEST, MOST, COUNTS = 16_000, 4_000_000, 4  # rays at 1920x1080, spread evenly by their logarithm


def light_of(session, shot: Shot, rays: int, frame: int) -> np.ndarray:
    """As half floats. What is beyond them is dimmed to fit, its colour kept, as denoise.comp does."""
    shot.trace.rays = rays
    session.trace_shot(shot.to_cpp(), frame)
    light = np.array(session.read_light()) * 2.0**shot.look.exposure
    most = np.abs(light).max(-1, keepdims=True)
    return (light * np.minimum(1, 6e4 / np.maximum(most, 1e-30))).astype(np.float16)


def corner_of(seen: np.ndarray, chance: np.random.Generator) -> tuple[slice, slice]:
    """Where something happens more often than where nothing does."""
    tries = [tuple(int(chance.integers(0, n - CROP + 1)) for n in seen.shape) for _ in range(3)]
    crops = [(slice(y, y + CROP), slice(x, x + CROP)) for y, x in tries]
    return max(crops, key=lambda crop: seen[crop].std())


def make(path: Path, sizes: list[tuple[int, int]], target: int, whole: bool) -> dict:
    shot = Shot.load(path)
    chance = np.random.default_rng(int(hashlib.sha256(path.read_bytes()).hexdigest()[:8], 16))
    if sizes:
        shot.canvas.width, shot.canvas.height = sizes[chance.integers(len(sizes))]
    width, height = shot.canvas.width, shot.canvas.height
    shot.trace.seed_mode, shot.trace.denoise = "decorrelated", True
    session = _lpt2d.RenderSession(width, height)
    frame = int(chance.integers(1000, 1_000_000))  # each with other rays
    try:
        many = light_of(session, shot, target, frame)
        bodies, a_ray = session.denoiser_input()
        if not a_ray:
            raise ValueError("there is no light in it")
        bodies, one = np.array(bodies, np.uint16), a_ray * target * 2.0**shot.look.exposure
        if whole:
            return {
                "t1": many,
                "t2": light_of(session, shot, target, frame + 1),
                "bodies": bodies,
            }
        if min(width, height) < CROP:
            raise ValueError(f"it is smaller than a crop, {CROP} pixels")
        seen = np.log1p(np.abs(many.astype(np.float32)) * 8).sum(2)
        crops: dict[str, list] = {"light": [], "target": [], "bodies": [], "a_ray": []}
        for i in range(COUNTS):
            share = (MOST / FEWEST) ** ((i + chance.random()) / COUNTS)
            rays = int(FEWEST * share * width * height / (1920 * 1080))
            few = light_of(session, shot, rays, frame + 1 + i)
            for _ in range(CORNERS):
                crop = corner_of(seen, chance)
                for name, of in (("light", few), ("target", many), ("bodies", bodies)):
                    crops[name].append(of[crop])
                crops["a_ray"].append(one / rays)
        return {name: np.stack(of) for name, of in crops.items()}
    finally:
        session.close()


def size_of(text: str) -> tuple[int, int]:
    width, height = map(int, text.split("x"))
    return width, height


def main() -> None:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawTextHelpFormatter
    )
    parser.add_argument("to", type=Path)
    parser.add_argument("shots", type=Path, nargs="+")
    parser.add_argument(
        "--target", type=int, default=32_000_000, help="how many very many rays are"
    )
    parser.add_argument(
        "--size",
        type=size_of,
        nargs="+",
        default=[],
        help="such as 1920x1080, instead of the shot's; of several each shot gets one",
    )
    parser.add_argument("--whole", action="store_true", help="whole frames: to judge with")
    parser.add_argument("--part", default="0/1", help="I/N: every N-th shot from the I-th")
    args = parser.parse_args()
    args.to.mkdir(parents=True, exist_ok=True)
    if len({p.stem for p in args.shots}) < len(args.shots):
        parser.error("two shots have the same file name, which names what is made")
    first, every = map(int, args.part.split("/"))
    if not 0 <= first < every:
        parser.error(f"--part {args.part}: the parts are 0/{every} to {every - 1}/{every}")
    settings = repr((args.size, args.target, args.whole))
    for path in args.shots[first::every]:
        to = args.to / f"{path.stem}.npz"
        key = np.array([hashlib.sha256(path.read_bytes()).hexdigest(), settings])
        if to.exists():
            with np.load(to) as there:
                if np.array_equal(there["made_from"], key):
                    continue
        try:
            made = make(path, args.size, args.target, args.whole)
        except (ValueError, RuntimeError) as fault:
            print(f"{path.stem}: left out, {fault}", flush=True)
            continue
        part = to.with_suffix(".part.npz")
        np.savez(part, **made, made_from=key)
        part.rename(to)
        print(path.stem, flush=True)


if __name__ == "__main__":
    main()
