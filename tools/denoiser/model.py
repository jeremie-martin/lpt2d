"""The denoiser in PyTorch: what src/shaders/denoise.comp computes, written to be trained.

Light is linear sRGB in units of the display's white. tests/_denoise.py has the same in NumPy, which
the tests hold the engine to.
"""

import math

import torch
from torch import Tensor, nn
from torch.nn import functional as F

CHANNELS = (8, 12, 16)  # at a quarter of the size, an eighth and a sixteenth
PASSES = 6
OWN_NOISE = 0.03  # of the noise of all colours, what a colour is taken to have at least


def leaky(x: Tensor) -> Tensor:
    return F.leaky_relu(x, 0.1)  # with a plain ReLU half the channels died in the first minute


def eye(x: Tensor) -> Tensor:
    """About what is seen of light, and still of use far beyond white."""
    x = x.sign() * ((x.abs() + 1e-3).sqrt() - 1e-3**0.5)
    return 2 / math.log(9) * x.sign() * torch.log1p(8 * x.abs())


def wide(x: Tensor) -> Tensor:
    return F.interpolate(x, scale_factor=4, mode="nearest")


def smooth(x: Tensor) -> Tensor:
    return F.interpolate(x, scale_factor=4, mode="bilinear")


def body_edges(bodies: Tensor) -> Tensor:
    """Whether the next pixel is in another body: across, and down."""
    out = torch.zeros(bodies.shape[0], 2, *bodies.shape[2:], device=bodies.device)
    out[:, 0, :, :-1] = (bodies[:, 0, :, 1:] != bodies[:, 0, :, :-1]).float()
    out[:, 1, :-1] = (bodies[:, 0, 1:] != bodies[:, 0, :-1]).float()
    return out


class Network(nn.Module):
    """Reads blocks of 4x4 pixels, and says three numbers a block for each pass of the filter."""

    def __init__(self, channels: tuple[int, ...] = CHANNELS, passes: int = PASSES):
        super().__init__()
        levels = range(len(channels))
        self.first = nn.Conv2d(8 * 16 + 4, channels[0], 1)
        self.down = nn.ModuleList(
            nn.Conv2d(channels[i - 1], channels[i], 3, 2, 1) for i in levels[1:]
        )
        self.reading = nn.ModuleList(nn.Conv2d(c, c, 3, 1, 1) for c in channels)
        self.up = nn.ModuleList(nn.Conv2d(channels[i + 1], channels[i], 1) for i in levels[:-1])
        self.answering = nn.ModuleList(nn.Conv2d(c, c, 3, 1, 1) for c in channels[:-1])
        self.last = nn.Conv2d(channels[0], 3 * passes, 1)

        for layer in (m for m in self.modules() if isinstance(m, nn.Conv2d)):
            nn.init.kaiming_normal_(layer.weight, nonlinearity="relu")
            nn.init.zeros_(layer.bias)
        for layer in [*self.reading, *self.answering]:
            layer.weight.data *= 0.1
        # It sets out as the filter with the same numbers everywhere, the noise halved by each pass.
        self.last.weight.data *= 0.005
        for i in range(passes):
            self.last.bias.data[3 * i : 3 * i + 3] = torch.tensor(
                [math.log(0.2) + i * math.log(2), math.log(0.16 / 36) + 2 * i * math.log(2), -1.5]
            )

    def forward(self, pixels: Tensor, block: Tensor) -> Tensor:
        x = leaky(self.first(torch.cat([F.pixel_unshuffle(pixels, 4), block], 1)))
        kept = []
        for i, layer in enumerate(self.reading):
            if i:
                x = leaky(self.down[i - 1](x))
            x = x + leaky(layer(x))
            kept.append(x)
        for i in reversed(range(len(self.up))):
            x = F.interpolate(self.up[i](x), scale_factor=2, mode="nearest") + kept[i]
            x = x + leaky(self.answering[i](x))
        return self.last(x)


