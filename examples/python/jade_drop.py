"""One body of green glass and the caustic it throws, as a lamp goes round it in a pale room."""

from __future__ import annotations

import math

import anim as a
from anim.examples_support import run_example

NAME = "jade_drop"
DURATION = 16.0
CAMERA = a.Camera2D(bounds=[-1.6, -0.9, 1.6, 0.9])
EXPOSURE = -2.1

MATERIALS = {
    # Clear glass that takes back the red of the light it holds: its body is seen by the light
    # it keeps, and what it lets out is gathered into two bright lines that meet in a point.
    "jade": a.glass(1.5, absorption=1.4, color=(0.4, 0.92, 0.6)),
    "pale": a.diffuse(0.8, color=(0.92, 0.9, 0.84)),
    "dark": a.diffuse(0.15),
}
DROP = a.Ellipse(id="drop", center=[0.0, 0.0], semi_a=0.46, semi_b=0.31, rotation=0.35, material_id="jade")  # fmt: skip


def frame(ctx: a.FrameContext) -> a.Frame:
    angle = 2.8 - math.tau * ctx.progress  # once round, and the last frame meets the first
    lamp = a.PointLight(
        id="lamp",
        position=[1.2 * math.cos(angle), 0.68 * math.sin(angle)],
        intensity=1.0,
        spectrum=a.LightSpectrum.blackbody(5500.0),
    )
    walls = room(bottom="pale", left="pale", right="dark", top="dark")
    return a.Frame(scene=a.Scene(materials=MATERIALS, shapes=[DROP, *walls], lights=[lamp]))


def room(**materials: str) -> list[a.Segment]:
    """Four walls just outside the frame, each of the material named for it."""
    walls = a.mirror_box(1.75, 1.05, "wall", id_prefix="wall")
    for wall in walls:
        wall.material_id = materials[wall.id.removeprefix("wall_")]
    return walls


def make_settings(mode: str = "preview") -> a.Shot:
    if mode == "hq":
        shot = a.Shot.preset("production", width=1920, height=1080, rays=16_000_000, depth=40)
    else:
        shot = a.Shot.preset("preview", width=1280, height=720, rays=6_000_000, depth=40)
    shot.name = NAME
    shot.camera = CAMERA
    # A filmic curve: the darks stay dark and what is brighter than white rolls off into it.
    shot.look = shot.look.with_overrides(exposure=EXPOSURE, tonemap="aces", contrast=1.1)
    return shot


def main(argv: list[str] | None = None) -> None:
    run_example(
        name=NAME, duration=DURATION, make_settings=make_settings, animate=frame, argv=argv,
        description=__doc__, hq_fps=30,
    )  # fmt: skip


if __name__ == "__main__":
    main()
