"""Train the denoiser on what data.py made.

python tools/denoiser/train.py runs/NAME.pt data/train data/held_back --minutes 60

It is at its best but for a few tenths of a decibel after five minutes on a small GPU. Files that come into
the folder while it runs are taken up. runs/NAME.csv is its curve: decibels on what is held back.
export.py then writes the numbers for the engine.
"""

from __future__ import annotations

import argparse
import copy
import math
import resource
import struct
import threading
import time
import zipfile
from pathlib import Path
from queue import Queue

import numpy as np
import torch
from model import Denoiser, eye
from torch import Tensor
from torch.nn import functional as F


def mapped(path: Path) -> dict[str, np.ndarray]:
    """The arrays of an uncompressed npz without reading them."""
    arrays, whole = {}, np.memmap(path, np.uint8, "r")
    with zipfile.ZipFile(path) as names, open(path, "rb") as file:
        for entry in names.infolist():
            file.seek(entry.header_offset)
            lengths = struct.unpack("<HH", file.read(30)[26:])
            file.seek(entry.header_offset + 30 + sum(lengths))
            np.lib.format.read_magic(file)
            shape, _, kind = np.lib.format.read_array_header_1_0(file)
            start, size = file.tell(), int(np.prod(shape)) * kind.itemsize
            arrays[entry.filename[:-4]] = whole[start : start + size].view(kind).reshape(shape)
    return arrays


def display(x: Tensor) -> Tensor:
    """Light in units of the display's white to about what is seen of it: the film style without a look's own
    settings, which differ from shot to shot."""
    x = x.clamp(-1e3, 1e4)
    grey = (x * x.new_tensor([0.2126, 0.7152, 0.0722]).view(1, 3, 1, 1)).sum(1, keepdim=True)
    grey = grey.clamp(min=2e-3)
    beyond = ((grey - x.amin(1, keepdim=True)) / grey).clamp(min=1)
    x = (grey + (x - grey) / beyond).clamp(min=0)
    x = x * x / (x + 0.024)
    x = x * (1 + x / 4.84) / (1 + x)
    x = x.clamp(max=20)  # white, and white it stays
    x = x / (1 + x**8) ** 0.125
    return torch.where(
        x <= 0.0031308, 12.92 * x, 1.055 * x.clamp(min=0.0031308) ** (1 / 2.4) - 0.055
    )


def difference(made: Tensor, target: Tensor) -> Tensor:
    """What is seen of the error, and of the error in how neighbours differ at three sizes: edges kept,
    grain gone. A little on the light itself, for what is beyond white."""
    a, b = display(made), display(target)
    total = (a - b).abs().mean()
    for size in (1, 2, 4):
        off = F.avg_pool2d(a - b, size)
        total = total + 0.5 * (off.diff(dim=3).abs().mean() + off.diff(dim=2).abs().mean())
    return total + 0.1 * (eye(made) - eye(target)).abs().mean()


class Shots:
    """Random crops from a folder, turned, mirrored, at other exposures and in other hues."""

    def __init__(self, folder: Path, batch: int, crop: int, device: str):
        self.folder, self.batch, self.crop, self.device = folder, batch, crop, device
        self.shots: dict[Path, dict[str, np.ndarray]] = {}
        self.chance = np.random.default_rng()
        self.look_again()
        if not self.shots:
            raise SystemExit(f"{folder} has nothing to train on")
        self.ready: Queue = Queue(4)
        threading.Thread(target=self.keep_looking, daemon=True).start()
        threading.Thread(target=self.fill, daemon=True).start()

    def look_again(self) -> None:
        for path in sorted(self.folder.glob("*.npz")):
            if path not in self.shots and not path.name.endswith(".part.npz"):
                try:
                    self.shots[path] = mapped(path)
                except (OSError, ValueError, zipfile.BadZipFile):
                    print(f"{path.name} is not whole yet", flush=True)
        self.all = list(self.shots.values())

    def next(self) -> tuple[Tensor, Tensor, Tensor, Tensor]:
        made = self.ready.get()
        if isinstance(made, BaseException):
            raise made
        return made

    def keep_looking(self) -> None:
        while True:
            time.sleep(60)
            self.look_again()

    def fill(self) -> None:
        try:
            while True:
                self.ready.put(self.make())
        except BaseException as fault:  # told where it is waited for
            self.ready.put(fault)

    def one(self) -> tuple[np.ndarray, np.ndarray, np.ndarray, float]:
        shot = self.all[self.chance.integers(len(self.all))]
        noisy = self.chance.choice([k for k in shot if k.startswith("s_")])
        which = self.chance.integers(len(shot["t1"]))
        y, x = self.chance.integers(0, shot["t1"].shape[1] - self.crop + 1, 2)
        turn, mirror = self.chance.integers(4), self.chance.integers(2)

        def cut(name: str, kind) -> np.ndarray:
            part = shot[name][which, y : y + self.crop, x : x + self.crop].astype(kind)
            return np.rot90(part[::-1] if mirror else part, turn).copy()

        target = (cut("t1", np.float32) + cut("t2", np.float32)) / 2
        a_ray = float(shot["a_ray"][0]) / int(noisy[2:])
        return cut(noisy, np.float32), target, cut("bodies", np.int32), a_ray

    def make(self) -> tuple[Tensor, Tensor, Tensor, Tensor]:
        light, target, bodies, a_ray = zip(*(self.one() for _ in range(self.batch)), strict=True)
        stops = self.chance.uniform(-1.5, 1.5, (self.batch, 1, 1, 1))
        gain = torch.from_numpy(2.0**stops).float().to(self.device)
        light, target = (
            torch.from_numpy(np.stack(x)).to(self.device).permute(0, 3, 1, 2) * gain
            for x in (light, target)
        )
        if self.chance.random() < 0.3:
            order = torch.from_numpy(self.chance.permutation(3)).to(self.device)
            light, target = light[:, order], target[:, order]
        a_ray = torch.tensor(a_ray, device=self.device).float().view(-1, 1, 1, 1) * gain
        return light, target, torch.from_numpy(np.stack(bodies)).to(self.device)[:, None], a_ray