class Denoiser(nn.Module):
    def __init__(self, channels: tuple[int, ...] = CHANNELS, passes: int = PASSES):
        super().__init__()
        self.passes = passes
        self.multiple = 4 * 2 ** (len(channels) - 1)
        self.network = Network(channels, passes)
        self.taps = nn.Parameter(torch.zeros(passes, 2))  # logs: at a corner, and half of on a side

    def forward(self, light: Tensor, bodies: Tensor, a_ray: Tensor) -> Tensor:
        """`light` [n, 3, h, w], `bodies` [n, 1, h, w]: a number for the bodies a pixel is in, `a_ray`
        [n, 1, 1, 1]: what one ray going once across a pixel brings."""
        # The engine keeps half floats: what is beyond them is dimmed to fit, its colour kept.
        light = light * (6e4 / light.abs().amax(1, keepdim=True).clamp(min=1e-30)).clamp(max=1)
        h, w = light.shape[2:]
        fill = (0, -w % self.multiple, 0, -h % self.multiple)
        light = F.pad(light, fill, mode="replicate")
        bodies = F.pad(bodies.float(), fill, mode="replicate")

        mean = F.avg_pool2d(light, 4)
        noise = a_ray * (0.4 * mean.abs() + 4e-4)  # of each colour, as a variance
        total = noise.sum(1, keepdim=True)
        off = light - wide(mean)
        found = F.avg_pool2d((off**2).sum(1, keepdim=True), 4)
        pixels = [eye(light), (off / wide(noise).sqrt()).clamp(-4, 4), body_edges(bodies)]
        whole = [
            (noise + 1e-12).log() / 8 + 1,
            ((found + 1e-12) / (total + 1e-12)).log().clamp(-8, 8) / 4,
        ]
        answer = self.network(torch.cat(pixels, 1), torch.cat(whole, 1))

        # A step in one colour counts by the noise of that colour.
        own = (total + 1e-12) / (3 * (noise + OWN_NOISE * total) + 1e-12)
        scale = smooth(0.5 * own.log()).exp()
        level = (total + 1e-12).log()
        light, bodies, scale = (x[:, :, :h, :w] for x in (light, bodies, scale))
        for i in range(self.passes):
            said = answer[:, 3 * i : 3 * i + 3]
            likeness = smooth((said[:, :1] - level).clamp(-30, 60)).exp()
            straight = smooth((said[:, 1:2] - 2 * level).clamp(-30, 60)).exp()
            wall = smooth(said[:, 2:]).sigmoid()
            likeness, straight, wall = (x[:, :, :h, :w] for x in (likeness, straight, wall))
            light = self.smoothed(
                light, bodies, scale, likeness, straight, wall, 2**i, self.taps[i].exp()
            )
        return light

    @staticmethod
    def smoothed(
        light: Tensor,
        bodies: Tensor,
        scale: Tensor,
        likeness: Tensor,
        straight: Tensor,
        wall: Tensor,
        step: int,
        taps: Tensor,
    ) -> Tensor:
        h, w = light.shape[2:]
        around, around_bodies = (F.pad(x, (step,) * 4, mode="replicate") for x in (light, bodies))

        def at(x: Tensor, across: int, down: int) -> Tensor:
            top, left = step * (1 + down), step * (1 + across)
            return x[:, :, top : top + h, left : left + w]

        total, weights = 4 * light, 4.0
        for across, down, tap in (
            (-1, -1, taps[0]),
            (0, -1, 2 * taps[1]),
            (1, -1, taps[0]),
            (-1, 0, 2 * taps[1]),
        ):
            a, b = at(around, across, down), at(around, -across, -down)
            u, v = scale * (light - a), scale * (light - b)
            ramp = 1 / (1 + straight * ((u + v) ** 2).sum(1, keepdim=True) ** 2)
            for tap_light, off, side in ((a, u, 1), (b, v, -1)):
                like = (-likeness * (off**2).sum(1, keepdim=True)).exp()
                weight = tap * torch.maximum(like, ramp)
                same = at(around_bodies, side * across, side * down) == bodies
                weight = torch.where(same, weight, weight * wall)
                total, weights = total + weight * tap_light, weights + weight
        return total / weights
