"""Soft bodies under a sky: frosted pebbles, a warm lamp that goes over them, a cold sky."""

from __future__ import annotations

import math

import anim as a
from anim.examples_support import run_example

NAME = "dusk_pebbles"
DURATION = 14.0
CAMERA = a.Camera2D(bounds=[-1.6, -0.9, 1.6, 0.9])

# Centre, half axes and turn of each pebble.
PEBBLES = [
    ((-0.95, -0.38), (0.30, 0.19), 0.25),
    ((-0.38, -0.12), (0.17, 0.13), -0.4),
    ((0.08, -0.42), (0.24, 0.15), 0.1),
    ((0.52, -0.05), (0.13, 0.11), 0.7),
    ((0.98, -0.35), (0.27, 0.17), -0.3),
    ((-0.02, 0.22), (0.07, 0.06), 0.0),
]
# Rough glass that takes back a little of the light it holds: light goes in every way at its
# surface, so the body shows as a soft volume, brighter on the side of the lamp, and nothing
# in it is sharp. The sky is what the shadows are made of: without it they are black.
FROST = a.glass(1.5, absorption=0.8, roughness=1.0, color=(1.0, 0.92, 0.82))
SKY = a.Sky(0.22, a.LightSpectrum.blackbody(12000.0))

# The lamp goes over on an arc, from low on the left to low on the right, and back.
OVER = a.Track(
    [a.Key(0.0, 165.0), a.Key(DURATION / 2, 15.0, ease="ease_in_out_sine"), a.Key(DURATION, 165.0, ease="ease_in_out_sine")]
)  # fmt: skip


def make_settings(mode: str = "preview") -> a.Shot:
    if mode == "hq":
        shot = a.Shot.preset("production", width=1920, height=1080, rays=16_000_000, depth=24)
    else:
        shot = a.Shot.preset("preview", width=1280, height=720, rays=6_000_000, depth=24)
    shot.name = NAME
    shot.camera = CAMERA
    shot.look = shot.look.with_overrides(exposure=-2.1, contrast=1.08, white_point=0.6)
    return shot


def frame(ctx: a.FrameContext) -> a.Frame:
    angle = math.radians(OVER(ctx.time))
    height = math.sin(angle)  # 0 at the horizon, 1 overhead: the lamp is redder when low
    lamp = a.PointLight(
        id="lamp",
        position=[1.25 * math.cos(angle), -0.25 + 0.95 * height],
        intensity=1.0,
        spectrum=a.LightSpectrum.blackbody(2500.0 + 1100.0 * height),
    )
    pebbles = [
        a.Ellipse(id=f"pebble_{i}", center=list(centre), semi_a=axes[0], semi_b=axes[1], rotation=turn, material_id="frost")
        for i, (centre, axes, turn) in enumerate(PEBBLES)
    ]  # fmt: skip
    return a.Frame(scene=a.Scene(materials={"frost": FROST}, shapes=pebbles, lights=[lamp], sky=SKY))


def main(argv: list[str] | None = None) -> None:
    run_example(
        name=NAME, duration=DURATION, make_settings=make_settings, animate=frame, argv=argv,
        description=__doc__, hq_fps=30,
    )  # fmt: skip


if __name__ == "__main__":
    main()
