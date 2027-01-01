"""Measure fixed-budget convergence and compare sampling methods on Round.

Both methods share a reference build and sampler. See benchmarks/round/README.md.
"""

import argparse
import csv
import json
import math
import statistics
from dataclasses import dataclass
from pathlib import Path

import numpy as np

if __package__:
    from . import bench_round as suite
else:
    import bench_round as suite

REFERENCE_START = 1 << 30
ERROR_METRICS = ("rmse", "coarse_rmse", "worst_tile_rmse")
TIMING_TRIALS = 4


@dataclass(frozen=True)
class Case:
    name: str
    rows: list[dict]
    calibration: dict | None = None


def snapshot(path, frame=0):
    """Pin a local shot before either build loads it, just as for Round."""
    return {
        "name": path.stem,
        "group": "local",
        "file": str(path.resolve()),
        "frame": frame,
        "sha256": suite.digest(path.read_bytes()),
    }


def study_cases(group, sources):
    """Resolve the pinned continuation study by content, without private paths."""
    catalog = {row["sha256"]: row for row in suite.shots("core")}
    with (suite.SUITE / "continuation.csv").open(newline="") as stream:
        entries = [r for r in csv.DictReader(stream) if r["group"] == group]
    required = {r["sha256"] for r in entries} - catalog.keys()
    for path in sources.rglob("*.json"):
        row = snapshot(path)
        if row["sha256"] in required:
            catalog[row["sha256"]] = row
            required.remove(row["sha256"])
            if not required:
                break
    clips = {}
    for entry in entries:
        name, frame, sha = entry["case"], int(entry["frame"]), entry["sha256"]
        if sha not in catalog:
            raise ValueError(f"Missing {name} frame {frame} ({sha}) in {sources}")
        row = dict(catalog[sha], frame=frame)
        # Local labels can contain private filenames. Keep only the study ID.
        if row["group"] == "local":
            row["name"] = f"{name}-{frame}"
        clips.setdefault(name, []).append(row)
    for name, rows in clips.items():
        if [r["frame"] for r in rows] == [0]:
            yield Case(name, rows)
        elif [r["frame"] for r in rows] == [0, 91, 92, 93]:
            yield Case(name, rows[1:], rows[0])
        else:
            raise ValueError(f"Incomplete or duplicate frames in {name}")


def cases(group, names=(), *, sources=None):
    if group in ("main", "split"):
        yield from study_cases(group, sources)
    elif group == "adjacent":
        adjacent = json.loads((suite.SUITE / "adjacent/manifest.json").read_bytes())
        clips = {}
        for r in adjacent:
            clips.setdefault(r["name"].rsplit("-", 1)[0], []).append(
                dict(r, file=f"adjacent/{r['name']}.json")
            )
        for r in suite.shots("motion"):
            if r["frame"] in (0, 37):
                clips[r["name"].rsplit("-", 1)[0]].append(r)
        for name, rows in clips.items():
            rows.sort(key=lambda r: r["frame"])
            if [r["frame"] for r in rows] != [0, 36, 37, 38]:
                raise ValueError(f"Incomplete or duplicate frames in {name}")
            yield Case(name, rows[1:], rows[0])
    elif names:
        catalog = {row["name"]: row for row in suite.shots()}
        seen = set()
        for item in names:
            path = Path(item)
            row = snapshot(path) if path.suffix.lower() == ".json" else catalog.get(item)
            if row is None:
                raise ValueError(f"Unknown Round shot {item!r}. Use a name or a .json file")
            if row["name"] in seen:
                raise ValueError(f"Duplicate shot name {row['name']!r} in the same report")
            seen.add(row["name"])
            yield Case(row["name"], [row])
    else:
        for row in suite.shots(group):
            yield Case(row["name"], [row])


def authored_rays(rows):
    counts = set()
    for row in rows:
        trace = json.loads(suite.shot_bytes(row)).get("trace")
        rays = trace.get("rays") if isinstance(trace, dict) else None
        if type(rays) is not int or not 1 <= rays <= 2**32:
            raise ValueError(f"{row['name']} needs a stored trace.rays from 1 to 2^32")
        counts.add(rays)
    if len(counts) != 1:
        raise ValueError("A clip with varying ray counts needs explicit --rays")
    return counts.pop()


