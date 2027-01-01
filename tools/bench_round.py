"""Compare two native builds on Round, checking exact HDR and RGB bytes.

Run from the repository root with Python and NumPy. See benchmarks/round/README.md.
"""

import argparse
import hashlib
import importlib.machinery
import importlib.util
import json
import statistics
import subprocess
import sys
import time
from contextlib import ExitStack, contextmanager
from dataclasses import dataclass
from functools import partial
from pathlib import Path
from typing import IO

SUITE = Path(__file__).resolve().parents[1] / "benchmarks" / "round"
GROUPS = ("core", "stress", "motion")
EARS_METHODS = ("ears", "ears-roulette")
SAMPLERS = ("standard", "weighted", *EARS_METHODS)
# Attribution controls for the quality study. Both pay for the same pilot.
PILOT_METHODS = (*EARS_METHODS, "batch", "fixed")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def shots(group="all"):
    rows = json.loads((SUITE / "manifest.json").read_bytes())
    names = [row["name"] for row in rows]
    if len(set(names)) != len(rows) or set(names) != {
        p.stem for p in (SUITE / "shots").glob("*.json")
    }:
        raise ValueError("Round needs exactly one manifest entry per shot")
    if {row["group"] for row in rows} != set(GROUPS):
        raise ValueError("Unexpected or missing Round group")
    return [row for row in rows if group in ("all", row["group"])]


def shot_bytes(row):
    path = row.get("file", f"shots/{row['name']}.json")
    data = (SUITE / path).read_bytes()
    if digest(data) != row["sha256"]:
        raise ValueError(f"Changed input {row['name']}")
    return data


def load_shot(lib, row, size, rays):
    shot = lib.load_shot_json_string(shot_bytes(row).decode())
    if size:
        shot.canvas = lib.Canvas(*size)
    if rays is not None:
        shot.trace.rays = rays
    if hasattr(shot.trace, "denoise"):
        shot.trace.denoise = False  # the light as it is traced is what is compared
    return shot


def extension(build):
    matches = [build / ("_lpt2d" + suffix) for suffix in importlib.machinery.EXTENSION_SUFFIXES]
    found = [path for path in matches if path.is_file()]
    if len(found) != 1:
        raise ValueError(f"Expected one _lpt2d extension for this Python in {build}")
    return found[0].resolve()


def calibration(run, fields, name):
    """Keep setup warm-up separate. The measured decision must be repeatable."""
    samples = []
    decision = None
    for _ in range(4):
        start = time.perf_counter_ns()
        result = run()
        samples.append((time.perf_counter_ns() - start) / 1e6)
        values = {key: getattr(result, key) for key in fields}
        if decision is not None and decision != values:
            raise RuntimeError(f"Unstable calibration for {name}")
        decision = values
    assert decision is not None
    return result, {
        **decision,
        "warmup_ms": samples[0],
        "pilot_samples_ms": samples[1:],
        "pilot_ms": statistics.median(samples[1:]),
    }


def calibrate_ears(session, shot, sampling, name, **options):
    if sampling in EARS_METHODS:
        run = partial(session.train_ears, shot, split=sampling == "ears", **options)
    else:
        rate = 4.0 if sampling == "fixed" else None
        run = partial(session._sampling_control, shot, rate=rate, **options)
    plan, summary = calibration(
        run,
        ("pilot_rays", "decisions", "splits", "terminated"),
        name,
    )
    summary["mode"] = getattr(plan, "mode", None)
    return plan, summary


