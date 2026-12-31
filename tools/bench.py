"""Time the renderer on the built-in scenes, and say what the time goes to.

    python tools/bench.py                          # every scene as authored
    python tools/bench.py shots/crown.json shots/swell.json --rays 40000000
    python tools/bench.py prism mirrors --size 3840x2160
    python tools/bench.py --save .scratch/before.json
    python tools/bench.py --against .scratch/before.json
    python tools/bench.py prism --measures --size 1920x1080 --repeat 30

Not part of the test suite. Each scene is rendered `--repeat` times in one
session after a frame that warms it up, and the fastest frame is kept: the
frame time is that of a session that measures nothing, and the split into
tracing, depositing into line space and gathering it is that of a second
session that waits for the GPU after each step (docs/LINE_SPACE.md). `--counts`
adds the segments traced and the deposits made, from a third.

`--measures` times the measures of a rendered frame instead (docs/FRAME_ANALYSIS.md),
each group by itself, from the call to the numbers in Python; `look` is the
display stage alone, the frame read back and nothing measured.

Timings on a shared GPU move by several percent from run to run: compare two
runs made one after the other, and nothing else running on the GPU.
"""

from __future__ import annotations

import argparse
import json
import statistics
import sys
import time
from pathlib import Path

import numpy as np

import _lpt2d

ROOT = Path(__file__).resolve().parents[1]


def load(name: str, size: tuple[int, int] | None, rays: int | None):
    path = Path(name) if name.endswith(".json") else ROOT / "scenes" / f"{name}.json"
    doc = json.loads(path.read_text())
    if size:
        doc["canvas"] = {"width": size[0], "height": size[1]}
    if rays is not None:
        doc["trace"]["rays"] = rays
    return _lpt2d.load_shot_json_string(json.dumps(doc))


def measure(shot, repeat: int, counts: bool) -> dict:
    """The fastest of `repeat` frames of a shot, and what its time went to."""
    width, height = shot.canvas.width, shot.canvas.height
    out = {"width": width, "height": height}

    session = _lpt2d.RenderSession(width, height)
    out["rays"] = session.render_shot(shot).total_rays  # and the first frame of a session sets it up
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


def time_measures(shot, repeat: int) -> dict:
    """The fastest and the median of `repeat` calls of each group of measures, in ms."""
    width, height = shot.canvas.width, shot.canvas.height
    session = _lpt2d.RenderSession(width, height)
    frame = np.frombuffer(session.render_shot(shot).pixels, np.uint8).reshape(height, width, 3)
    region = np.zeros((height, width), bool)
    region[height // 4 : 3 * height // 4, width // 4 : 3 * width // 4] = True
    calls = {
        "look": lambda: session.postprocess(shot.look),
        "tone": lambda: session.measure("tone"),
        "color": lambda: session.measure("color"),
        "detail": lambda: session.measure("detail"),
        "tone+color+detail": lambda: session.measure("tone", "color", "detail"),
        "edges": lambda: session.measure("edges"),
        "hold": lambda: session.measure("hold"),
        "separation": lambda: session.measure("separation", region=region),
        "against": lambda: session.measure(against=frame),
    }
    out = {}
    for name, call in calls.items():
        call()  # the first makes what it needs on the GPU
        times = []
        for _ in range(repeat):
            start = time.perf_counter()
            call()
            times.append(1e3 * (time.perf_counter() - start))
        out[name] = (min(times), statistics.median(times))
    session.close()
    return out


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument(
        "scenes", nargs="*", help="built-in names or shot JSON paths (default: all built-ins)"
    )
    parser.add_argument("--size", help="WIDTHxHEIGHT instead of each scene's own")
    parser.add_argument("--rays", type=int, help="rays instead of each scene's own")
    parser.add_argument("--repeat", type=int, default=2, help="frames timed per scene, at least 1 (default 2)")
    parser.add_argument("--counts", action="store_true", help="also count segments and deposits")
    parser.add_argument("--measures", action="store_true", help="time the measures of a frame instead")
    parser.add_argument("--save", type=Path, help="write the measurements as JSON")
    parser.add_argument("--against", type=Path, help="a file written by --save, to compare frame times with")
    args = parser.parse_args()

    if args.repeat < 1:
        parser.error("--repeat must be at least 1")
    names = args.scenes or sorted(path.stem for path in (ROOT / "scenes").glob("*.json"))
    size = tuple(int(side) for side in args.size.lower().split("x")) if args.size else None
    if args.measures:
        if args.save or args.against:
            parser.error("--measures only prints")
        for name in names:
            for group, (best, median) in time_measures(load(name, size, args.rays), args.repeat).items():
                print(f"{name:15} {group:18} best {best:6.2f} ms, median {median:6.2f} ms", flush=True)
        return 0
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
            deposits = result["deposits"]
            each = f"{result['deposit_ms'] * 1e6 / deposits:7.2f}" if deposits else f"{'-':>7}"
            line += f" {result['segments'] / 1e6:7.1f} {deposits / 1e6:8.1f} {each}"
        was = before.get(name)
        if was and all(was[key] == result[key] for key in ("width", "height", "rays")):
            line += f" {was['frame_ms']:8.0f} {result['frame_ms'] / was['frame_ms']:6.2f}"
        elif before:
            line += f" {'-':>8} {'-':>6}"
        print(line, flush=True)

    if args.save:
        _lpt2d.write_bytes(str(args.save), (json.dumps(results, indent=1) + "\n").encode())
    return 0


if __name__ == "__main__":
    sys.exit(main())