class HeldBack:
    """How close it comes on shots it does not train on: decibels of the picture, before and after."""

    def __init__(self, folder: Path, device: str):
        self.shots, self.device = (
            [mapped(p) for p in sorted(folder.glob("*.npz")) if not p.name.endswith(".part.npz")],
            device,
        )

    @torch.no_grad()
    def __call__(self, model: Denoiser) -> dict[int, tuple[float, float]]:
        found: dict[int, list[tuple[float, float]]] = {}
        for shot in self.shots:
            middle = tuple(slice(n // 4, n // 4 + n // 2) for n in shot["bodies"].shape)

            def get(name: str, shot=shot, middle=middle) -> Tensor:
                part = np.array(shot[name][middle], np.float32)
                return torch.from_numpy(part).to(self.device).permute(2, 0, 1)[None]

            bodies = torch.from_numpy(np.array(shot["bodies"][middle], np.int32)).to(self.device)
            one, other = display(get("t1")), display(get("t2"))

            def decibels(light: Tensor, one=one, other=other) -> float:
                # The targets are noisy too, but not alike: their noise drops out of the product.
                seen = display(light)
                return -10 * math.log10(max(((seen - one) * (seen - other)).mean().item(), 1e-7))

            for name in shot:
                if name.startswith("s_"):
                    light, rays = get(name), int(name[2:])
                    a_ray = torch.full((1, 1, 1, 1), float(shot["a_ray"][0]) / rays).to(self.device)
                    made = model(light, bodies[None, None], a_ray)
                    found.setdefault(rays, []).append((decibels(light), decibels(made)))
        return {rays: tuple(np.mean(v, 0)) for rays, v in sorted(found.items())}


def main() -> None:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawTextHelpFormatter
    )
    parser.add_argument("to", type=Path)
    parser.add_argument("train", type=Path)
    parser.add_argument("held_back", type=Path)
    parser.add_argument("--minutes", type=float, default=60)
    parser.add_argument("--rate", type=float, default=2e-3)
    parser.add_argument("--batch", type=int, default=6)
    parser.add_argument("--crop", type=int, default=160)
    parser.add_argument("--start", type=Path, help="a model to go on from")
    args = parser.parse_args()
    # Every shot stays open.
    most = resource.getrlimit(resource.RLIMIT_NOFILE)[1]
    resource.setrlimit(resource.RLIMIT_NOFILE, (most, most))
    device = "cuda" if torch.cuda.is_available() else "cpu"
    model = Denoiser().to(device)
    if args.start:
        model.load_state_dict(torch.load(args.start, map_location=device))
    steady = copy.deepcopy(model)  # the mean of the last steps: what is kept
    shots = Shots(args.train, args.batch, args.crop, device)
    judge = HeldBack(args.held_back, device)
    steps = torch.optim.AdamW(
        model.parameters(), lr=args.rate, weight_decay=1e-4, betas=(0.9, 0.98)
    )
    args.to.parent.mkdir(parents=True, exist_ok=True)

    began = told = time.time()
    step, usual = 0, 1.0
    curve = args.to.with_suffix(".csv")
    curve.write_text("minutes,step,shots," + ",".join(f"dB at {n}" for n in judge(steady)) + "\n")

    def tell() -> None:
        torch.save(steady.state_dict(), args.to)
        minutes, found = (time.time() - began) / 60, judge(steady)
        with curve.open("a") as file:
            numbers = ",".join(f"{after:.3f}" for _, after in found.values())
            file.write(f"{minutes:.2f},{step},{len(shots.all)},{numbers}\n")
        said = ", ".join(f"{n:,} rays {a:.2f} -> {b:.2f}" for n, (a, b) in found.items())
        print(f"{minutes:.0f} min, step {step}, {len(shots.all)} shots: {said}", flush=True)

    while (done := (time.time() - began) / 60 / args.minutes) < 1:
        rate = args.rate * min(1, (step + 1) / 300) * (0.49 * (1 + math.cos(math.pi * done)) + 0.02)
        for group in steps.param_groups:
            group["lr"] = rate
        light, target, bodies, a_ray = shots.next()
        steps.zero_grad(set_to_none=True)
        difference(model(light, bodies, a_ray), target).backward()
        size = torch.nn.utils.clip_grad_norm_(model.parameters(), 1.0).item()
        if math.isfinite(size) and size < max(
            3, 8 * usual
        ):  # a step out of all proportion is left out
            steps.step()
            usual += 0.02 * (min(size, 3) - usual)
        step += 1
        with torch.no_grad():
            for kept, new in zip(steady.parameters(), model.parameters(), strict=True):
                kept.lerp_(new, 1 - min(0.999, (step + 1) / (step + 20)))
        if time.time() - told > max(60, args.minutes * 3):
            told = time.time()
            tell()
    tell()


if __name__ == "__main__":
    main()
