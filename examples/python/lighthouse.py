"""A beam turns about a point, and each frosted body it meets lights up like a lantern."""

from __future__ import annotations

import math

import anim as a
from anim.examples_support import run_example

NAME = "lighthouse"
DURATION = 16.0
CAMERA = a.Camera2D(bounds=[-1.6, -0.9, 1.6, 0.9])
LAMP = (0.2, -0.05)
# Centre and radius of each body.
BODIES = [
    ((-0.9, 0.35), 0.2),
    ((-0.35, -0.5), 0.26),
    ((0.55, 0.42), 0.17),
    ((1.05, -0.3), 0.3),
    ((-1.2, -0.45), 0.13),
    ((0.25, 0.62), 0.1),
]
# Rough glass: the beam that enters a body leaves it every way, so the body glows and throws
# no beam of its own. The sky is faint: it is there for the bodies the beam is not on.
FROST = a.glass(1.5, absorption=0.6, roughness=1.0, color=(1.0, 0.9, 0.8))
SKY = a.Sky(0.035, a.LightSpectrum.blackbody(12000.0))


def make_settings(mode: str = "preview") -> a.Shot:
    if mode == "hq":
        shot = a.Shot.preset("production", width=1920, height=1080, rays=16_000_000, depth=24)
    else:
        shot = a.Shot.preset("preview", width=1280, height=720, rays=6_000_000, depth=24)
    shot.name = NAME
    shot.camera = CAMERA
    shot.look = shot.look.with_overrides(exposure=-1.1, white_point=0.7)
    return shot


def frame(ctx: a.FrameContext) -> a.Frame:
    angle = 2.75 - math.tau * ctx.progress  # once round, and the last frame meets the first
    beam = a.ProjectorLight(
        id="beam",
        position=list(LAMP),
        direction=[math.cos(angle), math.sin(angle)],
        source_radius=0.01,
        spread=0.12,
        intensity=1.0,
        spectrum=a.LightSpectrum.blackbody(3400.0),
    )
    bodies = [
        a.Circle(id=f"body_{i}", center=list(centre), radius=radius, material_id="frost")
        for i, (centre, radius) in enumerate(BODIES)
    ]
    return a.Frame(scene=a.Scene(materials={"frost": FROST}, shapes=bodies, lights=[beam], sky=SKY))


def main(argv: list[str] | None = None) -> None:
    run_example(
        name=NAME, duration=DURATION, make_settings=make_settings, animate=frame, argv=argv,
        description=__doc__, hq_fps=30,
    )  # fmt: skip


if __name__ == "__main__":
    main()
