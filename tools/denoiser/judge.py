"""What the denoiser gains: how close the engine comes to very many rays with and without it, and the time of a frame.

python tools/denoiser/data.py data/judged shots/*.json --whole --target 64000000 --rays 125000
python tools/denoiser/judge.py judged.json data/judged shots/*.json

Each shot keeps its own look. The error of a picture is measured against two independent references, and
their noise, being independent, drops out. It is the light that is compared, without the fills and
glowing insides of bodies, which have no noise. A denoised picture is then worth as many rays as a plain one of
the same error takes, and has saved the time by which that one takes longer.

What is judged already, of the same shot, reference, engine and sampler, is not judged again. Another engine, with
new weights for instance, or another sampler needs a file of its own; --against compares the two.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import statistics
import sys
import time
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import numpy as np

import _lpt2d
from anim import Look, Shot

sys.path.append(str(Path(__file__).resolve().parents[2] / "tests"))
from _render import shown  # noqa: E402

PLAIN = [125_000, 250_000, 500_000, 1_000_000, 2_000_000, 4_000_000, 8_000_000]
DENOISED = PLAIN[:6]


def smoothed(x: np.ndarray) -> np.ndarray:
    weights = np.exp(-((np.arange(11) - 5.0) ** 2) / 4.5)
    for axis in (0, 1):
        x = sum(w / weights.sum() * np.roll(x, i - 5, axis) for i, w in enumerate(weights))
    return x


def structure(a: np.ndarray, b: np.ndarray) -> float:
    """SSIM of the grey pictures."""
    a, b = a.mean(2), b.mean(2)
    ma, mb = smoothed(a), smoothed(b)
    va, vb = smoothed(a * a) - ma**2, smoothed(b * b) - mb**2
    both = smoothed(a * b) - ma * mb
    c1, c2 = (0.01 * 255) ** 2, (0.03 * 255) ** 2
    parts = (2 * ma * mb + c1) * (2 * both + c2) / ((ma**2 + mb**2 + c1) * (va + vb + c2))
    return float(parts[6:-6, 6:-6].mean())


def seen_of(light: np.ndarray, look: dict) -> np.ndarray:
    """In levels of 255. This and SSIM are what takes the time here, far more than the rendering."""
    return shown(light.astype(np.float64), Look(**look)).astype(np.float32)


def compare(light: np.ndarray, one: np.ndarray, other: np.ndarray, look: dict) -> dict[str, float]:
    seen, middle = seen_of(light, look), (one + other) / 2
    off = np.abs(seen - middle).max(2)
    return {
        "square": max(float(((seen - one) * (seen - other)).mean()), 1e-5),
        "ssim": structure(seen, middle),
        "above_3": float((off > 3).mean()),
        "above_8": float((off > 8).mean()),
    }


def made_from(path: Path, reference: Path) -> list[str]:
    """The shot, and how its reference was made."""
    with np.load(reference) as made:
        of = made["made_from"].tolist()
    if of[0] != hashlib.sha256(path.read_bytes()).hexdigest():
        raise SystemExit(f"{reference} is of another {path.name}: run data.py again")
    return of


def judge(
    path: Path, reference: Path, pool: ProcessPoolExecutor, repeat: int, sampling: str
) -> dict:
    shot = Shot.load(path)
    with np.load(reference) as made:
        shot.canvas.height, shot.canvas.width = made["bodies"].shape
        references = [made[k].astype(np.float32) / 2.0**shot.look.exposure for k in ("t1", "t2")]
    look = {k: getattr(shot.look, k) for k in dir(shot.look) if not k.startswith("_")}
    look = {k: v for k, v in look.items() if not callable(v)}
    found: dict = {"shot": path.stem, "plain": {}, "denoised": {}}
    method = "weighted" if sampling == "ears" else sampling
    session = _lpt2d.RenderSession(shot.canvas.width, shot.canvas.height, sampling=method)
    fit = 0.0  # a still pays for it, and so each time here has it
    if sampling == "ears":
        session.train_ears(shot.to_cpp())  # the programs are made
        began = time.perf_counter()
        session.train_ears(shot.to_cpp())
        fit = 1e3 * (time.perf_counter() - began)
    for kind, budgets in (("plain", PLAIN), ("denoised", DENOISED)):
        shot.trace.denoise = kind == "denoised"
        shot.trace.rays = 10_000
        session.render_shot(shot.to_cpp())  # the programs are made
        for rays in budgets:
            shot.trace.rays = rays
            again = repeat if rays <= 1_000_000 else 1
            times = [session.render_shot(shot.to_cpp()).time_ms for _ in range(again)]
            light = np.array(session.read_light(shot.look.exposure if shot.trace.denoise else None))
            found[kind][rays] = (fit + statistics.median(times), light)
    session.close()
    one, other = pool.map(seen_of, references, [look] * 2)
    for kind in ("plain", "denoised"):  # only now: comparing would slow the frames that are timed
        compared = {
            n: pool.submit(compare, x, one, other, look) for n, (_, x) in found[kind].items()
        }
        found[kind] = {n: {"ms": t, **compared[n].result()} for n, (t, _) in found[kind].items()}
    return found


def worth(shot: dict, square: float) -> float:
    """How many plain rays have this error; outside what was traced, by the slope of the last ones."""
    rays = np.log(PLAIN)
    error = np.minimum.accumulate(np.log([shot["plain"][str(n)]["square"] for n in PLAIN]))
    slope = np.clip((rays[-1] - rays[-3]) / min(error[-1] - error[-3], -1e-3), -1.5, -0.6)
    wanted = math.log(square)
    if wanted < error[-1]:
        return math.exp(rays[-1] + (wanted - error[-1]) * slope)
    if wanted > error[0]:
        return math.exp(rays[0] + (wanted - error[0]) * slope)
    return math.exp(np.interp(-wanted, -error, rays))


def milliseconds(shot: dict, rays: float) -> float:
    """Of a plain frame: a fixed part and one that grows with the rays."""
    a, b = shot["plain"]["1000000"], shot["plain"]["8000000"]
    each = (b["ms"] - a["ms"]) / 7e6
    return a["ms"] + (rays - 1e6) * each


def table(shots: list[dict]) -> str:
    lines = [
        f"{len(shots)} shots",
        "| rays | PSNR plain | denoised | SSIM plain | denoised | off by > 3 levels | denoised "
        "| worth rays: middle | a tenth under | least | ms plain | denoised | ms for the same plain | faster |",
        "|" + "---|" * 14,
    ]
    for n in map(str, DENOISED):
        plain, clean = [s["plain"][n] for s in shots], [s["denoised"][n] for s in shots]

        def mean(of: list[dict], key: str) -> float:
            return statistics.fmean(x[key] for x in of)

        def decibels(of: list[dict]) -> float:
            return statistics.fmean(10 * math.log10(255**2 / x["square"]) for x in of)

        rays = [worth(s, x["square"]) for s, x in zip(shots, clean, strict=True)]
        times = sorted(r / int(n) for r in rays)
        same = [milliseconds(s, r) for s, r in zip(shots, rays, strict=True)]
        faster = statistics.median(t / x["ms"] for t, x in zip(same, clean, strict=True))
        lines.append(
            f"| {int(n) / 1e6:g}M | {decibels(plain):.1f} | {decibels(clean):.1f} "
            f"| {mean(plain, 'ssim'):.3f} | {mean(clean, 'ssim'):.4f} "
            f"| {mean(plain, 'above_3'):.0%} | {mean(clean, 'above_3'):.1%} "
            f"| x{statistics.median(times):.1f} | x{times[len(times) // 10]:.1f} | x{times[0]:.1f} "
            f"| {statistics.median(x['ms'] for x in plain):.0f} "
            f"| {statistics.median(x['ms'] for x in clean):.0f} "
            f"| {statistics.median(same):.0f} | x{faster:.1f} |"
        )
    return "\n".join(lines)


def comparison(shots: list[dict], before: list[dict]) -> str:
    """Denoised against denoised, on the shots both have."""
    old = {shot["shot"]: shot["denoised"] for shot in before}
    both = [shot for shot in shots if shot["shot"] in old]
    lines = [
        f"Against the other, on the {len(both)} shots both have, in dB of the denoised picture:"
    ]
    for n in map(str, DENOISED) if both else ():
        gains = sorted(
            (10 * math.log10(old[s["shot"]][n]["square"] / s["denoised"][n]["square"]), s["shot"])
            for s in both
        )
        better, worse = (sum(sign * g > 0.1 for g, _ in gains) for sign in (1, -1))
        slower = statistics.median(s["denoised"][n]["ms"] / old[s["shot"]][n]["ms"] for s in both)
        lines.append(
            f"{int(n) / 1e6:6g}M rays: {statistics.fmean(g for g, _ in gains):+.2f} "
            f"in x{slower:.2f} the time, "
            f"{better} better, {worse} worse, "
            f"from {gains[0][0]:+.1f} ({gains[0][1]}) to {gains[-1][0]:+.1f} ({gains[-1][1]})"
        )
    return "\n".join(lines)


def main() -> None:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawTextHelpFormatter
    )
    parser.add_argument("to", type=Path)
    parser.add_argument("references", type=Path)
    parser.add_argument(
        "shots", type=Path, nargs="*", help="none: only print the table of what was judged"
    )
    parser.add_argument(
        "--against", type=Path, help="results of another engine or sampler, to compare with"
    )
    parser.add_argument("--sampling", choices=("weighted", "standard", "ears"), default="weighted")
    parser.add_argument("--repeat", type=int, default=3)
    parser.add_argument("--workers", type=int, default=6)
    args = parser.parse_args()
    found = json.loads(args.to.read_text()) if args.to.exists() else []
    done = {shot["shot"]: shot for shot in found}
    engine = hashlib.sha256(Path(_lpt2d.__file__).read_bytes()).hexdigest()
    of_this = {"engine": engine, "sampling": args.sampling}
    if args.shots and any(shot.get(k) != v for shot in done.values() for k, v in of_this.items()):
        parser.error(
            f"{args.to} was made with another engine or sampler: give this one its own file"
        )
    with ProcessPoolExecutor(args.workers) as pool:
        for path in args.shots:
            reference = args.references / f"{path.stem}.npz"
            if not reference.exists():
                print(f"{path.stem}: left out, there is no {reference}", file=sys.stderr)
                continue
            of = made_from(path, reference)
            if path.stem in done and done[path.stem]["made_from"] == of:
                continue
            result = judge(path, reference, pool, args.repeat, args.sampling)
            made = {**of_this, "made_from": of, **result}
            done[path.stem] = json.loads(json.dumps(made))
            args.to.write_text(json.dumps(list(done.values())))
    if not done:
        parser.error("nothing was judged")
    print(table(list(done.values())))
    if args.against:
        print(comparison(list(done.values()), json.loads(args.against.read_text())))


if __name__ == "__main__":
    main()
