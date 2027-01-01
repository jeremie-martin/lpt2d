# Round

Use Round to compare renderer changes on authored shots. The Python tests check
that revisiting a scene reproduces its light and pixels. The paired runner checks
two builds and times full frames. The profiler breaks the cost down by GPU stage.
The quality runner estimates sampling error.

| Group | Inputs | What to look for |
| --- | ---: | --- |
| core | 12 | Common and expensive shots, from Bowl's single mirror to Aureole's eight groups. Film, AgX, ACES 2 and neutral looks. |
| stress | 2 | Spiral has a single 4,800-vertex path. Contact has 960 circles. Keep their timings separate from core. |
| motion | 9 | Frames 0, 37 and 75 of Venetian (lamps change), Counterweight (shapes change) and Open Cup (both change). |

[The manifest](manifest.json) records the source, purpose, frame number and SHA-256
of every shot. The snapshots are self-contained. Motion measures rendering and
state changes, excluding scene generation, interpolation and encoding.

## Regular checks

Run from the repository root with the project's Python environment and a GPU.
The small check runs as part of the ordinary test suite, using the installed
extension. Reinstall after a native change.

```sh
python -m pytest -q tests/test_round.py
```

For a renderer change, compare a known baseline with the candidate. Keep one
build directory for each. Use the same compiler, build flags, Python ABI, GPU
and driver. Build the `_lpt2d` CMake target in both directories. For example,
to preserve the baseline before editing in a single working tree, copy the
Release extension once to a fresh directory, then rebuild the candidate.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target _lpt2d -j
mkdir build/before
cp build/_lpt2d*.so build/before/
# After making the change
cmake --build build --target _lpt2d -j
python tools/bench_round.py build/before build --out build/check.json
```

The runner loads each binary directly in its own process. It checks all shots at
960 × 540 and 500,000 rays by default. Each process keeps one render session.
The runner compares RGB and the light before the look (HDR) byte for byte
on every warm-up, timed frame and motion revisit. Each pass follows manifest order.
The runner revisits the three opening motion frames together at the end.

### Reading a difference

For a speed-only change, expect identical output. An accuracy fix can change
pixels. Explain what should change and why, then check it against a formula,
a reference image or a focused test. For instance, a more accurate glass model
should bring the measured angles closer to Snell’s law. The [optics tests](../../tests/test_optics.py)
and [randomized ray checks](../../tools/stress.py) provide independent references.

Use the same command either way. A difference returns a nonzero status and
leaves the report for inspection. For each changed buffer, `delta` describes
the first differing pair. It records the fraction of pixels with any changed
channel and the mean and maximum absolute channel differences. RGB uses
0–255 values. HDR uses linear light units. These numbers describe the size
of the change. They cannot tell you which image is more accurate.

- If only RGB changes, check the look and display conversion first.
- If HDR changes, check light transport and accumulation even if RGB agrees.
- If a build changes when replaying the same input, investigate reproducibility
  separately. The report lists these failures independently of A/B differences.

## Performance

Use the full core run for a performance claim. Keep the GPU otherwise idle.
Choose a fresh output filename for each run. Record the revisions, toolchain,
GPU and driver alongside the reports.

```sh
python tools/bench_round.py build/before build --group core \
  --width 1920 --rays 10000000 --repeat 6 --out build/core.json
python tools/bench.py --round core --size 1920x1080 --rays 1000000 \
  --repeat 3 --save build/stages.json
