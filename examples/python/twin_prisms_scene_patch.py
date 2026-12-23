"""Load, patch, and animate a saved shot.

This example shows the current best available load-modify-animate workflow:
start from a saved JSON shot, patch named groups, a shared material asset, and
a top-level light, then animate the result frame by frame.
"""

from __future__ import annotations

import math
from functools import cache

from anim import Canvas, Frame, FrameContext, ProjectorLight, Scene, Shot
from anim.examples_support import REPO_ROOT, run_example

NAME = "twin_prisms_scene_patch"
DURATION = 10.0

SCENE_PATH = REPO_ROOT / "scenes" / "twin_prisms.json"


@cache
def _base_shot() -> Shot:
    return Shot.load(SCENE_PATH)


def _normalize(x: float, y: float) -> list[float]:
    length = math.hypot(x, y)
    if length <= 1e-9:
        return [1.0, 0.0]
    return [x / length, y / length]


def _require_primary_beam(scene: Scene) -> ProjectorLight:
    light = scene.require_light("beam_main")
    if not isinstance(light, ProjectorLight):
        raise ValueError("beam_main must be a projector light")
    return light


def make_settings(mode: str = "preview") -> Shot:
    shot = _base_shot().with_look(
        exposure=3.42,
        gamma=2.1,
        tonemap="reinhardx",
        white_point=0.5,
        normalize="rays",
    )
    if mode == "hq":
        shot.canvas = Canvas(1920, 1080)
        shot = shot.with_trace(rays=3_000_000, depth=12)
    else:
        shot.canvas = Canvas(960, 540)
        shot = shot.with_trace(rays=900_000, depth=10)
    shot.name = NAME
    return shot


def frame(ctx: FrameContext) -> Frame:
    swing = math.sin(math.tau * ctx.progress)
    scene = _base_shot().scene.clone()

    left = scene.require_group("prism_left")
    right = scene.require_group("prism_right")
    prism_glass = scene.require_material("prism_glass")

    left.transform.translate = [
        left.transform.translate[0],
        left.transform.translate[1] + 0.16 * swing,
    ]
    right.transform.translate = [
        right.transform.translate[0],
        right.transform.translate[1] - 0.18 * swing,
    ]
    left.transform.rotate += 0.16 * swing
    right.transform.rotate += 0.22 * swing
    right.transform.scale = [0.8 + 0.05 * swing, 0.8 + 0.05 * swing]
    # More dispersive as it swings: bluer light bent more, and all of it a little more.
    prism_glass.dispersion = 0.0496 + 0.0115 * max(0.0, swing)
    prism_glass.ior = 1.5753 + 0.0174 * max(0.0, swing)
    prism_glass.absorption = 0.24 + 0.12 * (0.5 + 0.5 * math.cos(math.tau * ctx.progress))

    beam = _require_primary_beam(scene)
    beam.position = [beam.position[0], 0.1 * swing]
    beam.direction = _normalize(1.0, 0.12 * math.cos(math.tau * ctx.progress))

    return Frame(scene=scene, look={"exposure": 3.37 + 0.18 * max(0.0, swing)})


def main(argv: list[str] | None = None) -> None:
    run_example(
        name=NAME,
        duration=DURATION,
        make_settings=make_settings,
        animate=frame,
        argv=argv,
        description=__doc__,
    )


if __name__ == "__main__":
    main()
