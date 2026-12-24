"""Frosted pebbles in a room of earth colours: a lamp goes over them, and the walls give its
light back in their own colours."""

from __future__ import annotations

import math

import anim as a
from anim.examples_support import run_example

NAME = "pebble_room"
DURATION = 14.0
CAMERA = a.Camera2D(bounds=[-1.6, -0.9, 1.6, 0.9])
EXPOSURE = -1.9

# Centre, half axes and turn of each pebble.
PEBBLES = [
    ((-0.95, -0.38), (0.30, 0.19), 0.25),
    ((-0.38, -0.12), (0.17, 0.13), -0.4),
    ((0.08, -0.42), (0.24, 0.15), 0.1),
    ((0.52, -0.05), (0.13, 0.11), 0.7),
    ((0.98, -0.35), (0.27, 0.17), -0.3),
    ((-0.02, 0.22), (0.07, 0.06), 0.0),
]
MATERIALS = {
    # Rough glass: light goes in every way at its surface, so a pebble is a soft volume.
    "frost": a.glass(1.5, absorption=0.8, roughness=1.0, color=(1.0, 0.92, 0.82)),
    # No light but the lamp's: what fills the shadows is what the walls give back, and it has
    # their colour and comes from their side. The dark wall keeps one side of the room deep.
    "bottom": a.diffuse(0.85, color=(0.95, 0.45, 0.25)),
    "left": a.diffuse(0.85, color=(0.95, 0.75, 0.45)),
    "right": a.diffuse(0.85, color=(0.2, 0.55, 0.6)),
    "top": a.diffuse(0.3),
}
OVER = a.Track(
    [a.Key(0.0, 150.0), a.Key(DURATION / 2, 30.0, ease="ease_in_out_sine"), a.Key(DURATION, 150.0, ease="ease_in_out_sine")]
)  # fmt: skip


def frame(ctx: a.FrameContext) -> a.Frame:
    angle = math.radians(OVER(ctx.time))
    lamp = a.PointLight(
        id="lamp",
        position=[1.2 * math.cos(angle), -0.2 + 0.9 * math.sin(angle)],
        intensity=1.0,
        spectrum=a.LightSpectrum.blackbody(3400.0),
    )
    pebbles = [
        a.Ellipse(id=f"pebble_{i}", center=list(centre), semi_a=axes[0], semi_b=axes[1], rotation=turn, material_id="frost")
        for i, (centre, axes, turn) in enumerate(PEBBLES)
    ]  # fmt: skip
    walls = room(bottom="bottom", left="left", right="right", top="top")
    return a.Frame(scene=a.Scene(materials=MATERIALS, shapes=pebbles + walls, lights=[lamp]))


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