def reference_budget(target):
    """Aim for eight times the target, rounded up to a complete Sobol block."""
    return min(2**32, 1 << (8 * target - 1).bit_length())


def authored_budgets(rows):
    """Keep the original frame as the highest point on each curve."""
    target = authored_rays(rows)
    if target > 2**29:
        raise ValueError("The authored budget needs room for an eightfold reference")
    budgets = sorted({max(1, round(target * f / 8)) for f in (2, 4, 5, 6, 7, 8)})
    return budgets, reference_budget(target)


def tiles(values):
    """Spatial means per channel, including the edges without tiny leftover strips."""
    _, h, w, _ = values.shape
    y = np.linspace(0, h, max(1, h // 16) + 1, dtype=int)
    x = np.linspace(0, w, max(1, w // 16) + 1, dtype=int)
    sums = np.add.reduceat(values, x[:-1], axis=2)
    sums = np.add.reduceat(sums, y[:-1], axis=1)
    return sums / np.outer(np.diff(y), np.diff(x))[..., None]


class Reference:
    """Reduce two independent renders once for every method and budget.

    Each array has shape (frames, height, width, channels). Use double precision
    before subtracting, including for differences between consecutive RGB frames.
    """

    def __init__(self, a, b):
        self.target = np.add(a, b, dtype=np.float64)
        self.target *= 0.5
        self.target.setflags(write=False)
        diff = np.subtract(a, b, dtype=np.float64)
        self.floor = np.square(diff, out=diff).mean() / 4
        self.rms = math.sqrt(np.square(self.target, out=diff).mean())


class Errors:
    """Accumulate one method at one budget against the shared reference."""

    def __init__(self, reference):
        self.reference = reference
        self.total = np.zeros_like(reference.target)
        self.patches = []
        self.coarse = []
        self.mse = []

    def add(self, trial):
        error = trial - self.reference.target
        self.total += error
        # Pool signed errors first to expose noise that moves many pixels together.
        self.coarse.append(np.square(tiles(error)).mean(axis=(1, 2, 3)))
        square = np.square(error, out=error)
        self.mse.append(square.mean(axis=(1, 2, 3)))
        self.patches.append(tiles(square).mean(axis=-1))

    def report(self):
        n = len(self.mse)
        mean_error = self.total / n
        trial_mse = np.mean(self.mse, axis=1).tolist()
        trial_coarse = np.mean(self.coarse, axis=1).tolist()
        mse = statistics.mean(trial_mse)
        drift = mean_error.mean(axis=(0, 1, 2)).tolist()
        mean_square = np.square(mean_error, out=mean_error).mean()
        # The common reference cancels in the between-trial sample variance.
        variance = max(0.0, (mse - mean_square) * n / (n - 1))
        patches = np.sum(self.patches, axis=0)
        # A match near the crossover may depend on one lucky scramble. Retain
        # the errors with each paired trial omitted, including a fresh search
        # for the worst tile. The raw images can still be discarded after add().
        omitted = [
            {
                "rmse": math.sqrt(statistics.mean(trial_mse[:i] + trial_mse[i + 1 :])),
                "coarse_rmse": math.sqrt(statistics.mean(trial_coarse[:i] + trial_coarse[i + 1 :])),
                "worst_tile_rmse": math.sqrt(np.max(patches - patch) / (n - 1)),
            }
            for i, patch in enumerate(self.patches)
        ]
        result = {
            "rmse": math.sqrt(mse),
            "coarse_rmse": math.sqrt(statistics.mean(trial_coarse)),
            "worst_tile_rmse": math.sqrt(np.max(patches) / n),
            "omit_one": omitted,
            "noise_rms": math.sqrt(variance),
            "reference_rms": self.reference.rms,
            "reference_noise_rms": math.sqrt(self.reference.floor),
            "channel_drift": drift,
            # A signed estimate. Negative values are possible even for a perfect match.
            "bias_squared": float(mean_square - variance / n - self.reference.floor),
            "sample_mse": trial_mse,
        }
        # A pooled gain can conceal a regression at a quiet point in a clip.
        if len(self.total) > 1:
            result["by_frame"] = [
                {
                    "rmse": math.sqrt(m),
                    "coarse_rmse": math.sqrt(c),
                    "worst_tile_rmse": math.sqrt(p.max() / n),
                }
                for m, c, p in zip(
                    np.mean(self.mse, axis=0), np.mean(self.coarse, axis=0), patches, strict=True
                )
            ]
        return result


def changes(frames):
    """Signed frame differences. Compare these with the corresponding reference differences."""
    return np.subtract(frames[1:], frames[:-1], dtype=np.float64)


def render(worker, rows, rays, seed, vary, *, warmup=False):
    shape = (len(rows), worker.height, worker.width, 3)
    images = (
        {} if warmup else {"hdr": np.empty(shape, np.float32), "rgb": np.empty(shape, np.uint8)}
    )
    times, hashes, traced = [], [], []
    for i, row in enumerate(rows):
        result = suite.render(
            worker, row, rays, seed=seed + i if vary else seed, animation=len(rows) > 1
        )
        times.append(result["frame_ms"])
        traced.append(result["traced_rays"])
        hashes.append([result["hdr"], result["rgb"]])
        for key, a in images.items():
            raw = suite.read_buffer(worker, key)
            a[i] = np.frombuffer(raw, a.dtype).reshape(a.shape[1:])
    if len(rows) > 1 and not warmup:
        for key in ("hdr", "rgb"):
            images[key + "_change"] = changes(images[key])
    return images, times, hashes, traced


def within(a, b):
    return all(a[m] <= b[m] for m in ERROR_METRICS)


def within_each(candidate, base, metrics, field):
    return all(
        within(a, b)
        for key in metrics
        for a, b in zip(candidate[key].get(field, ()), base[key].get(field, ()), strict=True)
    )


def candidate_rays(trial):
    return trial.get("candidate_rays", trial["rays"])


def matches(trials):
    """Match measured budgets only. Never extrapolate when curves do not overlap."""
    candidates = [(candidate_rays(t), t["runs"][1]) for t in trials]
    metrics = ["hdr", "rgb"]
    if "rgb_change" in candidates[0][1]:
        metrics.extend(("hdr_change", "rgb_change"))

    result = []
    for trial in trials:
        base = trial["runs"][0]
        within_time = [n for n, run in candidates if run["median_ms"] <= base["median_ms"]]
        within_error = []
        stable = []
        checked = []
        for n, run in candidates:
            if not all(within(run[key], base[key]) for key in metrics):
                continue
            match = (run["median_ms"], n, run["rays_per_frame"])
            within_error.append(match)
            if within_each(run, base, metrics, "omit_one"):
                stable.append(match)
                if within_each(run, base, metrics, "by_frame"):
                    checked.append(match)
        result.append(
            {
                "baseline_rays": trial["rays"],
                "most_rays_within_time": max(within_time, default=None),
                "fastest_rays_within_error": min(within_error)[1] if within_error else None,
                "fastest_rays_stable": min(stable)[1] if stable else None,
                "fastest_rays_checked": min(checked)[1] if checked else None,
                "fewest_traced_rays_per_frame_within_error": min(
                    (fresh for _, _, fresh in within_error), default=None
                ),
            }
        )
    return result


def time_budget(sample, workers, rays, reference, first_seed, stride, pilot_ms):
    """Choose one candidate budget per case, without looking at any error measurements."""
    # One warm-up and four timed pairs. Probe a smaller count too, to
    # separate roughly fixed costs such as gathering from the cost per ray.
    block = (TIMING_TRIALS + 1) * stride
    low = (rays + 3) // 4

    def probe(n, start, *, slope=False):
        sizes = [rays, n]
        if slope and low < rays:
            sizes.append(low)
        costs = [[] for _ in sizes]
        for j in range(TIMING_TRIALS + 1):
            order = range(len(sizes))
            for i in reversed(order) if j % 2 else order:
                # The smaller probe has its own seeds to prevent free layer reuse.
                seed = start + j * stride + (block if i == 2 else 0)
                method = int(i > 0)
                worker = workers[method]
                _, ms, _, _ = sample(worker, sizes[i], seed, warmup=True)
                if j:
                    costs[i].append(sum(ms) + pilot_ms[method])
        return {"rays": sizes, "first_seed": start + stride, "clip_ms": costs}

    initial = probe(rays, first_seed, slope=True)
    target, full, *small = map(statistics.median, initial["clip_ms"])
    # Damp a nearly flat or noisy slope. Limit the search to a factor
    # of four in either direction and keep it below the reference count.
    cost = (full - small[0]) / (rays - low) if small else full / rays
    cost = max(cost, full / (4 * rays))

    def adjust(n, difference):
        estimate = round(n + difference / cost) if cost > 0 else n
        return min(reference - 1, 4 * rays, max(low, estimate))

    proposal = adjust(rays, target - full)
    refined = probe(proposal, first_seed + 2 * block)
    target, actual = map(statistics.median, refined["clip_ms"])
    return {
        "initial": initial,
        "refined": refined,
        "candidate_rays": adjust(proposal, target - actual),
    }


def references(worker, rows, rays, first_seed):
    """Only keep the reduced targets and digests, releasing both raw clips."""
    refs = [render(worker, rows, rays, first_seed + i, False) for i in range(2)]
    a, b = [entry[0] for entry in refs]
    return {k: Reference(a[k], b[k]) for k in a}, [r[2] for r in refs]


def calibrate(worker, method, source, rays, args):
    if method not in ("planned", *suite.PILOT_METHODS):
        return None
    options = {"rays": args.pilot_rays or (32768 if method == "planned" else 1024)}
    if method in suite.PILOT_METHODS and args.pilot_seed:
        options["seed"] = args.pilot_seed
    plan = suite.response(worker, source, rays, plan=options)
    plan["input"] = source["sha256"]
    return plan


def cost(times, counts, probes):
    """Charge each independent still or clip for one full calibration."""
    frames = len(times[0])
    setup_ms = sum(p["pilot_ms"] for p in probes)
    setup_rays = sum(p["pilot_rays"] for p in probes)
    return {
        "median_ms": statistics.median((sum(t) + setup_ms) / frames for t in times),
        "rays_per_frame": statistics.mean((sum(t) + setup_rays) / frames for t in counts),
        "traced_rays": counts,
        "frame_ms": times,
    }


def playback(worker, rows, rays, probes):
    """Time the authored seed modes, separately from independent error trials."""
    times, counts = [], []
    for _ in range(TIMING_TRIALS):
        # A standalone render leaves no previous animation frame. A loop
        # ending at its starting point must still pay for its first frame.
        suite.render(worker, rows[-1], rays)
        _, ms, _, traced = render(worker, rows, rays, None, False, warmup=True)
        times.append(ms)
        counts.append(traced)
    return cost(times, counts, probes)


def measure(rows, workers, args, *, reference_worker, plan_row=None):
    def sample(worker, rays, seed, **kwargs):
        return render(worker, rows, rays, seed, args.vary_seeds, **kwargs)

    if args.screen is not None:
        # Only the candidate spends a fraction of the original rays. Independent
        # full-budget renders give a cheaper, noisier common reference.
        target = authored_rays(rows)
        budgets, reference = [target], target
    elif args.authored:
        budgets, reference = authored_budgets(rows)
    else:
        budgets, reference = args.rays, args.reference_rays
    # Reference streams never overlap the trials, even with a different seed per frame.
    stride = len(rows) if args.vary_seeds else 1
    # Keep the reference clips identical when comparing locked and varying seeds.
    targets, hashes = references(reference_worker, rows, reference, args.reference_seed)
    source = plan_row or rows[0]
    methods = [args.baseline_sampling, args.sampling][: len(workers)]
    plans = [
        calibrate(worker, method, source, budgets[-1], args)
        for worker, method in zip(workers, methods, strict=True)
    ]
    estimate = None
    if args.rgb_noise is not None:
        estimate = suite.response(
            workers[1], source, budgets[-1], estimate={"rgb_noise": args.rgb_noise}
        )
        estimate["input"] = source["sha256"]
        budgets = sorted(set(budgets) | {estimate["rays"]})
    timing = None
    if args.match_time is not None:
        timing = time_budget(
            sample,
            workers,
            args.match_time,
            reference,
            args.first_seed + args.seeds * stride,
            stride,
            [p["pilot_ms"] if p else 0 for p in plans],
        )

    def at_budget(rays):
        # All full-size sums and trial buffers die before the next budget.
        # Replay the last seed. Warming with the first would give it free cached light.
        last_seed = args.first_seed + (args.seeds - 1) * stride
        counts_per_run = [rays] * len(workers)
        if args.screen is not None:
            counts_per_run[1] = max(1, round(rays * args.screen))
        elif timing:
            counts_per_run[1] = timing["candidate_rays"]
        warmed = [
            sample(p, n, last_seed, warmup=True)[2]
            for p, n in zip(workers, counts_per_run, strict=True)
        ]
        errors = [{k: Errors(target) for k, target in targets.items()} for _ in workers]
        times = [[] for _ in workers]
        counts = [[] for _ in workers]
        for j in range(args.seeds):
            seed = args.first_seed + j * stride
            order = range(len(workers))
            for i in reversed(order) if j % 2 else order:
                n = counts_per_run[i]
                images, ms, hashes, traced = sample(workers[i], n, seed)
                if seed == last_seed and hashes != warmed[i]:
                    raise RuntimeError(f"Unstable replay of {rows[0]['name']} at {n} rays")
                times[i].append(ms)
                counts[i].append(traced)
                for key in images:
                    errors[i][key].add(images[key])
                del images
        runs = []
        for i, series in enumerate(times):
            probes = [plans[i]] if plans[i] else []
            if i and estimate and rays == estimate["rays"]:
                probes.append(estimate)
            run = cost(series, counts[i], probes)
            run["last_seed_hashes"] = warmed[i]
            run.update({k: v.report() for k, v in errors[i].items()})
            if len(rows) > 1:
                run["playback"] = playback(workers[i], rows, counts_per_run[i], probes)
            runs.append(run)
        trial = {"rays": rays, "runs": runs}
        if args.screen is not None or timing:
            trial["candidate_rays"] = counts_per_run[1]
        return trial

    trials = [at_budget(rays) for rays in budgets]
    return {
        "inputs": [{k: row[k] for k in ("name", "frame", "sha256")} for row in rows],
        "reference_rays": reference,
        "references": hashes,
        "plans": plans,
        "estimate": estimate,
        "timing": timing,
        "trials": trials,
        "matches": matches(trials) if len(workers) > 1 else [],
    }


def compare(args):
    paths = [args.baseline]
    methods = [args.baseline_sampling]
    if (
        args.candidate
        or args.sampling != args.baseline_sampling
        or args.rgb_noise is not None
        or args.screen is not None
        or args.match_time is not None
    ):
        paths.append(args.candidate or args.baseline)
        methods.append(args.sampling)
    binaries = [suite.extension(p) for p in paths]
    reference = (suite.extension(args.reference_build or args.baseline), args.reference_sampling)

    def describe(binary, method):
        return {
            "path": str(binary),
            "sha256": suite.digest(binary.read_bytes()),
            "sampling": method,
        }

    if args.clip:
        calibration = snapshot(args.calibrate_on) if args.calibrate_on else None
        selected = [Case("clip", [snapshot(p, i) for i, p in enumerate(args.clip)], calibration)]
    else:
        selected = list(cases(args.group, args.shot, sources=args.sources))
    report = {
        "width": args.width,
        "height": args.height,
        "group": "local" if args.clip or args.shot else args.group,
        "authored": args.authored,
        "screen": args.screen,
        "match_time": args.match_time,
        "rays": args.rays,
        "rgb_noise": args.rgb_noise,
        "reference_rays": args.reference_rays,
        "reference_first_seed": args.reference_seed,
        "reference_build": describe(*reference),
        "pilot_seed": args.pilot_seed,
        "first_seed": args.first_seed,
        "seeds": args.seeds,
        "vary_seeds": args.vary_seeds,
        "builds": [describe(b, method) for b, method in zip(binaries, methods, strict=True)],
        "results": {},
    }
    if args.screen is not None:
        print(
            "Preliminary screen. Each reference uses the original budget. Confirm with --authored."
        )
    print(
        f"{report['width']} × {report['height']}, {args.seeds} scrambles. "
        f"References use {reference[1]} sampling. Baseline uses {methods[0]} sampling."
        + (f" Candidate uses {methods[1]} sampling." if len(methods) > 1 else "")
    )
    heading = f"{'case':20} {'budget':>10} {'build':>9} {'rays/frame':>10} {'ms':>9} {'HDR RMS':>11} {'RGB RMS':>9} {'tile':>9}"
    print(heading + (f" {'RGB Δ':>9}" if any(len(c.rows) > 1 for c in selected) else ""))
    jobs = list(zip(binaries, methods, strict=True))
    if reference not in jobs:
        jobs.append(reference)
    builds, samplers = zip(*jobs, strict=True)
    with suite.renderers(builds, (args.width, args.height), methods=samplers) as pool:
        workers = pool[: len(methods)]
        for case in selected:
            name = case.name
            result = measure(
                case.rows,
                workers,
                args,
                plan_row=case.calibration,
                reference_worker=pool[jobs.index(reference)],
            )
            report["results"][name] = result
            for t in result["trials"]:
                for i, run in enumerate(t["runs"]):
                    label = "candidate" if i else "baseline"
                    rgb = run["rgb"]
                    n = candidate_rays(t) if i else t["rays"]
                    line = (
                        f"{name:20} {n:10} {label:>9} {run['rays_per_frame']:10.0f} {run['median_ms']:9.3f} "
                        f"{run['hdr']['rmse']:11.4g} {rgb['rmse']:9.3f} {rgb['worst_tile_rmse']:9.3f}"
                    )
                    if "rgb_change" in run:
                        line += f" {run['rgb_change']['rmse']:9.3f}"
                    print(line, flush=True)
                    if "playback" in run:
                        clip = run["playback"]
                        print(
                            f"  Authored playback {clip['median_ms']:.2f} ms, "
                            f"{clip['rays_per_frame']:,.0f} fresh rays/frame.",
                            flush=True,
                        )
                    estimate = result["estimate"]
                    if i and estimate and t["rays"] == estimate["rays"]:
                        print(
                            f"  RGB noise target {args.rgb_noise:g}, "
                            f"predicted {estimate['predicted_noise']:.3f}, "
                            f"measured {rgb['noise_rms']:.3f} codes.",
                            flush=True,
                        )
                if result["timing"]:
                    base, candidate = t["runs"]
                    print(
                        f"  Time target {base['median_ms']:.2f} ms. "
                        f"Measured {candidate['median_ms']:.2f} ms at {candidate_rays(t):,} rays.",
                        flush=True,
                    )
            for method, plan in zip(methods, result["plans"], strict=True):
                if not plan or "splits" not in plan:
                    continue
                print(
                    f"  {method} pilot used {plan['pilot_rays']:,} rays in {plan['pilot_ms']:.2f} ms. "
                    f"Selected {plan['splits']:,} of {plan['decisions']:,} eligible hits for splitting.",
                    flush=True,
                )
            if result["matches"]:
                print(summary(result), flush=True)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with args.out.open("x") as stream:
        json.dump(report, stream, indent=2, allow_nan=False)
        stream.write("\n")


def summary(result):
    """Keep a fast pooled average from hiding a worse individual transition."""
    match = result["matches"][-1]
    target = match["baseline_rays"]
    checked = match["fastest_rays_checked"]
    rays = checked or match["fastest_rays_within_error"]
    if rays is None:
        return f"  No tested budget matched all errors at {target:,} baseline rays."
    trials = result["trials"]
    before = trials[-1]["runs"][0]
    after = next(t["runs"][1] for t in trials if candidate_rays(t) == rays)
    decision = "Matched all observed checks" if checked else "Only matched the pooled errors"
    text = (
        f"  {decision} at {rays:,} rays against {target:,} baseline rays. "
        f"{after['rays_per_frame']:,.0f} fresh rays/frame. "
        f"Time per frame {before['median_ms']:.2f} → {after['median_ms']:.2f} ms."
    )
    if after["median_ms"] >= before["median_ms"]:
        text += " No time saved."
    if "rgb_change" in after:
        for suffix, label in (("", "frames"), ("_change", "transitions")):
            # A two-frame clip has just one transition, already measured in full.
            hdr, rgb = "hdr" + suffix, "rgb" + suffix
            if "by_frame" not in after[hdr]:
                continue
            n = len(after[hdr]["by_frame"])
            passed = sum(
                all(within(after[k]["by_frame"][i], before[k]["by_frame"][i]) for k in (hdr, rgb))
                for i in range(n)
            )
            text += f" {passed}/{n} {label} matched individually."
    if not checked and match["fastest_rays_stable"] is None:
        text += " All pooled matches were sensitive to seed choice."
    return text


def parse_args(argv=None):
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.ArgumentDefaultsHelpFormatter
    )
    parser.add_argument("baseline", type=Path, help="directory with the baseline build")
    parser.add_argument("candidate", type=Path, nargs="?", help="optional second build")
    parser.add_argument(
        "--reference-build", type=Path, help="reference build (defaults to baseline)"
    )
    parser.add_argument(
        "--reference-sampling", choices=("standard", "weighted"), default="standard"
    )
    parser.add_argument(
        "--baseline-sampling",
        choices=("standard", "weighted", *suite.PILOT_METHODS),
        default="standard",
        help="method for the baseline",
    )
    parser.add_argument(
        "--sampling",
        choices=("standard", "weighted", "planned", *suite.PILOT_METHODS),
        help="candidate method (defaults to the baseline method, can use the same build)",
    )
    group = parser.add_mutually_exclusive_group()
    group.add_argument(
        "--group", choices=("all", *suite.GROUPS, "adjacent", "main", "split"), default="core"
    )
    parser.add_argument(
        "--sources", type=Path, help="directory with private study inputs for main or split"
    )
    group.add_argument(
        "--shot", nargs="+", default=(), help="Round shot names or local .json files"
    )
    group.add_argument(
        "--clip", nargs="+", type=Path, help="a short sequence of local shot JSON files in order"
    )
    parser.add_argument(
        "--calibrate-on",
        type=Path,
        help="shot to plan or estimate from instead of the clip's first",
    )
    parser.add_argument("--width", type=int, default=1920, help="canvas width in pixels (1920)")
    parser.add_argument("--height", type=int, help="canvas height in pixels (defaults to 16:9)")
    budget = parser.add_mutually_exclusive_group()
    budget.add_argument(
        "--authored", action="store_true", help="test 1/4 to all of each shot's ray budget"
    )
    budget.add_argument(
        "--screen",
        type=float,
        metavar="FRACTION",
        help="quick comparison of the candidate at this fraction against the original budget",
    )
    budget.add_argument("--rays", type=int, nargs="+", help="increasing budgets for all shots")
    budget.add_argument(
        "--match-time",
        type=int,
        metavar="RAYS",
        help="use separate timings to target the time of this many baseline rays per frame",
    )
    parser.add_argument(
        "--rgb-noise",
        type=float,
        help="also test the candidate's estimated budget for this RMS noise in RGB8 codes",
    )
    parser.add_argument(
        "--reference-rays", type=int, help="rays per reference for explicit budgets"
    )
    parser.add_argument(
        "--reference-seed", type=int, default=REFERENCE_START, help="first of two reference seeds"
    )
    parser.add_argument(
        "--pilot-rays",
        type=int,
        help="rays for EARS (1024) or per pilot per source for planned sampling (32768)",
    )
    parser.add_argument(
        "--pilot-seed", type=int, default=0, help="scramble for continuation pilots"
    )
    parser.add_argument(
        "--seeds", type=int, help="even number of paired trials (6, or 2 for --screen)"
    )
    parser.add_argument("--first-seed", type=int, default=0, help="first trial frame seed")
    parser.add_argument("--vary-seeds", action="store_true", help="change seed within each clip")
    parser.add_argument("--out", type=Path, required=True, help="new JSON report path")
    args = parser.parse_args(argv)
    if args.sampling is None:
        args.sampling = args.baseline_sampling
    if args.height is None:
        if args.width % 16:
            parser.error("Choose a width divisible by 16 or set --height")
        args.height = args.width * 9 // 16
    if min(args.width, args.height) < 1:
        parser.error("Choose positive canvas dimensions")
    if args.screen is not None:
        if not 0 < args.screen <= 1:
            parser.error("Use a ray fraction in (0, 1] for --screen")
        if args.rgb_noise is not None or args.reference_rays is not None:
            parser.error("--screen sets both budgets and the reference count from each shot")
    elif args.authored:
        if args.reference_rays is not None:
            parser.error("--authored selects the reference ray count for each shot")
    else:
        if args.match_time is not None:
            if args.rgb_noise is not None:
                parser.error("--match-time and --rgb-noise each select a candidate budget")
            args.rays = [args.match_time]
        elif args.rays is None:
            args.rays = [131072, 524288, 2097152]
        if args.reference_rays is None:
            args.reference_rays = 16777216
            if args.match_time is not None:
                args.reference_rays = max(args.reference_rays, reference_budget(args.match_time))
        if (
            min(args.rays) < 1
            or max(args.rays) >= args.reference_rays
            or args.reference_rays > 2**32
        ):
            parser.error("Use 0 < rays < reference rays <= 2^32")
        if args.rays != sorted(set(args.rays)):
            parser.error("Use distinct ray budgets in increasing order")
    pilot = any(m in suite.PILOT_METHODS for m in (args.baseline_sampling, args.sampling))
    if args.pilot_seed and not pilot:
        parser.error("--pilot-seed requires a continuation pilot")
    if not 0 <= args.pilot_seed < 2**32:
        parser.error("Use 0 <= pilot seed < 2^32")
    if pilot and args.pilot_rays is not None and args.pilot_rays >= 2**31:
        parser.error("EARS needs a pilot smaller than 2^31 rays")
    if args.pilot_rays is not None and not 0 < args.pilot_rays <= 2**32:
        parser.error("Use 0 < pilot rays <= 2^32")
    if args.rgb_noise is not None and not 0 < args.rgb_noise < math.inf:
        parser.error("Use a positive finite RGB noise target")
    if args.seeds is None:
        args.seeds = 2 if args.screen is not None else 6
    if args.seeds < 2 or args.seeds % 2:
        parser.error("Use an even number of trials, at least two")
    if args.clip and len(args.clip) < 2:
        parser.error("--clip needs at least two frames")
    if args.calibrate_on and (
        not args.clip or (not pilot and args.sampling != "planned" and args.rgb_noise is None)
    ):
        parser.error("--calibrate-on needs --clip with a plan or --rgb-noise")
    if args.vary_seeds and args.group not in ("adjacent", "main") and not args.clip:
        parser.error("--vary-seeds needs --group adjacent, --group main or --clip")
    if (args.group in ("main", "split")) != bool(args.sources):
        parser.error("--group main or split and --sources must be used together")
    if not REFERENCE_START <= args.reference_seed <= 2**31 - 2:
        parser.error("Choose two consecutive reference seeds between 2^30 and 2^31 - 1")
    frames = len(args.clip) if args.clip else 3
    stride = frames if args.vary_seeds else 1
    extra = 3 * (TIMING_TRIALS + 1) if args.match_time is not None else 0
    if args.first_seed < 0 or args.first_seed + (args.seeds + extra) * stride > REFERENCE_START:
        parser.error("Trial seeds must be nonnegative and below the reference range")
    if args.out.exists():
        parser.error(f"Report already exists at {args.out}")
    return args


if __name__ == "__main__":
    args = parse_args()
    try:
        compare(args)
    except (ValueError, OSError, RuntimeError) as error:
        raise SystemExit(str(error)) from error
