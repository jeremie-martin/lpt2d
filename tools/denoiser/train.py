"""Train the denoiser on what data.py made.

python tools/denoiser/train.py runs/NAME.pt data/train data/held_back

All of it is held in the memory of the GPU if it fits, else of the computer: 12 MB a shot. 12,000
steps take about four minutes on an RTX 4090. runs/NAME.csv is the curve: decibels on what is held
back, from few rays to many. Trainings differ by a tenth of a decibel by chance alone: run
a few with other seeds, and keep the one that is best on what is held back. export.py then writes
its numbers for the engine.
"""

from __future__ import annotations

import argparse
import copy
import math
import time
from pathlib import Path

import numpy as np
import torch
from model import Denoiser, eye
from torch import Tensor
from torch.nn import functional as F

COUNTS, CORNERS = 4, 3  # as in data.py, which needs no PyTorch and this no renderer
DEVICE = "cuda" if torch.cuda.is_available() else "cpu"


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


def held(folder: Path) -> dict[str, Tensor]:
    """All crops of a folder: light and target [n, 3, h, w], bodies [n, 1, h, w], a_ray [n, 1, 1, 1]."""
    found: dict[str, list[Tensor]] = {"light": [], "target": [], "bodies": [], "a_ray": []}
    for path in sorted(p for p in folder.glob("*.npz") if not p.name.endswith(".part.npz")):
        with np.load(path) as shot:
            for name in ("light", "target"):
                found[name].append(torch.from_numpy(shot[name]).permute(0, 3, 1, 2))
            found["bodies"].append(torch.from_numpy(shot["bodies"].astype(np.int32))[:, None])
            found["a_ray"].append(torch.from_numpy(shot["a_ray"]).float().view(-1, 1, 1, 1))
    if not found["light"]:
        raise SystemExit(f"{folder} has nothing in it")
    return {name: torch.cat(parts) for name, parts in found.items()}


def on_gpu(crops: dict[str, Tensor]) -> dict[str, Tensor]:
    """There if they leave room to train in."""
    size = sum(x.numel() * x.element_size() for x in crops.values())
    fits = DEVICE == "cuda" and size + 3e9 < torch.cuda.mem_get_info()[0]
    return {name: x.to(DEVICE) for name, x in crops.items()} if fits else crops


def batch_of(crops: dict[str, Tensor], count: int, size: int) -> dict[str, Tensor]:
    """Random parts of random crops, turned, mirrored, at other exposures and in other hues."""
    light = crops["light"]
    which = torch.randint(len(light), (count,), device=light.device)
    down, across = (
        torch.randint(light.shape[-1] - size + 1, (count, 1), device=light.device)
        + torch.arange(size, device=light.device)
        for _ in range(2)
    )
    each = which[:, None, None]
    down, across = down[:, :, None], across[:, None, :]
    turn, mirror = int(torch.randint(4, ())), bool(torch.randint(2, ()))
    batch = {"a_ray": crops["a_ray"][which].to(DEVICE)}
    for name in ("light", "target", "bodies"):
        part = crops[name][each, :, down, across].to(DEVICE).permute(0, 3, 1, 2)
        batch[name] = torch.rot90(part.flip(3) if mirror else part, turn, (2, 3))
    gain = 2.0 ** (3 * torch.rand(count, 1, 1, 1, device=DEVICE) - 1.5)
    for name in ("light", "target"):
        batch[name] = batch[name].float() * gain
    if torch.rand(()) < 0.3:
        order = torch.randperm(3, device=DEVICE)
        batch["light"], batch["target"] = batch["light"][:, order], batch["target"][:, order]
    batch["a_ray"] = batch["a_ray"] * gain
    return batch


@torch.no_grad()
def decibels(model: Denoiser, crops: dict[str, Tensor]) -> list[float]:
    """Of the picture, for each ray count of data.py from few to many: the mean over the shots."""
    found = []
    for i in range(len(crops["light"])):
        light, target, bodies, a_ray = (
            crops[name][i : i + 1].to(DEVICE) for name in ("light", "target", "bodies", "a_ray")
        )
        made = display(model(light.float(), bodies, a_ray))
        error = ((made - display(target.float())) ** 2).mean().item()
        found.append(-10 * math.log10(max(error, 1e-7)))
    return np.reshape(found, (-1, COUNTS, CORNERS)).mean((0, 2)).tolist()


def main() -> None:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawTextHelpFormatter
    )
    parser.add_argument("to", type=Path)
    parser.add_argument("train", type=Path)
    parser.add_argument("held_back", type=Path)
    parser.add_argument("--steps", type=int, default=12_000)
    parser.add_argument("--seed", type=int, default=0)
    parser.add_argument("--rate", type=float, default=2e-3)
    parser.add_argument("--batch", type=int, default=12)
    parser.add_argument("--crop", type=int, default=160)
    parser.add_argument("--start", type=Path, help="a model to go on from")
    args = parser.parse_args()
    torch.manual_seed(args.seed)
    model = Denoiser().to(DEVICE)
    if args.start:
        model.load_state_dict(torch.load(args.start, map_location=DEVICE))
    steady = copy.deepcopy(model)  # the mean of the last steps: what is kept
    crops, held_back = on_gpu(held(args.train)), on_gpu(held(args.held_back))
    steps = torch.optim.AdamW(
        model.parameters(), lr=args.rate, weight_decay=1e-4, betas=(0.9, 0.98)
    )
    args.to.parent.mkdir(parents=True, exist_ok=True)
    curve = args.to.with_suffix(".csv")
    curve.write_text("minutes,step,few rays,more,more,many\n")
    began, usual = time.time(), torch.ones((), device=DEVICE)
    for step in range(1, args.steps + 1):
        slowing = 0.49 * (1 + math.cos(math.pi * step / args.steps)) + 0.02
        for group in steps.param_groups:
            group["lr"] = args.rate * min(1, step / 300) * slowing
        batch = batch_of(crops, args.batch, args.crop)
        steps.zero_grad(set_to_none=True)
        difference(
            model(batch["light"], batch["bodies"], batch["a_ray"]), batch["target"]
        ).backward()
        size = torch.nn.utils.clip_grad_norm_(model.parameters(), 1.0)
        # A step out of all proportion is left out.
        if bool(torch.isfinite(size) & (size < (8 * usual).clamp(min=3))):
            steps.step()
            usual = usual + 0.02 * (size.clamp(max=3) - usual)
        with torch.no_grad():
            for kept, new in zip(steady.parameters(), model.parameters(), strict=True):
                kept.lerp_(new, 1 - min(0.999, step / (step + 20)))
        if step % max(1, args.steps // 10) == 0 or step == args.steps:
            torch.save(steady.state_dict(), args.to)
            minutes, found = (time.time() - began) / 60, decibels(steady, held_back)
            numbers = ",".join(f"{x:.3f}" for x in found)
            with curve.open("a") as file:
                file.write(f"{minutes:.2f},{step},{numbers}\n")
            print(f"{minutes:.1f} min, step {step}: {numbers} dB", flush=True)


if __name__ == "__main__":
    main()
