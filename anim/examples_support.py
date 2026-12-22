"""Command line shared by the scripts in `examples/python/`."""

from __future__ import annotations

import argparse
from pathlib import Path
from typing import Callable

import _lpt2d

from .renderer import _resolve_frame_shot, render, render_still
from .types import AnimateFn, Shot, Timeline

SettingsFn = Callable[[str], Shot]

REPO_ROOT = Path(__file__).resolve().parents[1]


def parse_example_args(
    argv: list[str] | None = None,
    *,
    description: str | None,
) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("--hq", action="store_true", help="render the HQ variant")
    parser.add_argument("--frame", type=int, help="render a still frame instead of a video")
    parser.add_argument("--output", type=Path, help="explicit output path")
    parser.add_argument("--save-json", type=Path, help="optional authored shot export path")
    parser.add_argument("--fast", action="store_true", help="pass --fast to the renderer")
    parser.add_argument(
        "--quads",
        dest="line_space",
        action="store_false",
        help="draw rays as blended quads instead of accumulating them in line space (docs/LINE_SPACE.md)",
    )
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
        shot = _resolve_frame_shot(settings, animate(timeline.context_at(frame_number)), None)
        _lpt2d.save_shot(shot, str(args.save_json))
        print(f"saved {args.save_json}")
        return

    if args.frame is not None:
        output = args.output or (REPO_ROOT / f"{name}_{mode}_{args.frame:04d}.png")
        render_still(
            animate,
            timeline,
            str(output),
            frame=args.frame,
            settings=settings,
            fast=args.fast,
            line_space=args.line_space,
        )
        return

    output = args.output or (REPO_ROOT / f"{name}_{mode}.mp4")
    render(
        animate,
        timeline,
        str(output),
        settings=settings,
        fast=args.fast,
        line_space=args.line_space,
        crf=hq_crf if args.hq else preview_crf,
    )
