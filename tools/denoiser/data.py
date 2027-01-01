"""Make what the denoiser is trained on: the light of shots with few rays, and with very many.

python tools/denoiser/data.py data/train shots/*.json
python tools/denoiser/data.py data/held_back other_shots/*.json --whole

One file a shot. `s_N` is the light of N rays, `t1` and `t2` that of many, all from different rays, in units of
the display's white (linear sRGB times the look's exposure) as half floats; `bodies` the number of the bodies a
pixel is in; `a_ray` what one ray would bring if it were the only one (divide by N). Crops of 384 pixels
unless `--whole`. What is there already, of the
same shot and settings, is not made again, and several runs can share a folder: also on
several machines, each with its `--part I/N`, from `0/N` on.
"""

from __future__ import annotations

import argparse
import hashlib
from pathlib import Path

import numpy as np

import _lpt2d
from anim import Shot

CROP, CROPS = 384, 6


def light_of(session, shot: Shot, rays: int, frame: int) -> tuple[np.ndarray, np.ndarray, float]:
    shot.trace.rays = rays
    session.trace_shot(shot.to_cpp(), frame)
    bodies, a_ray = session.denoiser_input()
    light = np.array(session.read_light()) * 2.0**shot.look.exposure
    return light, np.array(bodies), a_ray * rays * 2.0**shot.look.exposure


def held(light: np.ndarray) -> np.ndarray:
    """As half floats. What is beyond them is dimmed to fit, its colour kept, as denoise.comp does."""
    most = np.abs(light).max(-1, keepdims=True)
    return (light * np.minimum(1, 6e4 / np.maximum(most, 1e-30))).astype(np.float16)


def made_from(path: Path, *settings) -> np.ndarray:
    """The shot a file is of, and how it was made."""
    return np.array([hashlib.sha256(path.read_bytes()).hexdigest(), repr(settings)])


def make(path: Path, to: Path, budgets: list[int], target: int, size, whole: bool) -> None:
    shot = Shot.load(path)
    if size:
        shot.canvas.width, shot.canvas.height = size
    if not whole and min(shot.canvas.width, shot.canvas.height) < CROP:
        raise ValueError(f"it is smaller than a crop, {CROP} pixels")
    shot.trace.seed_mode, shot.trace.denoise = "decorrelated", True
    # With the default sampler: what the denoiser will see.
    session = _lpt2d.RenderSession(shot.canvas.width, shot.canvas.height)
    chance = np.random.default_rng(int(hashlib.sha256(path.read_bytes()).hexdigest()[:8], 16))
    frame = int(chance.integers(1000, 1_000_000))

    made = {}
    for name, rays in [("t1", target), ("t2", target), *((f"s_{n}", n) for n in budgets)]:
        frame += 1
        light, bodies, a_ray = light_of(session, shot, rays, frame)
        if not a_ray:
            raise ValueError("there is no light in it")
        made[name] = held(light)
    made["bodies"] = bodies.astype(np.uint16)
    session.close()

    if not whole:
        # Where something happens more often than where nothing does.
        seen = np.log1p(np.abs(made["t1"].astype(np.float32)) * 8).sum(2)
        corners = []
        for _ in range(CROPS):
            tries = [
                (
                    int(chance.integers(0, shot.canvas.height - CROP + 1)),
                    int(chance.integers(0, shot.canvas.width - CROP + 1)),
                )
                for _ in range(3)
            ]
            corners.append(
                max(tries, key=lambda c: seen[c[0] : c[0] + CROP, c[1] : c[1] + CROP].std())
            )
        made = {
            k: np.stack([v[y : y + CROP, x : x + CROP] for y, x in corners])
            for k, v in made.items()
        }
    part = to.with_suffix(".part.npz")
    a_ray = np.array([a_ray], np.float64)
    key = made_from(path, budgets, target, size, whole)
    # Not compressed: train.py maps it.
    np.savez(part, **made, a_ray=a_ray, made_from=key, path=str(path.resolve()))
    part.rename(to)


def main() -> None:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawTextHelpFormatter
    )
    parser.add_argument("to", type=Path)
    parser.add_argument("shots", type=Path, nargs="+")
    parser.add_argument(
        "--rays", type=int, nargs="+", default=[32_000, 125_000, 500_000, 2_000_000]
    )
    parser.add_argument(
        "--target", type=int, default=16_000_000, help="rays of each of the two targets"
    )
    parser.add_argument("--size", help="such as 1920x1080, instead of the shot's")
    parser.add_argument("--whole", action="store_true", help="no crops: to judge with")
    parser.add_argument(
        "--part", default="0/1", help="I/N: every N-th shot from the I-th, the first being 0"
    )
    args = parser.parse_args()
    args.to.mkdir(parents=True, exist_ok=True)
    if len({p.stem for p in args.shots}) < len(args.shots):
        parser.error("two shots have the same file name, which names what is made")
    first, every = map(int, args.part.split("/"))
    if not 0 <= first < every:
        parser.error(f"--part {args.part}: the parts are 0/{every} to {every - 1}/{every}")
    size = tuple(map(int, args.size.split("x"))) if args.size else None
    for path in args.shots[first::every]:
        to = args.to / f"{path.stem}.npz"
        try:
            if to.exists():
                wanted = made_from(path, args.rays, args.target, size, args.whole)
                with np.load(to) as there:
                    if np.array_equal(there["made_from"], wanted):
                        continue
                    of = str(there.get("path", path.resolve()))
                    if there["made_from"][0] != wanted[0] and of != str(path.resolve()):
                        raise ValueError(f"{to} is of another shot, {of}")
            make(path, to, args.rays, args.target, size, args.whole)
            print(path.stem, flush=True)
        except (ValueError, RuntimeError) as fault:
            print(f"{path.stem}: left out, {fault}", flush=True)


if __name__ == "__main__":
    main()