def worker(binary, width, height, sampling):
    import numpy as np

    # Load this binary explicitly even with an editable installation.
    spec = importlib.util.spec_from_file_location("_lpt2d", binary)
    if spec is None or spec.loader is None:
        raise ImportError(f"Cannot load the native extension from {binary}")
    lib = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(lib)
    # Always named, whatever a build's default is. One from before there was a choice has only the standard.
    method = "weighted" if sampling in PILOT_METHODS else sampling
    chooses = "sampling" in (lib.RenderSession.__init__.__doc__ or "")
    options = {"sampling": method} if chooses or method != "standard" else {}
    session = None if sampling == "planned" else lib.RenderSession(width, height, **options)
    try:
        # Retain just the last pair of buffers for on-demand comparison.
        buffers = {}
        for line in sys.stdin:
            request = json.loads(line)
            if isinstance(request, str):
                sys.stdout.buffer.write(buffers[request])
                sys.stdout.buffer.flush()
                continue
            buffers.clear()
            row, rays = request["row"], request["rays"]
            shot = load_shot(lib, row, (width, height), rays)
            if "plan" in request and sampling in PILOT_METHODS:
                # The last calibration installs the policy used for all
                # following budgets and frames of this case.
                _, reply = calibrate_ears(session, shot, sampling, row["name"], **request["plan"])
                print(json.dumps(reply), flush=True)
                continue
            if "plan" in request:
                if session is not None:
                    session.close()
                plan, reply = calibration(
                    partial(lib.plan_sampling, shot, **request["plan"]),
                    ("lamps", "shares", "pilot_rays"),
                    row["name"],
                )
                session = lib.RenderSession(width, height, sampling=plan)
                print(json.dumps(reply), flush=True)
                continue
            if session is None:
                raise RuntimeError("Plan the lamp allocation before rendering")
            if "estimate" in request:
                _, reply = calibration(
                    partial(session.estimate_rays, shot, **request["estimate"]),
                    ("rays", "pilot_rays", "pilot_noise", "predicted_noise"),
                    row["name"],
                )
                print(json.dumps(reply), flush=True)
                continue
            frame = row["frame"]
            if request["seed"] is not None:
                shot.trace.seed_mode = "decorrelated"
                frame = request["seed"]
            render = session.render_animation_frame if request["animation"] else session.render_shot
            # A paired regression run treats each row as an independent
            # still. Quality trials install their own plan for the whole clip.
            fit = sampling in EARS_METHODS and request.get("fit", False)
            start = time.perf_counter_ns()
            if fit:
                plan = session.train_ears(shot, split=sampling == "ears")
                fitted = time.perf_counter_ns()
            image = render(shot, frame)
            rendered = time.perf_counter_ns()
            light = session.read_light()
            read = time.perf_counter_ns()
            buffers.update(rgb=image.pixels, hdr=light.tobytes())
            # Local shots can deliberately be black, including during a fade. Every
            # shot in the fixed Round corpus is known to have visible light.
            local = row.get("group") == "local"
            if (
                (image.total_rays != rays and not (local and image.total_rays == 0))
                or len(buffers["rgb"]) != width * height * 3
                or light.shape != (height, width, 3)
                or light.dtype != np.float32
                or not np.isfinite(light).all()
                or (not local and not light.any())
            ):
                raise RuntimeError(f"Invalid frame {row['name']}, rays={image.total_rays}")
            reply = {
                "frame_ms": (rendered - start) / 1e6,
                "traced_rays": getattr(image, "traced_rays", image.total_rays),
                "read_light_ms": (read - rendered) / 1e6,
                "rgb": digest(buffers["rgb"]),
                "hdr": digest(buffers["hdr"]),
            }
            if fit:
                reply.update(pilot_ms=(fitted - start) / 1e6, pilot_rays=plan.pilot_rays)
            print(json.dumps(reply), flush=True)
            del image, light
    finally:
        if session is not None:
            session.close()


def delta(before, after, key):
    """Absolute per-channel errors and the fraction of pixels with any numeric change."""
    import numpy as np

    dtype = np.uint8 if key == "rgb" else np.float32
    a, b = (np.frombuffer(data, dtype).reshape(-1, 3) for data in (before, after))
    error = np.subtract(a, b, dtype=np.float64)
    np.abs(error, out=error)
    return {
        "changed_fraction": float(np.any(error, axis=1).mean()),
        "mean_abs": float(error.mean()),
        "max_abs": float(error.max()),
    }


@dataclass(frozen=True)
class Worker:
    """The receiver must read exactly as many pixels as this process writes."""

    width: int
    height: int
    stdin: IO[bytes]
    stdout: IO[bytes]


@contextmanager
def renderer(binary, size: tuple[int, int], method):
    command = [sys.executable, __file__, "_worker", str(binary), *map(str, size), method]
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
        assert proc.stdin is not None and proc.stdout is not None
        yield Worker(*size, proc.stdin, proc.stdout)
        proc.stdin.close()
        if proc.wait():
            raise RuntimeError("Renderer failed on shutdown")


@contextmanager
def renderers(binaries, size, *, methods=None):
    """One persistent, isolated GL session per binary, driven serially by the caller."""
    if methods is None:
        methods = ["standard"] * len(binaries)
    with ExitStack() as stack:
        yield [
            stack.enter_context(renderer(build, size, method))
            for build, method in zip(binaries, methods, strict=True)
        ]


def render(worker, row, rays, *, seed=None, animation=False, fit=False):
    return response(worker, row, rays, seed=seed, animation=animation, fit=fit)


def response(worker, row, rays, **options):
    request(worker, {"row": row, "rays": rays, **options})
    reply = worker.stdout.readline()
    if not reply:
        raise RuntimeError(f"Worker exited on {row['name']}")
    return json.loads(reply)


def request(worker, value):
    worker.stdin.write((json.dumps(value) + "\n").encode())
    worker.stdin.flush()


def read_buffer(worker, key):
    request(worker, key)
    size = worker.width * worker.height * 3 * (1 if key == "rgb" else 4)
    data = worker.stdout.read(size)
    if len(data) != size:
        raise RuntimeError(f"Incomplete {key} buffer")
    return data


def differences(results):
    """Keep A/B discrepancies separate from changes within a build."""
    failures = []
    for name, result in results.items():
        for key in ("rgb", "hdr"):
            pairs = result[key]
            if any(a != b for a, b in pairs):
                stats = result["delta"][key]
                failures.append(
                    f"{name}/{key} differs between builds — {stats['changed_fraction']:.3%} pixels changed, "
                    f"mean absolute difference {stats['mean_abs']:.5g}, max {stats['max_abs']:.5g}"
                )
            for i, label in enumerate(("baseline", "candidate")):
                if any(pair[i] != pairs[0][i] for pair in pairs):
                    failures.append(f"{name}/{key} changed within {label}")
    return failures


