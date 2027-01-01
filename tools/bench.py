"""Profile built-in scenes, saved shots or a Round group by GPU stage.

    python tools/bench.py                          # every scene as authored
    python tools/bench.py --round core --size 1920x1080 --rays 1000000
    python tools/bench.py --round core --sampling ears --counts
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
adds the segments traced and the deposits made, from a third. EARS fits one
plan per shot. The pilot column reports this setup separately from frame
time, and the child count excludes the primary rays and the pilot.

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

if __package__:
    from . import bench_round
else:
    import bench_round

ROOT = Path(__file__).resolve().parents[1]


def load(name: str, size: tuple[int, int] | None, rays: int | None):
    path = Path(name) if name.endswith(".json") else ROOT / "scenes" / f"{name}.json"
    doc = json.loads(path.read_text())
    if size:
        doc["canvas"] = {"width": size[0], "height": size[1]}
    if rays is not None:
        doc["trace"]["rays"] = rays
    doc["trace"].pop("denoise", None)  # the time of tracing and drawing; the denoiser adds the same to each
    return _lpt2d.load_shot_json_string(json.dumps(doc))


def prepare(shot, sampling):
    """Use one plan for the frame, stage timings and counters."""
    fit = sampling in bench_round.EARS_METHODS
    session = _lpt2d.RenderSession(
        shot.canvas.width, shot.canvas.height, sampling="weighted" if fit else sampling
    )
    if not fit:
        return session, sampling, {}
    plan, times = bench_round.calibrate_ears(session, shot, sampling, "EARS pilot")
    return session, plan, times


def measure(shot, repeat: int, counts: bool, frame_index: int, sampling: str) -> dict:
    """The fastest of `repeat` frames of a shot, and what its time went to."""
    width, height = shot.canvas.width, shot.canvas.height
    session, method, pilot = prepare(shot, sampling)
    out = {"width": width, "height": height, "sampling": sampling, **pilot}
    # Report the actual rays traced during warm-up.
    out["rays"] = session.render_shot(shot, frame_index).total_rays
    out["frame_ms"] = min(session.render_shot(shot, frame_index).time_ms for _ in range(repeat))
    session.close()

    session = _lpt2d.RenderSession(width, height, profile="times", sampling=method)
    session.render_shot(shot, frame_index)
    steps = ("trace_ms", "deposit_ms", "gather_ms")
    best = None
    for _ in range(repeat):
        before = session.profile()
        session.render_shot(shot, frame_index)
        after = session.profile()
        frame = {step: after[step] - before[step] for step in steps}
        if best is None or sum(frame.values()) < sum(best.values()):
            best = frame
    assert best is not None
    out.update(best)
    out["line_space_mb"] = session.profile()["bytes"] / 2**20
    session.close()

    if counts:
        session = _lpt2d.RenderSession(width, height, profile="counts", sampling=method)
        session.render_shot(shot, frame_index)
        counted = session.profile()
        out["segments"], out["deposits"] = counted["segments"], counted["deposits"]
        if pilot:
            out["extra_paths"] = counted["extra_paths"]
        session.close()
    return out


def time_measures(shot, repeat: int, frame_index: int, sampling: str) -> dict:
    """The fastest and the median of `repeat` calls of each group of measures, in ms."""
    width, height = shot.canvas.width, shot.canvas.height
    session, _, _ = prepare(shot, sampling)
    frame = np.frombuffer(session.render_shot(shot, frame_index).pixels, np.uint8).reshape(
        height, width, 3
    )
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
    parser = argparse.ArgumentParser(description=(__doc__ or "").split("\n\n")[0])
    parser.add_argument(
        "scenes", nargs="*", help="built-in names or shot JSON paths (default: all built-ins)"
    )
    parser.add_argument(
        "--round",
        choices=("all", *bench_round.GROUPS),
        help="profile a group of frozen Round shots",
    )
    parser.add_argument("--size", help="WIDTHxHEIGHT instead of each scene's own")
    parser.add_argument("--rays", type=int, help="rays instead of each scene's own")
    parser.add_argument(
        "--repeat", type=int, default=2, help="frames timed per scene, at least 1 (default 2)"
    )
    parser.add_argument("--sampling", choices=bench_round.SAMPLERS, default="standard")
    parser.add_argument("--counts", action="store_true", help="also count segments and deposits")
    parser.add_argument(
        "--measures", action="store_true", help="time the measures of a frame instead"
    )
    parser.add_argument("--save", type=Path, help="write the measurements as JSON")
    parser.add_argument(
        "--against", type=Path, help="a file written by --save, to compare frame times with"
    )
    args = parser.parse_args()

    if args.repeat < 1:
        parser.error("--repeat must be at least 1")
    size = None
    if args.size:
        try:
            width, height = map(int, args.size.lower().split("x"))
        except ValueError:
            parser.error("--size requires WIDTHxHEIGHT")
        size = width, height
    if args.round and args.scenes:
        parser.error("Choose either --round or individual shots")

    def inputs():
        if args.round:
            for row in bench_round.shots(args.round):
                shot = bench_round.load_shot(_lpt2d, row, size, args.rays)
                yield row["name"], shot, row["frame"], row["sha256"]
        else:
            for name in args.scenes or sorted(
                path.stem for path in (ROOT / "scenes").glob("*.json")
            ):
                yield name, load(name, size, args.rays), 0, None

    if args.measures:
        if args.save or args.against:
            parser.error("--measures only prints")
        for name, shot, frame_index, _ in inputs():
            for group, (best, median) in time_measures(
                shot, args.repeat, frame_index, args.sampling
            ).items():
                print(
                    f"{name:15} {group:18} best {best:6.2f} ms, median {median:6.2f} ms", flush=True
                )
        return 0
    before = json.loads(args.against.read_text()) if args.against else {}

    head = f"{'scene':15} {'frame':>8} {'trace':>8} {'deposit':>8} {'gather':>8} {'Mrays/s':>8}"
    fit = args.sampling in bench_round.EARS_METHODS
    if fit:
        head += f" {'pilot':>7}"
        if args.counts:
            head += f" {'children':>10}"
    if args.counts:
        head += f" {'Mseg':>7} {'Mdep':>8} {'ns/dep':>7}"
    if before:
        head += f" {'was':>8} {'ratio':>6}"
    print(head)

    results = {}
    for name, shot, frame_index, checksum in inputs():
        result = results[name] = measure(shot, args.repeat, args.counts, frame_index, args.sampling)
        if checksum:
            result.update(sha256=checksum, frame=frame_index)
        line = (
            f"{name:15} {result['frame_ms']:8.0f} {result['trace_ms']:8.0f} {result['deposit_ms']:8.0f}"
            f" {result['gather_ms']:8.0f} {result['rays'] / result['frame_ms'] / 1e3:8.2f}"
        )
        if fit:
            line += f" {result['pilot_ms']:7.2f}"
            if args.counts:
                line += f" {result['extra_paths']:10d}"
        if args.counts:
            deposits = result["deposits"]
            each = f"{result['deposit_ms'] * 1e6 / deposits:7.2f}" if deposits else f"{'-':>7}"
            line += f" {result['segments'] / 1e6:7.1f} {deposits / 1e6:8.1f} {each}"
        was = before.get(name)
        if was and all(
            was.get(key) == result.get(key)
            for key in ("width", "height", "rays", "sha256", "frame")
        ):
            line += f" {was['frame_ms']:8.0f} {result['frame_ms'] / was['frame_ms']:6.2f}"
        elif before:
            line += f" {'-':>8} {'-':>6}"
        print(line, flush=True)

    if args.save:
        _lpt2d.write_bytes(str(args.save), (json.dumps(results, indent=1) + "\n").encode())
    return 0


if __name__ == "__main__":
    sys.exit(main())
