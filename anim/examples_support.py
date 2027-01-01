"""Command line shared by the scripts in `examples/python/`."""

from __future__ import annotations

import argparse
from pathlib import Path
from typing import Callable

import _lpt2d

from .renderer import render, render_still, resolve_frame
from .sampling import plan_ears
from .types import AnimateFn, Shot, Timeline

SettingsFn = Callable[[str], Shot]


def parse_example_args(
    argv: list[str] | None = None,
    *,
    description: str | None,
) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("--hq", action="store_true", help="render the HQ variant")
    parser.add_argument("--frame", type=int, help="render a still frame instead of a video")
    parser.add_argument(
        "--output", type=Path, help="where to write (default: here, by the example's name)"
    )
    parser.add_argument(
        "--sampling",
        choices=("standard", "weighted", "ears"),
        default="standard",
        help="rendering method (EARS trains once on frame zero)",
    )
    parser.add_argument("--save-json", type=Path, help="optional authored shot export path")
    return parser.parse_args(argv)


def run_example(
    *,
    name: str,
    duration: float,
    make_settings: SettingsFn,
    animate: AnimateFn,
    argv: list[str] | None = None,
    description: str | None = None,
    preview_fps: int = 30,
    hq_fps: int = 60,
    preview_crf: int = 18,
    hq_crf: int = 16,
) -> None:
    args = parse_example_args(argv, description=description)
    mode = "hq" if args.hq else "preview"
    settings = make_settings(mode)
    timeline = Timeline(duration, fps=hq_fps if args.hq else preview_fps)

    if args.save_json is not None:
        frame_number = args.frame if args.frame is not None else 0
        shot = resolve_frame(animate, timeline, frame=frame_number, settings=settings)
        _lpt2d.normalize_scene(shot.scene)
        _lpt2d.save_shot(shot, str(args.save_json))
        print(f"saved {args.save_json}")
        return

    sampling = args.sampling
    if sampling == "ears":
        # Fit on the same frame for a movie and for a still picked from it.
        sampling = plan_ears(resolve_frame(animate, timeline, settings=settings))

    if args.frame is not None:
        output = args.output or Path(f"{name}_{mode}_{args.frame:04d}.png")
        render_still(
            animate,
            timeline,
            str(output),
            frame=args.frame,
            settings=settings,
            sampling=sampling,
        )
        return

    output = args.output or Path(f"{name}_{mode}.mp4")
    render(
        animate,
        timeline,
        str(output),
        settings=settings,
        sampling=sampling,
        crf=hq_crf if args.hq else preview_crf,
    )
