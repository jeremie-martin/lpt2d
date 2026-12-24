"""A lamp carried along the ground: ground of frosted glass that takes its light in, a cold sky."""

from __future__ import annotations

import math

import anim as a
from anim.examples_support import run_example

NAME = "snow_lamp"
DURATION = 16.0
CAMERA = a.Camera2D(bounds=[-1.6, -0.9, 1.6, 0.9])
SNOW = a.glass(1.33, absorption=2.5, roughness=1.0, color=(0.75, 0.88, 1.0))
SKY = a.Sky(0.1, a.LightSpectrum.blackbody(14000.0))

ALONG = a.Track(
    [a.Key(0.0, -1.3), a.Key(DURATION / 2, 1.3, ease="ease_in_out_sine"), a.Key(DURATION, -1.3, ease="ease_in_out_sine")]
)  # fmt: skip


def ground(x: float) -> float:
    return -0.35 + 0.17 * math.sin(2.3 * x + 0.6) + 0.06 * math.sin(5.1 * x + 1.0)


# One smooth outline: the ground line past 37 points, closed far under the frame.
HILL = a.curve(
    [(x, ground(x)) for x in (-1.9 + 3.8 * i / 36 for i in range(37))] + [(1.9, -1.3), (-1.9, -1.3)],
    "snow",
    closed=True,
    id="hill",
)  # fmt: skip


def make_settings(mode: str = "preview") -> a.Shot:
    if mode == "hq":
        shot = a.Shot.preset("production", width=1920, height=1080, rays=16_000_000, depth=24)
    else:
        shot = a.Shot.preset("preview", width=1280, height=720, rays=6_000_000, depth=24)
    shot.name = NAME
    shot.camera = CAMERA
    shot.look = shot.look.with_overrides(exposure=-1.6, white_point=0.6)
    return shot


def frame(ctx: a.FrameContext) -> a.Frame:
    x = ALONG(ctx.time)
    lamp = a.PointLight(
        id="lamp", position=[x, ground(x) + 0.16], intensity=1.0, spectrum=a.LightSpectrum.blackbody(2800.0)
    )  # fmt: skip
    return a.Frame(scene=a.Scene(materials={"snow": SNOW}, shapes=[HILL], lights=[lamp], sky=SKY))


def main(argv: list[str] | None = None) -> None:
    run_example(
        name=NAME, duration=DURATION, make_settings=make_settings, animate=frame, argv=argv,
        description=__doc__, hq_fps=30,
    )  # fmt: skip


if __name__ == "__main__":
    main()
