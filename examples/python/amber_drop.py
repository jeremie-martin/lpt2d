"""One body of clear glass and the caustic it throws, as a lamp goes round it under a sky."""

from __future__ import annotations

import math

import anim as a
from anim.examples_support import run_example

NAME = "amber_drop"
DURATION = 16.0
CAMERA = a.Camera2D(bounds=[-1.6, -0.9, 1.6, 0.9])

# Clear glass that takes back the blue of the light it holds: its body is seen by the light it
# keeps, and what it lets out is gathered into two bright lines that meet in a point.
AMBER = a.glass(1.5, absorption=1.2, color=(1.0, 0.75, 0.4))
DROP = a.Ellipse(id="drop", center=[0.0, 0.0], semi_a=0.46, semi_b=0.31, rotation=0.35, material_id="amber")  # fmt: skip
SKY = a.Sky(0.12, a.LightSpectrum.blackbody(12000.0))


def make_settings(mode: str = "preview") -> a.Shot:
    if mode == "hq":
        shot = a.Shot.preset("production", width=1920, height=1080, rays=16_000_000, depth=24)
    else:
        shot = a.Shot.preset("preview", width=1280, height=720, rays=6_000_000, depth=24)
    shot.name = NAME
    shot.camera = CAMERA
    shot.look = shot.look.with_overrides(exposure=-2.0, white_point=0.6)
    return shot


def frame(ctx: a.FrameContext) -> a.Frame:
    angle = 2.8 - math.tau * ctx.progress  # once round, and the last frame meets the first
    lamp = a.PointLight(
        id="lamp",
        position=[1.2 * math.cos(angle), 0.68 * math.sin(angle)],
        intensity=1.0,
        spectrum=a.LightSpectrum.blackbody(4000.0),
    )
    return a.Frame(scene=a.Scene(materials={"amber": AMBER}, shapes=[DROP], lights=[lamp], sky=SKY))


def main(argv: list[str] | None = None) -> None:
    run_example(
        name=NAME, duration=DURATION, make_settings=make_settings, animate=frame, argv=argv,
        description=__doc__, hq_fps=30,
    )  # fmt: skip


if __name__ == "__main__":
    main()