```

The paired run overrides only canvas size and ray budget. It warms each shot
once and alternates which build runs first. Each timed pass cycles through
the shots in manifest order so that changes of geometry pay for a fresh ray
index. Consecutive frames with identical packed primitives can reuse it,
as in Venetian. Older reports without an `order` field timed consecutive
copies of each shot. An even repeat count balances
order. The printed time covers the Python render call through RGB readback.
Round also times the subsequent `read_light()` call separately. Input parsing,
conversion to Python bytes and hashing are outside both timers.
Compare per-shot medians and repeat noisy cases. A positive change means more
time. Timing changes never trigger a fidelity failure.

Reports identify the manifest and binaries by digest. Each pair lists baseline
then candidate, regardless of execution order. For each shot, `samples` and
`median_ms` cover the frame call. `read_light_samples` and
`read_light_median_ms` cover HDR readback. Both use milliseconds and exclude
the warm-up. The RGB and HDR hash histories include the initial warm-up and any
revisits. Build-specific reports belong under `build/`.

For a **compiler comparison**, check each compiler against its own baseline
first. A compiler can fuse a multiply and add in the CPU colour fit or
geometry setup. That changes rounding before the GPU sees the scene. To
isolate this effect, build both extensions in fresh directories with
`-DCMAKE_CXX_FLAGS=-ffp-contract=off` using GCC and Clang, then run the
same byte checks again. Keep the CPU, GPU and driver fixed. A match with
these settings gives a useful control for that machine. Release builds on
different toolchains or devices have no cross-platform bitwise guarantee.

Use `--sampling ears` or `--sampling ears-roulette` to regression-test
the same continuation method in two builds. `bench_round.py` fits a
fresh plan on **each** shot, including motion snapshots. Its frame time
includes that setup. The report also gives its cost per pair in
`pilot_samples` (milliseconds) and `pilot_rays`. Use the quality runner
below to evaluate reusing one plan across a clip.

The stage profiler `bench.py` accepts the same methods. Its frame times
exclude setup so you can see where a warm frame spends its time. The
`pilot` column shows the median of three warm fits in milliseconds.
With `--counts`, `children` counts the extra paths actually traced for
the image. A pilot’s `splits` counts eligible sites selected in the pilot
and can differ substantially from the number of children rendered.

The profiler uses the installed extension. It repeats one shot at a time,
so a resident index stays warm. It keeps the fastest frame and
measures the GPU stages in a separate synchronized session. Their sum can
differ from full-frame time. Use `--counts` for segments and deposits,
`--measures` for image analysis, or `--against` with a previous profiler
report. The built-in scenes remain available via `python tools/bench.py`.

## Sampling quality

When a sampler changes which rays are drawn, measure its convergence separately
from the byte checks. The quality runner defaults to **1920 × 1080**.
Use `--width 1280` for 720p or `--width 3840` for 4K. Set `--height` as
well for other shapes. Measure at the final aspect ratio so the pilot,
the trials and the references see the same part of the scene.

For a portrait clip, use the [Iris Ring example](../../examples/python/iris_ring_starter.py).
Fit on frame zero and test three frames later in the rotation. The following
command compares EARS with weighted sampling at a similar frame time.

```sh
for i in 0 119 120 121; do
    python examples/python/iris_ring_starter.py --hq --frame "$i" --save-json "build/iris-$i.json"
done
python tools/bench_quality.py build --width 1080 --height 1920 \
    --clip build/iris-119.json build/iris-120.json build/iris-121.json \
    --calibrate-on build/iris-0.json --baseline-sampling weighted --sampling ears \
    --match-time 2400000 --reference-rays 33554432 --out build/iris.json
```

These commands compare against each scene's own ray budget.

```sh
python tools/bench_quality.py build --sampling planned --group adjacent --authored --seeds 8 --out build/moving.json
python tools/bench_quality.py build --sampling weighted --group core --authored --seeds 8 --out build/stills.json
```

For a quick first pass, `--screen 0.5` tests one question on each scene.
Can the candidate use half the stored rays while the baseline uses all of
them? Any fraction greater than zero and at most one works. Probe time
and rays are extra for a plan. The default screen uses two trial pairs,
two independent standard references at the original budget and one
warm-up per method. That costs eight renders per frame. The smaller
reference and trial count can hide or exaggerate a close difference.
Confirm results on fresh seeds with the full curves.

```sh
python tools/bench_quality.py build --sampling weighted --screen 0.5 --shot bowl lotus --out build/screen.json
python tools/bench_quality.py build --sampling weighted --authored --seeds 8 --first-seed 100 --reference-seed 1073741926 --shot bowl lotus --out build/confirm.json
```

For a similar-time comparison, give `--match-time` the **baseline** ray
count. The runner picks a candidate count separately for each still or
clip. Keep the two renderers on the same otherwise idle GPU.

```sh
python tools/bench_quality.py build --baseline-sampling weighted --sampling ears \
  --match-time 10000000 --reference-rays 134217728 --shot bowl crossing --out build/time.json
