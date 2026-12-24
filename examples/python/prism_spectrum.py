"""A thin beam of white light through a prism of dense flint, which turns about the angle of
least deviation; the colours fall on a white floor, which gives each back as a glow."""

from __future__ import annotations

import math

import anim as a
from anim.examples_support import run_example

NAME = "prism_spectrum"
DURATION = 12.0
CAMERA = a.Camera2D(bounds=[-1.6, -0.9, 1.6, 0.9])
EXPOSURE = -3.4

CENTRE = (-0.9, 0.2)
REACH = 0.5  # from the centre of the prism to its corners
# N-SF11 bends yellow light by 1.785: at least deviation the beam meets a face 63 degrees from
# its normal, crosses the prism parallel to its base and leaves as steeply as it came, 66 degrees
# off its first heading, the blue end some 6 degrees more than the red.
HEADING = math.radians(33.0)
MATERIALS = {"flint": a.glass("N-SF11"), "white": a.diffuse(0.9)}
# The floor is in the frame: where a colour lands it is scattered back, and that is the only
# light there is but the beam. It is what shows the prism.
FLOOR = a.Segment(id="floor", a=[-1.7, -0.84], b=[1.7, -0.84], material_id="white")
TURN = a.Track(
    [a.Key(0.0, -0.12), a.Key(DURATION / 2, 0.1, ease="ease_in_out_sine"), a.Key(DURATION, -0.12, ease="ease_in_out_sine")]
)  # fmt: skip


def frame(ctx: a.FrameContext) -> a.Frame:
    turn = TURN(ctx.time)
    corners = [
        (CENTRE[0] + REACH * math.cos(math.radians(90 + 120 * k) + turn), CENTRE[1] + REACH * math.sin(math.radians(90 + 120 * k) + turn))
        for k in range(3)
    ]  # fmt: skip
    # The beam is aimed at the middle of the left face as it stands with no turn.
    aim = (CENTRE[0] - 0.5 * REACH * math.cos(math.radians(30)), CENTRE[1] + 0.25 * REACH)
    along = (math.cos(HEADING), math.sin(HEADING))
    light = a.ProjectorLight(
        id="beam",
        position=[aim[0] - 1.0 * along[0], aim[1] - 1.0 * along[1]],
        direction=list(along),
        source_radius=0.006,
        spread=0.0,
        intensity=1.0,
    )
    prism = a.polygon(corners, "flint", id="prism", corner_radius=0.03)
    return a.Frame(scene=a.Scene(materials=MATERIALS, shapes=[prism, FLOOR], lights=[light]))


def make_settings(mode: str = "preview") -> a.Shot:
    if mode == "hq":
        shot = a.Shot.preset("production", width=1920, height=1080, rays=24_000_000, depth=12)
    else:
        shot = a.Shot.preset("preview", width=1280, height=720, rays=10_000_000, depth=12)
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
