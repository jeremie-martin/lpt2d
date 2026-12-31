# Round

Use Round to compare renderer changes on authored shots. The same 23 inputs serve
three purposes. The Python tests check that revisiting a scene reproduces its light
and pixels. The paired runner checks two builds and times full frames. The profiler
breaks the cost down by GPU stage.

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

The profiler uses the installed extension. It repeats one shot at a time,
so a resident index stays warm. It keeps the fastest frame and
measures the GPU stages in a separate synchronized session. Their sum can
differ from full-frame time. Use `--counts` for segments and deposits,
`--measures` for image analysis, or `--against` with a previous profiler
report. The built-in scenes remain available via `python tools/bench.py`.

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