```

The runner measures the candidate at the baseline count and at a quarter
of it, then times a new count and corrects once. Each probe uses one
warm-up and four trials. The search stays within a factor of four of the
baseline and below the reference count. A nearly flat timing curve or a
change of batch size can miss the target. **Compare the final measured
times.** The extra timing runs use separate seeds and never contribute to
the reported errors or frame times. Fitting the sampling plan still counts.
Without an explicit reference count, this mode aims for eight times
the baseline rounded up to a power of two, between 2²⁴ and 2³² rays.

With `--screen` or `--match-time`, `trials[0].rays` is the baseline count and
`trials[0].candidate_rays` is the tested count. The timing search records
whole-clip costs in `timing`. Other modes use a common count at each point
on the curve.

`--authored` tries 25%, 50%, 62.5%, 75%, 87.5% and 100% of the stored rays.
Each reference gets at least eight times the original budget, rounded up
to a power of two. Read `reference_rays` and `trials` **inside each result**
in this mode. A clip must use the same budget throughout. Expect a longer
run than a byte check, especially at 4K.

The animation cases use frame 0 to plan, then measure frames 36–38.
The [adjacent manifest](adjacent/manifest.json) supplements the regular
motion shots. Seven cases move lights or geometry. One control isolates
how much work we can reuse when only the brightness changes.

| Clip | What changes |
| --- | --- |
| Scroll Blue | One point light travels while a second stays fixed |
| Venetian | One projector turns while another stays fixed |
| Two Lamps | Both projectors move and turn |
| Lighthouse | Two beams rotate in opposite directions |
| Counterweight | Two circles move under fixed lamps |
| Prism Spectrum | A prism rotates under a fixed beam |
| Open Cup | A projector moves and turns while two objects move |
| Tesserae (control) | Only one lamp's intensity changes |

For a shorter check, start with one build to measure the current noise.
Give the runner a second build to compare two versions on the same inputs and seeds.

```sh
python tools/bench_quality.py build/before --shot bowl lotus --out build/noise.json
python tools/bench_quality.py build/before build --out build/quality.json
python tools/bench_quality.py build/before build --group adjacent --out build/clips.json
python tools/bench_quality.py build --sampling weighted --out build/weighted.json
python tools/bench_quality.py build --baseline-sampling weighted --sampling ears --shot bowl pollen --rays 5000000 7500000 10000000 --reference-rays 134217728 --out build/ears.json
python tools/bench_quality.py build --baseline-sampling weighted --sampling ears-roulette --group adjacent --out build/roulette.json
python tools/bench_quality.py build --sampling planned --group adjacent --out build/planned.json
python tools/bench_quality.py build --sampling weighted --rgb-noise 2 --rays 10000000 --reference-rays 134217728 --out build/forecast.json
python tools/bench_quality.py build --sampling planned --clip f074.json f075.json f076.json --calibrate-on f000.json --out build/turn.json
```

For your own stills, pass `--shot` a list of saved shots. You can mix Round
names and local files. Give each still a distinct filename stem, since that
identifies it in the report. The runner checks each file's digest on every
load. For example, this compares two stills at their own ray budgets.

```sh
python tools/bench_quality.py build --sampling weighted --authored --shot bowl my-shot.json --out build/pair.json
```

To check your own animation, pass a short window of shot JSON files in
playback order to `--clip`. The report records their names and digests.
Use `--calibrate-on` to keep the same planning or budget frame across
windows. Include both fast motion and quiet moments such as a reversal
or a fade. Keep windows short, since the runner holds a shared reference
and per-method error sums for all their frames in memory. It releases
the sums between budgets. Each window starts cold
and pays for its own calibration. Time continuous playback separately.

Clips include a separate `playback` timing. Each repetition starts after
a standalone render clears the preceding animation state. The runner
then uses the stored seed modes and frame indices, so a deterministic
look-only change can cost zero fresh rays. With `--clip`, indices start
at zero. Quality trials use explicit scrambles and retain their own
timings, including any retracing. Budget search and the match fields use
those trial timings. Compare `playback.traced_rays` and `playback.frame_ms`
when estimating the cost of the authored sequence.

With `--sampling weighted`, compare standard and weighted sampling in one
build, or use the second build for weighted sampling when given. For a
byte-for-byte regression check, `bench_round.py --sampling weighted` uses
weighted sampling in **both** builds. Both must support it.

Use `--baseline-sampling weighted` to measure the extra contribution of
[EARS](../../docs/SEED_MODE.md#path-continuation-with-ears) over weighted
sampling. Both references default to standard sampling on the first build.
Use `--reference-build DIR` and `--reference-sampling standard|weighted` to
choose them independently. The report records the reference binary and
its SHA-256, both reference image digests per frame, and the compared builds.
Omit that flag to compare the whole method with standard sampling.
`--sampling ears` allows roulette and splitting. `--sampling ears-roulette`
allows roulette alone. The EARS pilot uses 1,024 primary rays by default,
adjustable with `--pilot-rays`. For motion, use `--clip` with
`--calibrate-on` to check a plan learned on an earlier frame. Change
`--pilot-seed` to check a new fit. Repeating the very same pilot checks
repeatability and gives timings, with no information about new scrambles.

By default, the first build renders **two independent 16,777,216-ray references**
per frame. Each method renders six scrambles at each of three ray counts. Use
`--rays 131072 262144 524288`, `--reference-rays`, `--seeds` and `--first-seed`
to refine the comparison or confirm it on fresh scrambles. The runner reserves
frame numbers starting at 2³⁰ for references. Use `--reference-seed 1073741826`
for a fresh pair, or leave the default to compare against the original pair.
It alternates build order, checks
the last trial against its warm-up, and times the full Python render through RGB
download. The extra HDR readback and analysis are outside the timer. Repeated
shots can keep geometry resident. Use the regular core run for throughput.

With `--sampling planned`, the candidate measures a [lamp allocation](../../docs/SEED_MODE.md#sampling-plans).
For all plans the calibration frame defaults to the first shot. The
runner checks that rebuilding gives the same allocation or EARS pilot
statistics. It records the initial warm-up and uses the median
of three further calibrations for `pilot_ms`. Set `--pilot-rays` to change the
budget of each probe. Each trial starts with a different seed from the preceding
render, so the first frame pays for all of its paths.

The **budget** is the number of primary rays represented by a frame. **Rays/frame**
and **ms** charge each independent still or clip for one full calibration.
Extra continuations contribute to elapsed time. They do not count as new
primary rays. Look at **ms** when judging whether splitting paid for itself.
The JSON retains the raw `traced_rays` and `frame_ms` per frame and trial.
For long sequences, also time the whole export. Three frames can be too
short to recover the calibration cost.

With `--rgb-noise`, the candidate also [estimates a ray count](../../docs/SEED_MODE.md#estimating-a-ray-budget)
on the first shot of each case, capped at the largest requested budget.
Both methods render at this count as well. The candidate pays for its two
extra probes at this budget, even if it coincides with a requested count.
The runner checks that repeated estimates agree and charges the median time
after warm-up. It prints the forecast alongside `noise_rms` measured across
the independent trials. On a clip this measurement pools all frames.
An accurate noise forecast alone does not establish a quality match.

Read each shot separately. Lower errors are better.

- **HDR** is linear light before the look. **RGB** is the actual display output
  in 0–255 units. Each target averages the two reference images in that domain.
  The RGB target includes the look and quantization of each reference.
- **RMSE** pools squared error across channels, pixels, frames and trials before
  taking the square root. **Tile** reports the worst local RMSE across roughly
  16 × 16 pixel tiles and frames, averaging each tile over trials first.
  `coarse_rmse` averages each tile's signed error per channel before squaring.
  This catches noise that moves many nearby pixels together.
- **RGB Δ** compares signed changes between neighbouring
  frames against the same changes in the reference. Each trial locks the scramble
  across a clip. Repeat with `--vary-seeds` to change it every frame. Both runs
  use the same reference clips. The report also includes HDR changes.
- On a clip, inspect `by_frame` as well. A gain in pooled error can mask a
  regression on a single frame or transition. Entry zero in `hdr_change`
  and `rgb_change` measures the transition from the first to the second
  frame. For a single frame or transition the overall errors suffice.

The JSON retains per-trial errors and timings. `matches` finds the largest tested
candidate budget within the baseline median time and the fastest tested budget
matching or improving **all** global and local errors, including changes on clips.
A separate field, `fewest_traced_rays_per_frame_within_error`, gives the
smallest actual ray cost meeting the same checks. The fastest choice can differ.
A missing match is `null`.

For each trial seed, the runner also drops the corresponding pair of renders
and recomputes all errors, including which tile is worst. `fastest_rays_stable`
requires a pooled match on the full sample and on every such subset.
`fastest_rays_checked` also requires a match on **each frame and each transition**
using the full sample. The console reports this stricter choice against the
highest baseline budget. It flags cases where the gain only holds on average
or the candidate takes longer. The JSON retains
the individual `omit_one` results in seed order. This checks sensitivity to a
single trial. The same two references are used throughout. Add budgets near a
crossover and repeat close calls with fresh trials and references before
drawing conclusions. These are observed checks with a fixed reference pair.
For confirmation, freeze the selected budgets and change both `--first-seed`
and `--reference-seed`. Report the confirmation separately from the search.

Check `noise_rms` across trials, `channel_drift` and the reference uncertainty
`reference_noise_rms` (half the RMS difference of the references). Raise the
reference budget when that uncertainty matters. `bias_squared` subtracts estimated
trial-mean and reference noise from the mean residual's squared magnitude. It can
be negative. A persistent shift merits investigation, including the nonlinear
look in RGB. A shared error in both renderers can escape this comparison. Keep
the independent optics and integral tests.

### Isolating the value of a fit

The quality runner supports `batch` and `fixed` on either side. Both start
with the same weighted pilot as EARS and pay for calibration. `batch` uses
the estimated segment density and keeps ordinary weighted roulette. `fixed` uses a uniform
roulette rate of four times incoming power, capped at full continuation.
All methods can update batch size from observed record counts. Use
`ears-roulette` to isolate the additional effect of allowing a split. The
`plans` array follows the order of `builds` and records each calibration.

```sh
python tools/bench_quality.py build --baseline-sampling batch --sampling fixed \
  --rays 10000000 --reference-rays 134217728 --shot bowl crossing --out build/roulette.json
