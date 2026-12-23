"""Time the renderer on the built-in scenes, and say what the time goes to.

    python tools/bench.py                          # every scene as authored
    python tools/bench.py prism mirrors --size 3840x2160
    python tools/bench.py --save .scratch/before.json
    python tools/bench.py --against .scratch/before.json

Not part of the test suite. Each scene is rendered `--repeat` times in one
session after a frame that warms it up, and the fastest frame is kept: the
frame time is that of a session that measures nothing, and the split into
tracing, depositing into line space and gathering it is that of a second
session that waits for the GPU after each step (docs/LINE_SPACE.md). `--counts`
adds the segments traced and the deposits made, from a third.

Timings on a shared GPU move by several percent from run to run: compare two
runs made one after the other, and nothing else running on the GPU.
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import _lpt2d

ROOT = Path(__file__).resolve().parents[1]


def load(name: str, size: tuple[int, int] | None, rays: int | None):
    doc = json.loads((ROOT / "scenes" / f"{name}.json").read_text())
    if size:
        doc["canvas"] = {"width": size[0], "height": size[1]}
    if rays:
        doc["trace"]["rays"] = rays
    return _lpt2d.load_shot_json_string(json.dumps(doc))


def measure(shot, repeat: int, counts: bool) -> dict:
    """The fastest of `repeat` frames of a shot, and what its time went to."""
    width, height = shot.canvas.width, shot.canvas.height
    out = {"width": width, "height": height, "rays": shot.trace.rays}

    session = _lpt2d.RenderSession(width, height)
    session.render_shot(shot)  # the first frame of a session also sets it up
    out["frame_ms"] = min(session.render_shot(shot).time_ms for _ in range(repeat))
    session.close()

    session = _lpt2d.RenderSession(width, height, profile="times")
    session.render_shot(shot)
    steps = ("trace_ms", "deposit_ms", "gather_ms")
    best = None
    for _ in range(repeat):
        before = session.profile()
        session.render_shot(shot)
        after = session.profile()
        frame = {step: after[step] - before[step] for step in steps}
        if best is None or sum(frame.values()) < sum(best.values()):
            best = frame
    out.update(best)
    out["line_space_mb"] = session.profile()["bytes"] / 2**20
    session.close()

    if counts:
        session = _lpt2d.RenderSession(width, height, profile="counts")
        session.render_shot(shot)
        counted = session.profile()
        out["segments"], out["deposits"] = counted["segments"], counted["deposits"]
        session.close()
    return out


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("scenes", nargs="*", help="built-in scenes by name (default: all)")
    parser.add_argument("--size", help="WIDTHxHEIGHT instead of each scene's own")
    parser.add_argument("--rays", type=int, help="rays instead of each scene's own")
    parser.add_argument("--repeat", type=int, default=2, help="frames timed per scene, at least 1 (default 2)")
    parser.add_argument("--counts", action="store_true", help="also count segments and deposits")
    parser.add_argument("--save", type=Path, help="write the measurements as JSON")
    parser.add_argument("--against", type=Path, help="a file written by --save, to compare frame times with")
    args = parser.parse_args()

    if args.repeat < 1:
        parser.error("--repeat must be at least 1")
    names = args.scenes or sorted(path.stem for path in (ROOT / "scenes").glob("*.json"))
    size = tuple(int(side) for side in args.size.lower().split("x")) if args.size else None
    before = json.loads(args.against.read_text()) if args.against else {}

    head = f"{'scene':15} {'frame':>8} {'trace':>8} {'deposit':>8} {'gather':>8} {'Mrays/s':>8}"
    if args.counts:
        head += f" {'Mseg':>7} {'Mdep':>8} {'ns/dep':>7}"
    if before:
        head += f" {'was':>8} {'ratio':>6}"
    print(head)

    results = {}
    for name in names:
        result = results[name] = measure(load(name, size, args.rays), args.repeat, args.counts)
        line = (
            f"{name:15} {result['frame_ms']:8.0f} {result['trace_ms']:8.0f} {result['deposit_ms']:8.0f}"
            f" {result['gather_ms']:8.0f} {result['rays'] / result['frame_ms'] / 1e3:8.2f}"
        )
        if args.counts:
            deposits = max(result["deposits"], 1)
            line += f" {result['segments'] / 1e6:7.1f} {deposits / 1e6:8.1f} {result['deposit_ms'] * 1e6 / deposits:7.2f}"
        was = before.get(name)
        if was and all(was[key] == result[key] for key in ("width", "height", "rays")):
            line += f" {was['frame_ms']:8.0f} {result['frame_ms'] / was['frame_ms']:6.2f}"
        elif before:
            line += f" {'-':>8} {'-':>6}"
        print(line, flush=True)

    if args.save:
        args.save.write_text(json.dumps(results, indent=1) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