def compare(args):
    rows = shots(args.group)
    binaries = [extension(path) for path in (args.before, args.after)]
    if binaries[0].samefile(binaries[1]):
        raise ValueError("Both builds resolve to the same extension")
    report = {
        "width": args.width,
        "height": args.width * 9 // 16,
        "rays": args.rays,
        "sampling": args.sampling,
        "group": args.group,
        "repeat": args.repeat,
        "order": "manifest per pass",
        "manifest": digest((SUITE / "manifest.json").read_bytes()),
        "builds": [{"path": str(path), "sha256": digest(path.read_bytes())} for path in binaries],
        "results": {},
    }
    print(f"Round {args.group}   {args.width} × {report['height']}   {args.rays:,} rays")
    print(f"{'shot':20} {'before':>9} {'after':>9}     {'change':>7}")
    size = report["width"], report["height"]
    fit = args.sampling in EARS_METHODS
    with renderers(binaries, size, methods=[args.sampling] * 2) as workers:

        def pair(row, reverse=False):
            name = row["name"]
            order = workers[::-1] if reverse else workers
            values = [render(p, row, args.rays, fit=fit) for p in order]
            if reverse:
                values.reverse()
            result = report["results"].setdefault(
                name, {"samples": [], "read_light_samples": [], "rgb": [], "hdr": []}
            )
            for key in ("rgb", "hdr"):
                a, b = (v[key] for v in values)
                result[key].append([a, b])
                # Fetch only the first differing pair per buffer, outside the timer.
                if a != b and key not in result.get("delta", {}):
                    before, after = (read_buffer(p, key) for p in workers)
                    result.setdefault("delta", {})[key] = delta(before, after, key)
            return values

        # Warm the shaders once, then render the sequence in order on every
        # pass. Repeating one frame would hide rebuilds when geometry moves.
        for row in rows:
            pair(row)
        for i in range(args.repeat):
            for row in rows:
                result = report["results"][row["name"]]
                values = pair(row, i % 2 == 0)
                result["samples"].append([v["frame_ms"] for v in values])
                result["read_light_samples"].append([v["read_light_ms"] for v in values])
                if fit:
                    result.setdefault("pilot_samples", []).append([v["pilot_ms"] for v in values])
                    result.setdefault("pilot_rays", []).append([v["pilot_rays"] for v in values])

        for name, result in report["results"].items():
            a, b = map(statistics.median, zip(*result["samples"], strict=True))
            result["median_ms"] = [a, b]
            result["read_light_median_ms"] = [
                statistics.median(times)
                for times in zip(*result["read_light_samples"], strict=True)
            ]
            print(f"{name:20} {a:9.2f} {b:9.2f} ms  {100 * (b / a - 1):+6.1f}%", flush=True)

        # Revisit the opening frames in a different order of scene changes.
        for row in rows:
            if row["group"] == "motion" and row["frame"] == 0:
                pair(row)

    failures = differences(report["results"])
    report["failures"] = failures
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with args.out.open("x") as stream:
        json.dump(report, stream, indent=2)
        stream.write("\n")
    if failures:
        raise SystemExit("\n".join(failures))
    print(f"{len(rows)} shots matched in RGB and HDR, including warm-ups and revisits.")


if __name__ == "__main__":
    if sys.argv[1:2] == ["_worker"]:
        worker(sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), sys.argv[5])
    else:
        parser = argparse.ArgumentParser(
            description=__doc__, formatter_class=argparse.ArgumentDefaultsHelpFormatter
        )
        parser.add_argument(
            "before", type=Path, help="directory containing the baseline _lpt2d extension"
        )
        parser.add_argument(
            "after", type=Path, help="directory containing the candidate _lpt2d extension"
        )
        parser.add_argument(
            "--group", choices=("all", *GROUPS), default="all", help="shot selection"
        )
        parser.add_argument(
            "--width", type=int, default=960, help="16:9 canvas width, a multiple of 16"
        )
        parser.add_argument("--rays", type=int, default=500_000, help="rays per frame")
        parser.add_argument(
            "--sampling",
            choices=SAMPLERS,
            default="standard",
            help="method for both builds, including an independent fit per shot for EARS",
        )
        parser.add_argument(
            "--repeat", type=int, default=2, help="timed renders per build after warm-up"
        )
        parser.add_argument("--out", type=Path, required=True, help="new JSON report path")
        args = parser.parse_args()
        if args.width % 16 or min(args.width, args.rays, args.repeat) < 1:
            parser.error("Use positive settings and a width divisible by 16")
        if args.out.exists():
            parser.error(f"Report already exists at {args.out}")
        try:
            compare(args)
        except (ValueError, OSError, RuntimeError) as error:
            parser.error(str(error))
