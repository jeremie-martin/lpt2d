"""A lamp passes behind a wall with gaps: shafts of light swing through the chamber below and
over the frosted bodies in it."""

from __future__ import annotations

import anim as a
from anim.examples_support import run_example

NAME = "shafts"
DURATION = 14.0
CAMERA = a.Camera2D(bounds=[-1.6, -0.9, 1.6, 0.9])
EXPOSURE = 0.5

MATERIALS = {
    "stone": a.diffuse(0.6, color=(0.9, 0.85, 0.8)),
    "frost": a.glass(1.5, absorption=0.6, roughness=1.0, color=(1.0, 0.95, 0.9)),
    "sand": a.diffuse(0.9, color=(0.95, 0.7, 0.45)),
    "dark": a.diffuse(0.1),
}
# The wall: blocks with rounded corners along the top of the frame, and four gaps between them.
# The lamp is behind it, above the frame: what is seen of it is what comes through.
EDGES = [-1.8, -1.08, -0.86, -0.38, -0.16, 0.34, 0.56, 0.98, 1.16, 1.8]
BLOCKS = [
    a.polygon([(x0, 0.62), (x1, 0.62), (x1, 0.8), (x0, 0.8)], "stone", id=f"block_{i}", corner_radius=0.04)
    for i, (x0, x1) in enumerate(zip(EDGES[::2], EDGES[1::2], strict=True))
]  # fmt: skip
BODIES = [
    a.Circle(id="body_0", center=[-0.75, -0.42], radius=0.21, material_id="frost"),
    a.Ellipse(id="body_1", center=[0.15, -0.3], semi_a=0.3, semi_b=0.16, rotation=-0.2, material_id="frost"),
    a.Circle(id="body_2", center=[0.95, -0.5], radius=0.15, material_id="frost"),
]
ALONG = a.Track(
    [a.Key(0.0, -1.25), a.Key(DURATION / 2, 1.25, ease="ease_in_out_sine"), a.Key(DURATION, -1.25, ease="ease_in_out_sine")]
)  # fmt: skip


def frame(ctx: a.FrameContext) -> a.Frame:
    lamp = a.PointLight(
        id="lamp", position=[ALONG(ctx.time), 1.12], intensity=1.0, spectrum=a.LightSpectrum.blackbody(3200.0)
    )  # fmt: skip
    walls = room(bottom="sand", left="dark", right="dark", top="dark")
    return a.Frame(scene=a.Scene(materials=MATERIALS, shapes=[*BLOCKS, *BODIES, *walls], lights=[lamp]))


def room(**materials: str) -> list[a.Segment]:
    """Four walls outside the frame, each of the material named for it."""
    walls = a.mirror_box(1.75, 1.4, "wall", id_prefix="wall")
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