python tools/bench_quality.py build --baseline-sampling fixed --sampling ears \
  --match-time 10000000 --pilot-seed 101 --shot bowl crossing --out build/fit.json
```

The historical continuation panels are frozen in [continuation.csv](continuation.csv).
The ordinary `core` group supplies the 12 public stills. To reproduce the larger
comparisons, use the extracted private inputs directory from the study.
The runner looks up JSON files by SHA-256 and rejects missing inputs.
No scene paths or private scenes are needed in the repository.

- `main` gives one vote each to the 12 core shots, 32 additional stills and
  seven clips. The original 1080p selection excluded 253 previously seen
  and 47 duplicate files from 665 candidates. Of the 365 remaining, the
  panel drew ten multi-beam, six single-beam, eight mixed-source, four point,
  three neon and one lamp-free case. The later duplicate audit found overlap
  even here. Use the fixed set for paired comparisons, with no assumption
  that related designs are independent. Calibrate on frame 0, score 91–93.
- `split` is a separate set of 15 stills selected for branching opportunities.
  Keep the original membership even if a new pilot chooses full continuation
  or roulette. This panel cannot estimate the prevalence of useful splits.

```sh
python tools/bench_quality.py build --group main --sources "$KIT/inputs" \
  --baseline-sampling weighted --sampling ears --rays 10000000 --seeds 8 \
  --reference-rays 134217728 --reference-seed 1610081475 --first-seed 18319911 \
  --out build/main.json
python tools/bench_quality.py build --group split --sources "$KIT/inputs" \
  --baseline-sampling ears-roulette --sampling ears --match-time 10000000 \
  --reference-rays 100663296 --out build/split.json
```

Keep the inputs, resolution, ray counts, reference build and seeds fixed
when comparing methods. A fresh timing search can select different budgets
on each machine. Retain the report with each run.

## Maintaining the collection

The initial selection came from 1,966 successful preview renders of version-18
shots. It covers distinct workloads, including infrequent ones. It does not
estimate their frequency in an arbitrary production.

Keep the set small. For a replacement, describe the missing workload and what
coverage would be lost. Commit the shot, manifest, and any affected coverage
tests together. Preserve authored settings and deterministic seeds. Check the
file digest with `sha256sum`. Run both builds on the same new inputs before
comparing timings. Retain the original reports separately when inputs change.
Record durable findings in the [optimization log](../../OPTIMIZATION_LOG.md).
