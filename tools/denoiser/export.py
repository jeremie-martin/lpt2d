"""Write the weights of a trained network as the engine reads them (src/core/denoise_weights.inc).

python tools/denoiser/export.py

It reads tools/denoiser/model.pt, the model in use: copy a new one there first.
"""

from pathlib import Path

import numpy as np
import torch
from model import OWN_NOISE, Denoiser


def planes(x: np.ndarray, axis: int) -> np.ndarray:
    """Channels filled up to fours and split in two axes: which four, and which of them."""
    short = -x.shape[axis] % 4
    x = np.concatenate([x, np.zeros_like(np.take(x, range(short), axis))], axis) if short else x
    return x.reshape(*x.shape[:axis], -1, 4, *x.shape[axis + 1 :])


def layer(conv) -> list[np.ndarray]:
    """Biases, then matrices [out][in][y][x], each column by column: a column is what one input channel gives."""
    w = planes(planes(conv.weight.detach().cpu().numpy(), 1), 0)  # [out, 4, in, 4, y, x]
    return [
        planes(conv.bias.detach().cpu().numpy(), 0).ravel(),
        w.transpose(0, 2, 4, 5, 3, 1).ravel(),
    ]


def first(conv) -> list[np.ndarray]:
    """The layer on 4x4 pixels at once, its matrices [out][pixel][which four of the eight known of a pixel], then the block's."""
    w = planes(conv.weight.detach().cpu().numpy()[:, :, 0, 0], 0)
    pixels, block = w[:, :, :128].reshape(-1, 4, 2, 4, 16), w[:, :, 128:]
    return [
        planes(conv.bias.detach().cpu().numpy(), 0).ravel(),
        pixels.transpose(0, 4, 2, 3, 1).ravel(),
        block.transpose(0, 2, 1).ravel(),
    ]


def export(source: Path, to: Path) -> None:
    model = Denoiser()
    model.load_state_dict(torch.load(source, map_location="cpu"))
    net = model.network
    # As the engine applies them (Denoiser::init).
    parts = first(net.first)
    for i, reading in enumerate(net.reading):
        parts += (layer(net.down[i - 1]) if i else []) + layer(reading)
    for i in reversed(range(len(net.up))):
        parts += layer(net.up[i]) + layer(net.answering[i])
    # Three numbers a pass become a plane of four.
    last = torch.nn.Conv2d(net.last.in_channels, 4 * model.passes, 1)
    for now, was in (
        (last.weight.data, net.last.weight.data),
        (last.bias.data, net.last.bias.data),
    ):
        now.zero_()
        now.view(model.passes, 4, -1)[:, :3] = was.view(model.passes, 3, -1)
    parts += layer(last)

    halves = np.concatenate(parts).astype(np.float16).view(np.uint16)
    lines = [",".join(map(str, halves[i : i + 24])) + "," for i in range(0, len(halves), 24)]
    channels = ", ".join(str(-(-c.out_channels // 4)) for c in net.reading)
    taps = ", ".join(f"{{{a:.6f}f, {2 * b:.6f}f}}" for a, b in model.taps.exp().tolist())
    to.write_text(
        "// Made by tools/denoiser/export.py.\n"
        f"constexpr int kPlanes[] = {{{channels}}};\n"
        f"constexpr float kOwnNoise = {OWN_NOISE}f;\n"
        f"constexpr float kTaps[][2] = {{{taps}}};\n"
        "constexpr uint16_t kWeights[] = {\n" + "\n".join(lines) + "\n};\n"
    )
    print(len(halves), "numbers")


if __name__ == "__main__":
    here = Path(__file__).resolve().parent
    export(here / "model.pt", here.parents[1] / "src/core/denoise_weights.inc")
