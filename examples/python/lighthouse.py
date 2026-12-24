"""Two beams turn about a point, one cyan and one magenta, opposite ways: each frosted body
they meet lights up in their colour, and in white where they cross."""

from __future__ import annotations

import math

import anim as a
from anim.examples_support import run_example

NAME = "lighthouse"
DURATION = 16.0
CAMERA = a.Camera2D(bounds=[-1.6, -0.9, 1.6, 0.9])
EXPOSURE = -2.1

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
MATERIALS = {
    # Rough glass: a beam that enters a body leaves it every way, so the body glows.
    "frost": a.glass(1.5, absorption=0.6, roughness=1.0),
    "grey": a.diffuse(0.5),
}


def beam(name: str, angle: float, color: tuple[float, float, float]) -> a.ProjectorLight:
    return a.ProjectorLight(
        id=name,
        position=list(LAMP),
        direction=[math.cos(angle), math.sin(angle)],
        source_radius=0.01,
        spread=0.12,
        intensity=1.0,
        spectrum=a.LightSpectrum.colored(color),
    )


def frame(ctx: a.FrameContext) -> a.Frame:
    turn = math.tau * ctx.progress  # once round each, and the last frame meets the first
    bodies = [
        a.Circle(id=f"body_{i}", center=list(centre), radius=radius, material_id="frost")
        for i, (centre, radius) in enumerate(BODIES)
    ]
    walls = room(bottom="grey", left="grey", right="grey", top="grey")
    lights = [beam("cyan", 2.75 - turn, (0.1, 0.8, 1.0)), beam("magenta", 0.6 + turn, (1.0, 0.15, 0.6))]
    return a.Frame(scene=a.Scene(materials=MATERIALS, shapes=bodies + walls, lights=lights))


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
