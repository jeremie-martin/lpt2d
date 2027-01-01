# lpt2d Optimization Log

This is the canonical retained optimization history for the repo. It is history: each entry
describes the code of its day. The blended-quad renderer the early attempts tune, and the
`line_space` / `--line-space` / `--quads` switch of the later ones, are gone; line space is
the only way segments are drawn.

Keep durable wins, durable failures, and still-relevant profiling lessons here.
Do not spin up separate dated markdown reports once the important conclusions
can be summarized in this file.

## Current Guidance

- Use [Round](benchmarks/round/README.md) to time paired builds and identify
  changes in light and pixels. Expect identical output for speed-only changes.
- Judge accuracy against an independent reference. For example, compare
  accumulation with the exact integral of the same traced segments in
  `tests/test_light_transport.py`. When a correction changes the output,
  record what changed and the evidence that it is more faithful.
- Historically, the productive wins have come from reducing real pipeline cost
  rather than from shader micro-tweaks the GPU compiler already handles well.
- Keep experiment-by-experiment detail only when it remains useful for future
  optimization work.

## Sampling at different ray budgets

Use the [quality runner](benchmarks/round/README.md#sampling-quality) when
changing the distribution of paths. Report error in linear light and after
the look. Check peak local errors, signed patch averages and changes between
frames before calling a smaller budget a match.

### Sampling and reconstruction after the renderer review

We compared `677f06a` with `0bc16e8` on the
[main set](benchmarks/round/README.md#isolating-the-value-of-a-fit) of 44 stills
and seven moving clips. GCC Release, RTX 4090, 1920 × 1080, 10M primaries
per frame and eight paired scrambles. The two updated standard references
used 134,217,728 primaries each. Time includes RGB readback and one warm
fit per still or three-frame clip. Each percentage is the geometric mean
of paired case ratios, expressed as a change. Negative values mean less
time or less RMS error. These finite references share the updated drawing
kernel. Use the independent integral checks below to assess that kernel.

| Original → updated, same method | Time | HDR error | RGB error | Faster |
|---|---:|---:|---:|---:|
| Standard | −24.0% | −5.56% | −1.17% | 49/51 |
| Weighted | −13.2% | −0.01% | ≈0% | 50/51 |
| EARS | −3.6% | +0.02% | +0.15% | 46/51 |

All samplers now size submissions from observed record density. A separate
limit bounds traversal and replay together. In an isolated 66-case test,
specializing the refractive index for scenes without dispersion cut
standard time by 6.2%. All three methods preserved the exact HDR and RGB
buffers in that comparison.

The review as a whole changes pixels. All methods share the same drawing
kernel. Against the point-source integral, standard's relative RMS error
in the normalized profile 2–7 pixels from the source fell from 8.7% to
2.5% on a 40 × 40 test across 24 scrambles. In an absorbing packet test,
splitting eight ways moved the right neighbour's share from 1.577% to
0.960%. Choosing subdivision before weighting brought it back to 1.576%.
Postprocessing still applies the same look to the new light.

| Methods on the updated build | Time | HDR error | RGB error | Both errors no higher |
|---|---:|---:|---:|---:|
| Standard → EARS | −19.3% | −25.8% | −19.7% | 51/51 |
| Weighted → EARS | −10.9% | +2.9% | +3.4% | 5/51 |
| Fixed roulette → EARS | −0.9% | −0.8% | −0.6% | 27/51 |

Against standard, EARS passed the local, frame, transition and leave-one-out
checks in 47 cases and saved time in 36 of those. On the seven clips alone,
it took 1.5% longer. HDR and RGB errors in the changes between frames fell
by 38.9% and 27.6%. None of the 51 fits split a path. Fixed roulette at
four times incident power captured most of the benefit.

On the 12 public stills we repeated the comparison with four new scrambles
and two new 67,108,864-ray references. Matching weighted's 10M time with
separate probes gave EARS a median 11.12M rays. All times were within 5%.
HDR and RGB errors fell by 1.9% and 0.8% overall. Eight stills passed both
whole-image checks and one passed all checks. Timing probes cost extra.

The 15 stills selected earlier for splitting are separate. At 10M with six
scrambles and two 100,663,296-ray references, EARS took 18.0% longer than
weighted and reduced HDR and RGB errors by 18.4% and 14.3%. The default
fit split on 14 cases. On `fork-11`, selecting full continuation
raised errors by 21.4% and 14.2% against the original EARS build. Raising
the pilot from 1,024 to 4,096 rays increased split selections from 16 to
32 across 32 seeds and recovered the loss at the default seed. Check a
representative frame before paying for a larger pilot.

### Learning which paths to continue

[Efficiency-aware roulette and splitting](docs/SEED_MODE.md#path-continuation-with-ears)
is optional. It changes the distribution of paths. A separate 1,024-ray
pilot estimates the second moment and cost of a continuation. A split can
only reduce the conditional variance downstream. The first stretch of a
light path may illuminate much of the image by itself.

We tested GCC Release on the RTX 4090 at 1920 × 1080. We used 12 Round stills,
32 additional stills and seven moving scenes. We fitted one plan on frame 0
of each clip and scored frames 91–93. The 5M and 7.5M comparisons used six
paired scrambles per case. The 10M and similar-time comparisons used eight.
Each case used two independent standard references of 134,217,728 rays per frame.
The changes below are geometric means of paired case ratios. Lower is
better. Time includes the pilot once per still or triple and runs through
RGB readback in a warm session. The comparison builds used the tracer at
`75165fa` and the estimator introduced in `6f00081`.

| Baseline at 10M | EARS primary rays | Time | HDR RMS error | RGB RMS error | Both errors no higher |
|---|---:|---:|---:|---:|---:|
| Standard | 5M | −66.3% | +1.1% | +5.8% | 10/51 |
| Standard | 7.5M | −50.7% | −18.2% | −11.0% | 39/51 |
| Standard | 10M | −36.2% | −29.2% | −20.6% | 51/51 |
| Weighted | 10M | −19.2% | +2.9% | +3.2% | 1/51 |
| Weighted | Similar time | −0.2% | −8.2% | −5.4% | 45/51 |

For similar time we used separate timing probes to set a budget per scene
(median 12.5M). All final times were within 5% of the baseline. The probes
themselves cost extra. Requiring no increase in coarse and worst-tile errors,
frame changes, individual frames and the leave-one-out comparisons cut the
45 matches to 34. These are counts on the measured trials with the reference
pair held fixed. They give no confidence level for a new pair or a new scene.
At 7.5M against standard, 23 cases both passed these
checks and saved time. Use the [quality runner](benchmarks/round/README.md#sampling-quality)
before adopting a smaller budget.

None of those 51 plans split a path. Much of the gain comes from shorter
paths and from sizing batches by estimated records per ray. A fixed
roulette rate of four times incident power with similar batching came
within 1.0% of the learned method's RGB error at similar time. The
additional cost of fitting or compiling a fresh shader can outweigh the
savings, particularly for a single preview.

For a separate set of 15 scenes selected for splitting, the pilots found
rare opportunities such as a small surface scattering light into the view.
With six trials and pairs of 100,663,296-ray references, EARS at 10M took
1.9% more time than weighted for 19.2% less HDR error and 15.0% less RGB
error. Against fitted roulette alone at similar time, branching reduced
those errors by 7.7% and 6.0%. The selection makes these results specific
to scenes with useful branches. Check the power and angular distribution
of the children separately from image comparisons, as in `tests/test_ears.py`.

At the same 10M, weighted alone beat standard by 21.0% in time and
23.1% in RGB error. Use it as the first quality control. EARS can buy
time for additional rays. On 16 cases at 3840 × 2160 it took 19.2%
less time than weighted at equal rays, with 2.5% higher RGB error.
At similar time the RGB error fell by 7.7%, with 12 passing all checks.

The whole workflow matters. Across 19 shots at 10M, the geometric mean
time through PNG saving for EARS was 15% lower than weighted with an
open session, but 103% higher when starting a session per image. Across
nine complete Python examples at their original high-quality settings,
EARS finished sooner than standard on four. Jade Drop took 48 s against
75 s. Lighthouse took 107 s against 84 s. Those exports fitted a separate
plan on frame zero. The automatic Python option now shares a session
between fitting and drawing.

### Size storage from the pilot

Keep the worst-case bound on work and use the pilot as a hint for
segment storage. Retry a miss before accepting any light. A split queues
one word per possible parent. The second dispatch dimension identifies
the additional child. This replaced two words per possible child.
On the main 51 at 100k primary rays, the median segment buffer request
fell from 140.8 MB to 32 MB. At 10M it fell from 640 MB to 614.4 MB.
These are allocation requests. Line space, the driver and other resources
also occupy memory. Across 75 cases including the targeted layouts,
600 paired 10M trials reproduced HDR and RGB bytes with a 0.2% change
in time. Separate tests verified segment counts, path records, mixed
family sizes and both retry paths.

### Grouping rays by starting position

The tracer already schedules a block of Sobol points by direction. For a
wide source, keeping nearby origins together too saves cache misses.
Exchange four bits of angular resolution for four bits of position when
that reduces the estimated span of a workgroup on screen. This only
permutes the ray numbers within a dispatch. Point lights on their own
keep the original order.

Against `9b5cf00`, GCC Release, Round core at 1920 × 1080, 10M rays,
eight repeats on the RTX 4090, the geometric mean time fell 2.7% in
standard and 3.4% in weighted mode. The largest gain was 12% on Cochlea
and the largest slowdown was 1.1% on Crossing. On Intel at 1280 × 720
and 262,144 rays over all 23 shots, the means fell 4.1% and 3.8%.
All these comparisons matched byte for byte in RGB and HDR.

### Drawing an absorbing path once at `0ea1fc8`

The [absorption integral](docs/LINE_SPACE.md#absorption) needs the optical
depth even when the transmitted light rounds to zero. Inferring it from
the endpoint colours made dense glass too bright. Keep the optical depth
for both samplers. A single exponential takes 40 bytes. In weighted mode
all four wavelengths can travel together in a 60-byte record even when
they fade differently. Sample the shape of the fall, keeping both endpoints
and all subsequent transport. Path inspection still returns the individual
exponentials. Smaller records also change where batches end and therefore
some rounding noise.

Against `566eb58` on an RTX 4090, GCC Release, 10M rays. Each entry is
the geometric mean of paired time or RMS error ratios, shown as a percent
change. Compare each sampler to its own previous version. Time through
RGB readback in a warm session. The HDR download is separate.

| Size | Cases | Standard time | Weighted time | Weighted HDR error | Weighted RGB error |
|---|---:|---:|---:|---:|---:|
| 1280 × 720 | 19 | −4.7% | −28.6% | <0.1% | −0.5% |
| 1920 × 1080 | 19 | −4.4% | −31.6% | −0.1% | −0.5% |
| 3840 × 2160 | 11 | −3.7% | −34.5% | −0.2% | −0.5% |

The 1080p run used Round core and seven motion sequences, frames 36–38,
with eight trials and a new scramble on each frame. Comparing consecutive
frame differences gave −0.7% RGB error for weighted sampling. The other
sizes used single frames and six trials. The target was the average of
two independent 100,663,296-ray standard images from the previous build.
That measures agreement, including the previous build's errors.

For accuracy, integrate the Beer–Lambert law over each pixel, as in
`tests/test_light_transport.py`. A separate sweep of 144 slabs varied
the spectrum, colour, density and clipping. The largest absolute error
in column power averaged over four 262,144-ray renders fell from 4.77
to below 0.0008 in weighted mode. In a separate audit of standard mode
at 320 × 180 and 16,384 rays, all 340 scenes without absorption matched
exactly. Among 2,511 scenes with absorbing materials, 0.013% of RGB
channel values changed. The largest change was 67 codes in Chalk. In
an 18 × 18 patch inside its dense glass at 1080p, integrating the traced
wavelengths in double precision gave mean linear RGB 0.1882. Standard
sampling went from 0.3171 to 0.1881 across eight fresh trials.

### Noise near a focus

The smallest share of a fan that weighted sampling draws near a focus
is now 1/8. This caps the multiplier from thinning at 8 instead of 256.
On the analytic point light at 40 × 40, 16,384 rays and 24 scrambles,
relative RMS error two to seven pixels from the lamp fell from 6.64%
to 2.52%. This costs extra deposits near a focus, most noticeably on
scenes dominated by point lights. Standard sampling is unchanged.

On five affected cases at 1080p and 4,194,304 rays, ten scrambles gave
−9.8% HDR RMS error, −50.4% worst-tile HDR RMS error, −1.4% RGB RMS
error and +0.8% time. On 80 further stills at 1080p and 2,097,152 rays,
six scrambles, 52 were unchanged. All 28 others had lower worst-tile
HDR error. Among those, the geometric mean change was −34.1% for that
metric and +1.1% for time. RGB error barely changed. Both comparisons
used the RTX 4090 and paired independent standard references, 100,663,296
and 16,777,216 rays per reference respectively.

### Spending fewer cuts on faint pieces

The [weighted packet](docs/LINE_SPACE.md#absorption) now has a separate
Sobol coordinate for the offset of its cuts. It costs four bytes, bringing
the packet to 64 bytes. Varying the count with the absolute brightness of
the fade saves work on dim segments. Reducing the count alone made a
collimated beam noisier. With the new offset, the mean RMS error over the
144 slab tests fell from 0.000095 to 0.000062 on the RTX 4090, and from
0.000094 to 0.000060 on Intel RPL-S. Each test compares the mean of four
262,144-ray renders with the analytic transmission through every column.

Against `c77028e` with GCC Release on the RTX 4090, the 12 stills and
seven moving scenes at 1080p and 10M rays took 5.6% less time. Geometric
mean changes in whole-image HDR and RGB RMS error were both below 0.1%.
The comparison used eight scrambles and two independent 100,663,296-ray
standard references per frame. On the additional 80 stills, at 2,097,152
rays and six scrambles, a four-cut target for unit white saved 11% but
raised one worst-tile HDR error by 31%. With six cuts, the same screening
run saved 8.5% and the largest increase in that metric was 4.2%.

The expected fall along the ray is unchanged. The cuts also determine
where spatial reconstruction starts a new block. In three difficult
patches near a focus, comparing the mean of 16 fresh 2,097,152-ray frames
with a double-precision tent integral of the paths gave 1.0–1.7% higher
local RMS error. Check narrow caustics separately when changing the cuts.

### Predicting a fixed noise target

The [budget estimator](docs/SEED_MODE.md) at `0e15faa` used two 65,536-ray
RGB8 renders. At 960 × 540 and a 10M ceiling, each sampler met a two-code
RMS target on 95 of 96 development shots and all 96 held-out shots. For
these sets we excluded Round and animations, ordered the other local
snapshots by a hash of the source path and skipped duplicate scenes.
We measured channel variance across eight fresh scrambles on each shot.
The targets below are global standard deviations over the displayed image.
Only comparison to high-ray references can establish a quality match.

| Held-out shots | Target | Met | Mean rays incl. probes | Mean ms incl. probes | Same sampler at 10M |
|---|---:|---:|---:|---:|---:|
| Standard | 2 | 96/96 | 2.25M | 25.4 | 101.6 |
| Weighted | 2 | 96/96 | 1.85M | 23.5 | 113.5 |
| Standard | 1 | 79/96 | 7.09M | 73.2 | 102.8 |
| Weighted | 1 | 84/96 | 6.07M | 69.6 | 112.6 |

All misses at one code hit the ray ceiling. Timing covers calibration and
one production render through RGB download in a warm session on the RTX
4090. Allow more for a new session. The median absolute relative forecast
error on the held-out set ranged from 2.2% to 3.8%.

### Measuring and reusing light layers

The initial [sampling plan](docs/SEED_MODE.md#sampling-plans) allocated the
frame's rays once, using frame 0, and let unchanged emitters keep their
light. On all six local Round animation sequences we tested frames 87–90
at 1920 × 1080 against standard sampling at 10M rays. Each case used two
independent 134,217,728-ray references per frame and eight trial seeds,
then twelve fresh seeds and new references. Each seed was held across
the four frames. The same four clips matched all twelve pooled errors at
half the fresh rays or less in both runs. These are the repeat results on
the RTX 4090, charging one calibration per four-frame window.

| Clip | Budget | Fresh rays/frame | Standard → planned ms/frame | Largest relative error change |
|---|---:|---:|---:|---:|
| Open Cup | 4.9M | 4.95M | 184 → 127 | −5.0% |
| Two Lamps, Whole Bowl | 4.9M | 4.93M | 48 → 43 | −5.1% |
| Tesserae | 7.5M | 1.94M | 220 → 73 | −0.4% |
| Scroll Blue | 2.4M | 1.13M | 49 → 28 | −0.4% |
| Counterweight | 10M | 10.07M | 230 → 277 | −6.2% |
| Venetian | 10M | 7.34M | 118 → 102 | +4.2% |

Venetian missed on the worst local change in HDR. Counterweight moves
geometry and lost time. The two close calls warrant a larger budget.
For another run use `tools/bench_quality.py build/before build --sampling
planned --clip f087.json f088.json f089.json f090.json --calibrate-on
f000.json --width 1920 --rays 2400000 4900000 7500000 10000000
--reference-rays 134217728 --reference-seed 1073741924 --first-seed
135000 --seeds 12 --out build/window.json` with paths to local snapshots.

Continuous playback at `86b2455` used two passes in opposite orders over
150 preloaded shots, including calibration, session setup, rendering and
RGB readback. This excludes file I/O and encoding. RGB hashes agreed
between passes and with spot checks rendered individually. On Tesserae,
at a 10M budget, the first frame paid for the paths. All 149 subsequent
frames reused them. The mean fell from 219.35 to 4.23 ms and 68,414 new
rays per frame. The timing includes the first frame.

On Scroll Blue, a moving lamp required 1.39M new rays per frame on average
at a 4.9M budget. Mean time fell from 49.3 to 10.1 ms. With eight independent
trials and two fresh references per frame as above, all 150 frames improved
on all six spatial errors. Of 149 transitions, 144 improved on all six
motion errors. During slow movement some signed tile averages changed
less accurately. At the first transition the RMS error in the RGB tile
means rose from 0.037 to 0.048 codes. Check quiet frames individually.

### Weighted paths and stratified chords

The opt-in [weighted sampler](docs/SEED_MODE.md#sampling-method) spends more
work following paths through partial absorption. The same ray budget can take
longer. On Round core, at 960 × 540 and 2,097,152 rays, the geometric mean
of per-shot RMSE ratios fell by 18.5% in HDR and 16.2% in RGB. Both improved
in all 12 shots. The sum of median frame times rose 8.8%. At three quarters
of the rays total time fell 17.9%, with only three shots matching all six errors.
At half and a quarter only Bowl did. There is no single ray multiplier.

| Case | Standard rays | Weighted rays | Time, ms | HDR RMSE | RGB RMSE |
|---|---:|---:|---:|---:|---:|
| Bowl | 2,097,152 | 524,288 | 5.68 → 2.62 | 0.00428 → 0.00351 | 0.380 → 0.344 |
| Open Cup, frames 36–38 | 2,097,152 | 1,048,576 | 30.59 → 18.23 | 0.00753 → 0.00591 | 1.447 → 1.352 |

Times are per frame through RGB readback, including the sampling work. Open
Cup improved all twelve errors, including those of frame differences. Neither
Venetian nor Counterweight matched at half the rays. These runs used GCC 16,
an RTX 4090, driver 620.73.04, eight scrambles starting at 71000, locked
across each clip, and two independent 33,554,432-ray standard references per
frame. The standard build was `e0d070e`. Reproduce with `tools/bench_quality.py
build --sampling weighted --width 960 --rays 524288 1048576 1572864 2097152
--reference-rays 33554432 --first-seed 71000 --seeds 8 --out build/core.json`
and repeat with `--group adjacent` and a fresh output path.

Other approaches tried on core included learning a distribution over source,
heading and position from an independent pilot and weighting the remaining
rays by the change of density. A first pass using path length, carried power
and estimated cost cut global errors by about 4–6% at 2M rays. The extra
pass, readback and sampling cost about 9%. This was a weak trade after
implicit capture. Changing Sobol dimension order or using more aggressive
roulette also gave little benefit or increased noise.

## Phase 1 at a fixed ray budget

These measurements compare Release builds of `87d2ad3` and `87e9058` directly.
Each row sums per-shot medians in ms after one warm-up per shot,
alternating build order on each pass through [Round](benchmarks/round/README.md).
The timer covers `render_shot` through post-processing and RGB readback.
HDR readback and file export are separate. The machine had an i9-14900K
and an RTX 4090 (driver 620.73.04). Runs used GCC 16 on the RTX unless noted.

| Shots | Size | Rays | Passes | Before | After | Time saved | Faster |
|---|---|---:|---:|---:|---:|---:|---:|
| Round | 960 × 540 | 500k | 6 | 401.0 | 266.8 | 33.5% | 23/23 |
| Round | 1080p | 100k | 8 | 218.4 | 137.9 | 36.9% | 23/23 |
| Core | 1080p | 10M | 6 | 3853.8 | 2857.7 | 25.8% | 12/12 |
| Round | 4K | 100k | 6 | 762.2 | 422.2 | 44.6% | 23/23 |
| Round | 4K | 1M | 4 | 1700.9 | 1191.5 | 29.9% | 23/23 |
| Round | 4K | 10M | 4 | 12769.1 | 9652.7 | 24.4% | 23/23 |
| Round, Clang 23 | 1080p | 1M | 6 | 1006.6 | 678.5 | 32.6% | 23/23 |
| Round, Intel RPL-S | 960 × 540 | 100k | 8 | 2487.6 | 2239.7 | 10.0% | 22/23 |
| Other shots | 960 × 540 | 500k | 4 | 935.9 | 637.7 | 31.9% | 96/96 |
| Held back from tuning | 960 × 540 | 500k | 8 | 840.0 | 593.5 | 29.3% | 96/96 |
| Other dense shots | 960 × 540 | 500k | 4 | 1518.5 | 824.9 | 45.7% | 62/62 |

The three extra sets exclude Round. We sorted distinct local shots
by SHA-256, took the first 96, reserved the next 96 for final timing,
then selected remaining shots with at least 64 shapes or eight ellipses.
An initial four-pass run on the reserved set saved 28.6% with one
slowdown (2.58 → 2.71 ms). The same shot took 2.86 → 2.01 ms when
we repeated the entire set with eight passes.

All 3,484 frame pairs matched in both RGB and HDR, including warm-ups,
revisits and the two four-pass runs repeated with eight passes. Each
comparison used the same compiler, device and driver on both sides.
The same check on 2,851 local shots at 320 × 180 and 16,384 rays
passed separately for GCC and Clang against their starting binaries.

On Intel, Paper took 8.7% longer over four passes and 8.9% longer over
eight (197.3 → 214.8 ms). Separate five-pass profiles put its trace
at 140.7 ms initially, 159.9 ms after the endpoint and colour changes
and 171.1 ms with the packed ray index. Deposit and gather together
fell from 51.4 to 38.0 ms. Profiling synchronizes at each step, so
these times are for diagnosis only.

At 4K and 10M rays the smallest saving was 2.3% on Sodium. The
separate `read_light` call saved 20.6% across those 23 shots. At
960 × 540 and 500k it took 1.2% longer, an extra 0.53 ms over all 23.
The packed counters cost 91 MB more at 4K. Reading RGB can add another
33 MB on the GPU. The CPU now needs at most 8 MiB of scratch for HDR.

For Python animation at 640 × 360 and 4096 rays, we timed
`render_animation_frame` over four alternating passes of two warm-ups
and 18 timed frames. We used one shot per scene, frame 37 for motion.
Every sequence improved and all 3,520 paired frames matched in RGB and
HDR, including the warm-ups. Sums of per-scene medians in ms.

| Change per frame | Scenes | Before | After | Time saved |
|---|---:|---:|---:|---:|
| Rotate ungrouped shapes together by 0.0007 radians and move 0.001 in x | 17 | 38.93 | 28.29 | 27.3% |
| Move the first top-level circle or ellipse 0.001 in x | 11 | 19.36 | 14.79 | 23.6% |
| Multiply top-level lamp intensities by 1.005 | 16 | 24.01 | 16.98 | 29.3% |

Six alternating whole Python exports per build, median ms including
session setup, encoding and publication. Stills used decorrelated seeds.
Movies used libx264 at CRF 18 and 30 fps with the changes described
[below](#let-python-writers-hold-a-read-only-view-of-the-frame).
The decoded PNG pixels, movie input bytes and decoded movie frames
matched. The encoder can account for most of a short clip.

| Export | Size | Rays | Frames | Before | After |
|---|---|---:|---:|---:|---:|
| Paper PNG | 1080p | 100k | 1 | 92.3 | 53.7 |
| Lotus PNG | 1080p | 10M | 1 | 443.6 | 338.7 |
| Bowl PNG | 4K | 1M | 1 | 188.9 | 118.4 |
| Paper, exposure | 720p | 20k | 30 | 246.5 | 297.5 |
| Lotus, decorrelated | 720p | 100k | 24 | 604.8 | 573.4 |
| Paper, lamp power | 1080p | 50k | 20 | 878.1 | 832.2 |

Paper's exposure clip took 20.7% longer in the six-pass run. A
separate 12-pass repeat took 256.8 → 264.8 ms, 3.1% longer. The
median over all 18 timed exports was 251.1 → 268.6 ms. Treat this
as a possible regression in whole-clip time with substantial variation.

On 200 random scenes (`tools/stress.py`, seeds 1–200, 4000 rays),
the independent checks passed for 1,019,131 turns, including 410,837
refractions and 19,107 events at contacts. Mirror tests that forced
repeated overflows matched the original segment counts, deposit counts,
RGB and HDR, including the following frame.

### Where ray count matters

On the 12 core shots at 1080p on the RTX, tracing and depositing
segments together accounted for 52.6% of profiled frame time at
100k rays, 90.6% at 1M and 98.9% at 10M. At 10M, tracing accounted
for 34.4% and deposition for 64.5%. These are sums of per-shot
medians with synchronization for profiling, six passes at 100k and
1M and three at 10M. Fewer rays can address both costs. Changing the
distribution of paths can also change the cost per ray.

Render each of the 23 Round shots at 960 × 540 with the scene fixed
and `seed_mode="decorrelated"`. Use frames 0–7 at 262,144 rays and
8–15 at 1,048,576 rays. Within each set, sum the sample variance of
each pixel and channel over 20 × 20 tiles. Rank tiles on the first
set and measure their share of variance on the second.

The top 130 of 1,296 tiles predicted a median 29.5% of HDR variance
when ranked by HDR variance, and 21.4% of RGB variance when ranked by
RGB variance. Ranking by HDR variance captured just 5.1% of RGB
variance. At four times the ray count, the median ratio of RMS noise
was 0.489 in HDR and 0.499 in RGB.

Using just two renders of 65,536 rays each (frames 0 and 1) to rank
the tiles still captured 28.5% of HDR variance and 20.6% of RGB
variance on the same validation frames. Ranking by HDR variance
captured 4.6% of RGB variance. Measure both before and after the look.
This tests predictability only. Each forward path contributes to many
pixels, and the cost of the initial samples must count in any timing.

## Prepare contacts from the geometry alone

Prepare each circle or ellipse once, without the names and materials.
Search the original arcs and whole rounds separately, checking the same
conservative reach on both axes. Once any rounds following arcs have
become outlines, at least two outlines are needed to join endpoints or
cut shared stretches. Sweep the original endpoints in stable x order.
For a given join, each shape can contribute all copies of just one of
its points. Before solving for the parameter of an endpoint on a curve,
reject points outside the padded control box.

Against `50f63fa`, sum of per-scene median microseconds for
`find_contacts` alone on the i9-14900K. Six alternating runs per
scene, copying each input before the timer.

| Inputs | GCC | Clang |
|---|---:|---:|
| Round, 23 shots | 1866 → 428 | 1969 → 405 |
| 62 other geometry-heavy shots | 6776 → 3155 | 6794 → 3001 |

The single outline in Spiral accounts for about 0.8 ms of the Round
saving. An earlier prototype that skipped just the cases without pairs
saved 1% on the 62 other shots. Both endpoint and round searches matter.

Compare each compiler with itself. For 2,851 authored shots and 36,000
generated scenes per compiler, contact order, orientation and membership
matched exactly, as did the coordinates, surfaces and parameters of all
resulting pieces. The generated inputs included repeated corners, narrow
gaps, overlapping arcs and nearly coincident ellipses across scales.
These timings cover scene preparation only. A change of lamps or look
already skips this work.

## Store one vertex per point on a fill contour

Use native triangle fans for both the shape interiors and the masks used
in measurements. Pass a constant colour for the whole fan. For a circle
or ellipse this takes 514 pairs of floats (4,112 bytes), down from 1,536
positions and colours (30,720 bytes). All contours of one outline still
invert the stencil together before it is read. The order of shapes and
the number and positions of the triangles stay the same.

Against `dcfb434`, rotate the top-level shapes as one group by 0.0007
radians per frame and translate by 0.001 in x. Four alternating passes
of two warm-ups and 20 timed frames on an RTX 4090, 640×360, 4096 rays.
Sums of median `render_animation_frame` times in ms. All RGB and HDR
sequences matched.

| Moving geometry | GCC | Clang |
|---|---:|---:|
| 17 distinct Round scenes | 27.38 → 26.49 | 29.22 → 28.09 |
| Five-scene fill stress test, fill 0.2 | 24.65 → 9.34 | 28.33 → 9.86 |

The CPU samples the unit circle once at run time. In a separate test,
letting GCC constant-fold trigonometry changed ten directions. Computing
the affine placement on the GPU changed 15 of 180 high-resolution region
masks with Clang on NVIDIA. The retained version matched every position
captured for 8,000 round shapes against each compiler's starting build,
and all 240 region masks per compiler and GPU (RTX 4090 and Intel RPL-S).

## Reuse the interiors of an unchanged scene

Animation already compares materials, shapes and every group transform
before reusing the traced geometry. Use that same comparison for validation
and display. Check the lamps and sky on each lighting change. Retain the
fill vertices. Only a change of trace intensity calls for new colours
on emitting bodies. Redraw if the view or targets changed, or if neon
was or is present, since it shares the texture of the glowing bodies.

Paired `render_animation_frame` calls against `74343d1` on the RTX 4090.
Four passes in alternating order, two warm-up frames then 20 timed frames
per scene, summed per-scene medians in ms. Take the 16 distinct Round
scenes with active top-level lamps, using frame 37 for the animated
ones. Each step multiplies their intensities by 1.005. For the trace
intensity run instead multiply that setting by 0.992. RGB and HDR hashes
matched for every sequence, including the warm-ups.

| Change | Size | Rays | GCC | Clang |
|---|---|---:|---:|---:|
| Lamps | 640×360 | 4096 | 18.58 → 16.55 | 17.96 → 16.30 |
| Lamps | 1920×1080 | 100k | 97.16 → 94.54 | 95.47 → 91.50 |
| Trace intensity | 640×360 | 4096 | 19.29 → 17.29 | 18.48 → 16.65 |

As a separate stress test, set every material's fill to 0.2 in Fibres,
Touching Glass, Pollen, Crossing and Contact. On the 640×360 lamp test
the sum went from 23.27 to 6.20 ms with GCC and 26.54 to 6.19 ms with
Clang. Most of that gain comes from two large collections of round
shapes. Their original materials have little or no fill.

## Parallel lossless PNG export

The CLI, editor and Python now use standard zlib. Each worker filters
whole rows, compresses them as raw DEFLATE blocks and calculates an
IDAT checksum. A sync flush between strips and a combined Adler-32 give
the decoder a single zlib stream. Row predictors can read the original
RGB row above a strip. Fixed boundaries keep scheduling out of the
encoded result. The old optional libdeflate build switch and the bundled
stb fallback have been removed.

Paired writes of the same RGB buffers on an i9-14900K, zlib 1.4 versus
libdeflate level 1 at `38b8ba3`. Times include staging and publication.
Sums of per-image medians in ms, six alternating repeats for both Round
sets and eight for the three 4K images (Bowl, Lotus, Pollen).

| Inputs | GCC before | GCC after | Clang before | Clang after | File bytes |
|---|---:|---:|---:|---:|---:|
| Round, 960×540, 4096 rays | 202 | 39 | 199 | 44 | +0.3% |
| Round, 1080p, 3M rays | 485 | 86 | 453 | 102 | −13.8% |
| Three at 4K, 300k rays | 338 | 33 | 320 | 40 | −7.4% |

In a seven-image 1080p sample with 300k rays, limiting the encoder to
one worker cost 2% compared with the old writer. Two workers saved 41%,
four saved 62% and eight saved 76%. For a whole Python `render_still`
including context setup, six paired GCC runs gave 89 → 53 ms for Paper
at 1080p and 100k rays, 353 → 329 ms for Lotus at 1080p and 10M rays,
and 167 → 117 ms for Bowl at 4K and 1M rays.

PNG file bytes change. Run-length coding works well on the small
residuals of rendered images. Synthetic repeating patterns can get
larger, e.g. 417 → 1028 kB on a diagonal grey sine wave. Searching for
longer matches reduced that cost and more than doubled write time on
the 1080p Round set. The decoded RGB bytes matched throughout. An
additional 402 images per compiler including noise, narrow strips and
the maximum row width passed pixel, chunk CRC and zlib stream checks.

## Let Python writers hold a read-only view of the frame

The FFmpeg writer and PNG exporter can take a buffer directly. A view
owns a reference to the frame, so the session can draw the next frame,
resize or close while the writer reads it. `result.pixels` remains a
Python `bytes` copy.

Six alternating whole-movie runs with GCC, RTX 4090, libx264 at CRF 18
and 30 fps. Times are median ms including session setup, encoding and
closing the file. The starting point is `11f76e3`. Input RGB hashes
and FFmpeg's decoded frame checksums matched.

| Clip | Frames | Before | GPU flip | Flip and buffer view |
|---|---:|---:|---:|---:|
| Paper, 720p, 20k rays, exposure | 30 | 275 | 256 | 244 |
| Lotus, 720p, 100k, decorrelated | 24 | 478 | 468 | 468 |
| Paper, 1080p, 50k, lamp power | 20 | 717 | 715 | 712 |

Exposure increased by 0.04 per frame. The lamp run also multiplied the
first light's intensity by 1.005 each frame. The encoder can dominate
total time. In two longer 45-frame lamp runs, 43 and 44 of 44 pipe
writes started before the next render. The single pending writer was
already overlapping much of its work with the renderer.

## Flip the finished RGB8 image before reading it

The display texture keeps its usual orientation for the GUI and measures.
On the first RGB read, allocate a second RGB8 attachment and blit into
it top row first. Submit the copy while the CPU prepares its vector.
This keeps display sampling and dithering unchanged. Inverting the
display shader coordinates was fast but changed some pixels with glow.
Just submitting the draw earlier saved about 7% of 1080p replay time
on the RTX 4090.

Against `11f76e3`, a replay of the look on the same light, including
RGB readback, took 19.3%, 22.9% and 36.6% less time at 960 × 540,
1080p and 4K on the RTX 4090 with GCC. Clang saved 56.5% at 1080p
where its CPU row swap had been slower. These are sums of per-shot
medians on all 23 Round shots, eight alternating passes of three
exposures. Intel RPL-S saved 18.0% and 10.5% on the 12 core shots at
960 × 540 and 1080p (six passes).

Whole frames at 100k rays saved 7.6% at 1080p and 7.0% at 4K on the
RTX 4090 with GCC (eight and six passes). RGB and HDR matched. The
temporary display attachment costs up to 33 MB at 4K on a device
that stores RGB8 in four bytes. Tracing or measuring without an RGB
read needs no extra buffer.

## Add the low digits of three channels together

Most deposits now cost one atomic addition to a dense plane of words.
The rare carries go to separate counters. The [slot layout and
arithmetic](docs/LINE_SPACE.md#adding-three-channels-in-one-word) keep the
same three 32-bit totals, stochastic rounding, band seeds and retry rule.
Flags let the gather skip untouched counters and the clear pass skip
groups that never carried. The two slot buffers and intermediate image
cost 3.9% more space, an extra 23 MB at 1080p and 91 MB at 4K.

Paired against `add5030`, sums of per-shot median frame times in ms.
GCC 16 on an RTX 4090 unless indicated. RGB and HDR matched on every
pair, including warm-ups and revisits.

| Shots | Size | Rays | Passes | Before | After | Change | Faster |
|---|---|---:|---:|---:|---:|---:|---:|
| Round | 960 × 540 | 1M | 6 | 526.0 | 450.6 | −14.3% | 23/23 |
| Round | 1080p | 100k | 10 | 181.4 | 157.9 | −13.0% | 23/23 |
| Core | 1080p | 10M | 6 | 3153.0 | 2825.5 | −10.4% | 12/12 |
| Round | 4K | 100k | 6 | 686.6 | 529.3 | −22.9% | 23/23 |
| Round | 4K | 1M | 4 | 1417.8 | 1217.1 | −14.2% | 23/23 |
| Other dense shots | 960 × 540 | 500k | 4 | 939.5 | 865.6 | −7.9% | 59/62 |
| Round, Clang 23 | 1080p | 500k | 6 | 477.4 | 423.4 | −11.3% | 23/23 |
| Core, Intel RPL-S | 960 × 540 | 15k | 8 | 366.9 | 356.0 | −3.0% | 10/12 |
| Core, Intel RPL-S | 640 × 360 | 100k | 4 | 1104.0 | 1045.8 | −5.3% | 12/12 |

The largest slowdowns were 7.3% among the other dense shots and 1.8%
on the Intel previews. The flags matter especially on Intel. Reading
every upper word there cost over 60% more gather time at 960 × 540
even with the plane size passed as a scalar. A layout with a fourth
full word used a third more slot memory. Fitting everything in 96 bits
needed another check across slots to distinguish genuine overflows
from carries between channels, for little time saved.

A separate GPU test compared six million deposits to CPU 64-bit sums
on both devices. A beam between mirrors at 440, 550 and 600 nm, with
200 turns and up to 2.1M rays, gave identical segment and deposit
counts across retries, RGB and HDR, including the next frame.
The 44 odd-size frames and 2,851 local shots also matched.

## Store two primitive indices per word

The ray index accepts up to 8,192 pieces. Its directory needs 32-bit
offsets, while each candidate fits in 16 bits. With the same slopes
and intercepts, the indices for the 21 indexed Round shots together
took 37.7% fewer bytes at standard resolution and 34.1% fewer at fine
resolution. Writing each half directly avoided the CPU cost of reading
and modifying the other half. Compared with the builder before
`f84aed2`, CPU construction still saved 27–28% with GCC and 21–22%
with Clang in the alternating test below.

Compared with `f84aed2`, all 23 Round shots on the RTX 4090 took 0.7%
less frame time at 960 × 540 and 1M rays with GCC (eight passes), within
normal variation. The 62 additional dense shots saved 4.0% at 500k
rays (six passes). At 1080p and 500k with Clang, all shots saved 4.6%.
The Intel RPL-S core shots at 640 × 360 and 100k took 2.4% longer
(four passes each). All paired images matched.

Decoding both grids on 510 generated inputs per
compiler gave exactly the original lists at the same resolution,
including cases with 8,189–8,192 pieces. The smaller representation can
fit more scenes under the same byte limits before falling back.

Putting that memory into twice as many intercept bins helped tracing
long outlines. It also cost enough additional preparation to lose time
on the dense set, especially on straight segments. Keep the existing
grid sizes.

## Project a row of hulls before updating the ray index

Keep each vertex in its own array and compute the projected intervals
in a loop without scattered writes. Then update the directory counts.
Scan one cell at a time, keeping independent counts for the four kinds.
The indices and their traversal order stay the same.

For each of the 21 indexed Round shots, time the old and new builders
on one CPU core in alternating order, ten sets of 2–30 builds. The sum
of per-shot medians fell 29.8% on the standard grid and 28.4% on the
fine grid with GCC, 21.3% and 20.4% with Clang. Each compiler produced
the original index word for word on these shots and on 500 generated
scenes at both resolutions.

To see the cost in animation, move all top-level shapes together in
a group, rotating by 0.0007 radians and translating by 0.001 in x per
frame. Use 640 × 360, 4,096 rays, all Round scenes once (frame 37 for
motion shots), four alternating passes of 20 frames. Omit the first
two frames of each pass from timing. Summed median Python animation
calls on the RTX 4090 fell from 32.56 to 30.85 ms with GCC and 35.51 to
34.28 ms with Clang. Moving only the first top-level circle or ellipse
in the 11 scenes with one saved 4.0% and 3.6%. At 16,384 rays a separate
set of 62 authored shots with at least 64 shapes or eight ellipses
saved 3.5% with GCC. All RGB and HDR images matched. Frames that reuse
the index already skip the build.

## Bounded HDR readback

Round now times `read_light()` separately, after the frame call. A
full-size floating-point scratch image cost 94.9 MiB at 3840 × 2160.
Reading whole rows up to 8 MiB at a time keeps the same per-row colour
conversion and reduces temporary storage. The returned array still
holds all RGB floats. With GCC Release on the RTX 4090, sums of per-shot
median readback times fell from 246 to 212 ms across all 23 shots at
1080p (50k rays, eight passes), and from 479 to 375 ms on the 12 core
shots at 4K (50k, six passes). At 1080p, Clang on NVIDIA saved 13.5%
on all shots and GCC on Intel RPL-S saved 17.0% on core (four passes).
Ordinary rendering through RGB readback takes the same path as before.

RGB and HDR matched within each paired run. In-place conversion and
some other ways to arrange the buffers let the compiler round the
matrix products differently. Check both compilers and include widths
that leave a remainder in a vectorized loop.

## Band lists and segment order

Counts from 100k rays at 4K on NVIDIA illustrate the spread. After
clipping, Pollen and Paper averaged about two of 41 bands per segment.
Bowl averaged 21. A sparse set of relevant pairs still left most
workgroups with at least one active segment in some scenes. Compacting
indices in each workgroup helped short segments but hurt long paths.
Building separate lists with a second dispatch, including variants
that combined allocations per group, cost more than the range check
already in the shader. Storing transformed geometry for later bands
also added traffic. Keep the range written by band zero. Any future
alternative should include the cost of building its lists and check
both short and long paths.

## Gather in workgroup memory

Paired `572517b` with `6f5ef68`, GCC Release. NVIDIA runs used an RTX
4090, driver 620.73.04. Each time sums median Python frame calls through
RGB readback after a warm-up, alternating build order per pass.

| GPU | Round | Size | Rays | Passes | Before | After | Time saved |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: |
| NVIDIA | All 23 | 1920 × 1080 | 100k | 10 | 211.5 ms | 191.6 ms | 9.4% |
| NVIDIA | All 23 | 3840 × 2160 | 100k | 6 | 582.3 ms | 475.3 ms | 18.4% |
| NVIDIA | All 23 | 3840 × 2160 | 1M | 4 | 1499.5 ms | 1429.5 ms | 4.7% |
| NVIDIA | Core 12 | 1920 × 1080 | 10M | 6 | 3310.3 ms | 3289.7 ms | 0.6% |
| Intel RPL-S | All 23 | 960 × 540 | 10k | 6 | 716.5 ms | 597.2 ms | 16.6% |

Gather cost depends on resolution. At high ray counts much of the frame
is spent elsewhere. At 4K and 1M rays every shot improved and the nine
motion frames together took 5.2% less time. At 1080p and 10M rays the
change was within normal variation.

Each orientation now needs one dispatch. Keep the global slot layout
for cache locality during deposits. Combine the levels in shared memory
for a [32 × 8 tile](docs/LINE_SPACE.md#how-it-works), including a margin
for parents in neighbouring columns. Naming the four levels at their
call sites made the shader faster on both GPUs. This eliminates three
writes and subsequent reads of entire levels per orientation. The slot
buffers still have to hold all the original deposits.

All paired HDR and RGB buffers matched. The comparison also passed at
500k rays with Clang on NVIDIA and GCC on Intel. The 2,851-shot audit
matched, as did image and deposit counts across 44 frames at odd and
small sizes. Diagonal beams across whole and partial tiles agreed with
the independent integral on both GPUs, including at the tile boundaries.

## Outline endpoints and wavelength colours

Paired `87d2ad3` with `572517b` on an RTX 4090, driver 620.73.04,
GCC Release. Times sum per-shot median Python frame calls through RGB
readback, with a warm-up and alternating build order per pass.

| Shots | Size | Rays | Passes | Before | After | Time saved |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Round, all 23 | 960 × 540 | 500k | 6 | 415.7 ms | 324.8 ms | 21.9% |
| Round, core 12 | 1920 × 1080 | 10M | 6 | 3954.9 ms | 3340.2 ms | 15.5% |
| Other 96 | 960 × 540 | 500k | 4 | 954.2 ms | 813.6 ms | 14.7% |
| Other 96 | 960 × 540 | 2M | 6 | 3165.4 ms | 2555.6 ms | 19.3% |

Keep the position, side and direction of each end of an outline piece
together. Test the first end, then the last. When dispersion leaves one
wavelength, select its colour from the four columns explicitly. Changing
just one of these two dynamically indexed lookups gave mixed results.
Changing both let the same shader handle dispersive and ordinary glass
efficiently. A separate program for constant indices proved unnecessary.

At 10M rays the median core shot saved 12.2%. Pollen saved 27.8% and
Paper 24.4%. Touching Glass was unchanged and Bowl took 2.2% longer.
The other shots were the first 96 distinct files by SHA-256 from the
local collection after excluding Round. The selection used no timings.
At 2M rays 86 of those 96 improved, with a median saving of 12.7%.

All HDR and RGB buffers matched. Two passes of all 23 at 500k rays
also matched with Clang on NVIDIA at 960 × 540 and GCC on integrated
Intel graphics at 640 × 360. On Intel the total changed by only 1%.
All 2,851 audit renders matched. The independent optics check passed
on 200 scenes at 4,000 rays each, covering 1,019,131 turns.

## Glass region masks in the tracer

Compared with `0ca4292` on an RTX 4090, driver 620.73.04, GCC Release.
Times sum per-shot median Python frame calls including RGB readback,
with one warm-up and alternating build order per pass.

| Round | Size | Rays | Passes | Before | After | Time saved |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| All 23 | 960 × 540 | 500k | 6 | 578.1 ms | 388.2 ms | 32.8% |
| All 23 | 1920 × 1080 | 100k | 6 | 253.4 ms | 213.8 ms | 15.6% |
| Core 12 | 1920 × 1080 | 10M | 6 | 5829 ms | 3820 ms | 34.5% |
| All 23 | 3840 × 2160 | 1M | 4 | 1978 ms | 1597 ms | 19.3% |
| Selected 5 | 3840 × 2160 | 10M | 4 | 3460 ms | 2652 ms | 23.4% |

The selected five were Bowl, Cloudbank, Lotus, Pollen and Paper.
A separate synchronized profile at 960 × 540 and 600k rays covered
the core shots except Bowl and Cloudbank, plus Spiral, Contact and
Counterweight 37. The sum of median trace times over four measured
passes fell from 400 to 222 ms. Deposition stayed at 107–108 ms.

Every core shot improved at 10M rays. The median shot saved 33.7%,
ranging from 5.4% on Bowl to 48.0% on Paper. The nine motion shots
together took 13.0% less at 1080p and 100k rays and 17.0% less at
4K and 1M rays. Bowl was essentially unchanged at 4K and 1M rays.

A search used to clear and scan a dynamically indexed array sized for
1,024 regions. In 21 of the 23 Round shots, the entire set of enclosing
glass regions fits in a single 32-bit word. Select that shader when the
scene is uploaded. The shader cache distinguishes the two layouts,
including when a session moves back and forth between them.

For Pollen (386 regions), Contact (964) and other scenes above 32,
a summary mask identifies the nonempty words. Clearing the summary
starts the next search with an empty set. A toggle in an unmarked word
starts from zero. Two lowest-set-bit operations locate the innermost
region. Every forward crossing and every layer at a contact still
participates. The generic shader also handles smaller scenes if a
specialization fails to compile.

All paired HDR and RGB buffers matched. Clang on NVIDIA at 960 × 540
and GCC on Intel at 640 × 360 also matched all 23 shots at 500k rays.
The 2,851-shot audit matched. The independent optics stress check
passed on seeds 1–200 at 4,000 rays each, checking 1,019,131 turns.
The nested-glass test covers 32, 33, 65, 993 and 1,024 regions.

A separate experiment converting the HDR readback in place removed a
temporary image, but changed floating-point rounding in the returned HDR
data even when RGB matched. The arrangement of fused multiply-add
instructions differed in the generated CPU code. Keep the existing conversion.

## Shorter intersection lists and compact single-row deposits

Paired against `9bb3b0c` on an RTX 4090, driver 620.73.04, GCC Release.
Times sum the per-shot median Python frame calls including RGB readback,
with one warm-up and alternating build order per pass.

| Round | Size | Rays | Passes | Before | After | Time saved |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| All 23 | 960 × 540 | 500k | 6 | 663.1 ms | 592.7 ms | 10.6% |
| All 23 | 1920 × 1080 | 100k | 6 | 261.7 ms | 257.2 ms | 1.8% |
| Core 12 | 1920 × 1080 | 10M | 6 | 6166 ms | 5702 ms | 7.5% |
| All 23 | 3840 × 2160 | 1M | 4 | 2155 ms | 2002 ms | 7.1% |

At 10M rays the median shot saved 4.5%. Lotus saved 13.1%, Aureole
12.1%, and Bowl took 2.0% longer. At 4K the median shot saved 4.2%.
Spiral saved 15.7% and Contact 13.6%. Sodium took 2.7% longer.
The nine 4K motion frames went from 583 to 552 ms in total.
At 100k rays the median shot was essentially unchanged. Double-digit
slowdowns on Cloudbank, Aureole and Counterweight 0 did not repeat
in a 20-pass check of those shots with Bowl, Pollen and Sodium.

RGB and HDR matched in every paired render. Clang on NVIDIA at 960 × 540
and GCC on Intel at 640 × 360 also matched all 23 shots at 500k rays.
The 2851-shot audit matched both normally and with the finer grid requested
even at 16,384 rays. Separate checks at sizes from 1 × 1 to 1613 × 957
matched segment and deposit counts as well as both images across 44 frames.

### Choosing and building the line index

At 2M rays and 960 × 540, doubling both grid dimensions saved 9.2% on
Round core. Quadrupling both saved 8.9% in a separate pair and cost more
memory and preparation. At 500k rays doubling saved 7.7% across all 23
shots in an exploratory run. Use the doubled dimensions from 500k rays
in render sessions and retain the standard grid for smaller budgets and
editor previews. This is a workload heuristic. The finer grid may use up to
24 MiB, with the original 8 MiB grid as a fallback.

Count only the changes at the ends of each primitive's projected interval.
Scanning the four running counts gives the same list lengths. A standalone
comparison matched every word across 500 generated scenes at both grid
sizes. Across five sets of 20 CPU builds, median fine-grid construction time
fell from 9.75 to 7.43 ms for Spiral, 3.51 to 2.18 ms for Contact and
0.66 to 0.40 ms for Aureole. A finer grid still costs more to prepare
than the standard one, particularly for changing geometry.

### Single rows

The previous gather fusion made the −1 offset unnecessary in the level-1
deposit buffer. It only receives light from level 2, which the pixel pass
already reads. Index the two remaining slots by the rounded sum of the
end columns. Keep the contribution from every parent, in order.

The initial line-space allocation reported by the profiler fell from 634
to 584 MB at 1080p and from 2527 to 2326 MB at 4K. These numbers include
the intermediate image and exclude batch-dependent range storage, the
trace buffers and the geometry index.

## Segment ranges, final gather and changing geometry

Compared with `7aac0f3`, GCC Release on an RTX 4090, driver 620.73.04.
Round times are sums of per-shot median Python frame calls, including RGB
readback. One warm-up, then alternating build order on each timed pass.

| Round | Size | Rays | Passes | Before | After | Time saved |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| All 23 | 960 × 540 | 500k | 4 | 664.4 ms | 644.7 ms | 3.0% |
| All 23 | 1920 × 1080 | 100k | 6 | 282.5 ms | 260.0 ms | 8.0% |
| Core 12 | 1920 × 1080 | 10M | 6 | 6582 ms | 6388 ms | 2.95% |
| All 23 | 3840 × 2160 | 1M | 4 | 2369 ms | 2130 ms | 10.1% |
| Selected 5 | 3840 × 2160 | 10M | 4 | 4476 ms | 3655 ms | 18.3% |

The 4K high-ray subset covers Bowl, Cloudbank, Lotus, Pollen and Paper.
Pollen saved 25.5% and Cloudbank took 0.3% longer. The selection includes
several of the larger gains at 1M rays, so use the all-shot run to judge
the broader workload.

All paired HDR and RGB buffers matched, including warm-ups and motion
revisits. Separate checks also matched all 23 shots with Clang at 1080p
and 200k rays and on Intel at 640 × 360 and 40k rays. The 2851-shot
small-image audit was unchanged.

At 960 × 540 the median shot took 1.1% longer, with gains concentrated
in the stress scenes. Short timings vary. At 1080p and 100k rays Fibres
and Crossing took 17.5% and 6.6% longer, respectively. Neither slowdown
repeated in an 18-pass check of those shots with Bowl, Cloudbank and Pollen.

### Deposition and gather

Keep the band boundaries and seeds. With at least eight bands, remember the
range of bands each clipped segment reaches while handling the first band.
Later bands still dispatch over the batch but can reject misses with a
four-byte read. This costs up to 53.4 MB of extra GPU memory. Eight is a
crossover heuristic between the small and full HD workloads on this GPU.
The final gather runs in the pixel pass, computing neighbouring contributions
again to avoid a full write and read of level 1. Slot storage is unchanged.

A separate synchronized profile at 4K and 400k rays summed the medians
of three passes on Bowl, Cloudbank, Lotus, Pollen, Paper, Spiral, Venetian
37 and Counterweight 37. Deposition went from 185 to 134 ms and gather
from 94 to 84 ms. These are stage timings, separate from the table.

At 4K the median per-shot reduction was 6.6%. Pollen saved 27.7% and
Paper 19.2%. Cloudbank took 4.7% longer. Global lists with atomic appends
cost more than scanning ranges. Compacting 256 segments at a time in shared
memory beat ranges on a subset of short-segment workloads, but regressed
Cloudbank and Venetian substantially. Keep those as controls for future
compaction experiments. Tiling the pixel pass with a shared halo and
specializing the level division did not give a clear additional win.

Splitting off the unfocused full-row loop cost 2.5% across Round at
1080p and 400k rays. Copying the overflow word to the dispatch buffer
and waiting on an explicit fence after submission more than doubled
total time in the same workload. A separate stream-read buffer mapped
without an explicit fence took 4% longer on the five-shot 1080p preview
recheck. Keep the existing overflow readback and retry path.

### Changing geometry

A matching arc or round must pass the first of five sample tests. Sort
those points by x and search a conservative interval around each ellipse.
Keep the original contact predicate, group order and conversion rules.
The search can still be quadratic for heavily overlapping intervals.

To isolate preparation, move the first top-level circle or ellipse by
+0.001 in x before each of 24 animation frames at 640 × 360 and 4096 rays.
Use the frame index as the frame number. Exclude the first two timings
and take the median, then repeat with the builds in reverse order.
Contact fell from 20.5–20.8 to 6.7 ms and Pollen from 3.6–3.7 to
1.6–1.7 ms. Aureole was slightly slower at 2.9–3.0 vs 2.7–2.8 ms.
All three sequences matched in light and pixels.

## Light deposition, animation updates and video delivery

Compared with `84d0250`, GCC Release on an RTX 4090.

### Light deposition

Select the slot buffer once per deposit. Issue the three independent
atomic adds for nonzero channels before checking their return values for
overflow together. The CPU only tests whether any slot wrapped. Use the
lowest set bit of the row and the highest set bit of the remaining length
to get the largest aligned block that fits. This keeps block boundaries,
random draws and fixed-point rounding unchanged.

In exploratory 1080p profiles at 1M rays, summed deposition times across
Round core went from about 307 to 236 ms. Changing just block selection
gave 296 ms. Selecting the buffer inside the channel loop gave 299 ms
even with a shared overflow check. Always issuing adds for zero channels
cost time too. These are synchronized stage timings, separate from the
full-frame run.

At 1920 × 1080 and 10M rays, the sum of the 12 Round core frame
medians went from 7.228 to 6.556 seconds (9.3% less). The median
per-shot reduction was 10.3%. Each build rendered one warm-up and six
timed passes in manifest order, alternating which ran first. All RGB and
HDR buffers matched.

### Scene preparation

A session keeps an owned snapshot for animation, including decorrelated
frames. Camera moves can reuse uploaded geometry and redraw existing
interior meshes. Changing lamps rebuilds their spectra and shares, including
the contributions of emitting surfaces. It skips preparing outlines and
finding contacts again. The descriptors of emitting pieces retain material
IDs so they remain valid when the previous shot is released.

To isolate scene preparation, use decorrelated 640 × 360 previews with
4,096 rays and one session. Separately change the seed alone, move the
camera horizontally and vary the first lamp's intensity. Each cell below
is the mean of two runs' median Python render times in ms. Each run used
two warm-ups and 22 timed frames. Run order was baseline, candidate,
candidate, baseline. Final RGB bytes agreed in every case.

| Shot | Seed only | Moving camera | Changing lamp |
| --- | ---: | ---: | ---: |
| Contact | 18.80 → 4.31 | 19.01 → 4.34 | 18.88 → 4.46 |
| Spiral | 4.51 → 2.81 | 4.30 → 2.60 | 4.34 → 2.66 |
| Aureole | 2.45 → 1.85 | 2.49 → 1.90 | 2.42 → 2.19 |
| Lotus | 1.89 → 1.43 | 1.87 → 1.44 | 1.92 → 1.75 |
| Venetian 0 | 0.91 → 0.78 | 0.89 → 0.77 | 0.90 → 0.83 |

Contact has 960 circles. The cost of finding their contacts dominates at
this budget. A changing shape still triggers full preparation.

### Movie delivery

Median wall time in ms for three runs of `anim.render` per configuration,
including H.264 encoding. Each camera move lasted 60 frames at 1280 × 720
and 100k rays per frame. The middle column of timings pairs the new
renderer with the previous Python writer. MP4 bytes matched in all nine
runs of each shot.

| Shot | Before | Native changes | With overlapped writes | Overall change |
| --- | ---: | ---: | ---: | ---: |
| Bowl | 418 | 410 | 382 | -8.7% |
| Spiral | 1446 | 1297 | 1255 | -13.2% |
| Aureole | 1180 | 1081 | 1038 | -12.0% |

The video writer accepts one pending RGB frame. The next frame may render
while FFmpeg takes the previous one. Callback and GPU work stay on the
calling thread. A failed write, including the last one, prevents publication.

Round matched in RGB and HDR on all 23 shots at 960 × 540 and 500k
rays with GCC and Clang, and on Intel UHD 770 at 640 × 360 and 40k rays.
The wider GCC comparison matched on 2,851 local shots at 320 × 180 and
16,384 rays. Another 216 frames went through the animation API, varying
seed mode, camera, lamps, sky, canvas and intensity on the Round inputs
and playing the motion snapshots. All matched in RGB and HDR.

## Reusing geometry across frames and skipping empty layers

Compared with `972bfef` on an RTX 4090, GCC Release. A moving lamp, a
camera move or a decorrelated seed still calls for new rays. The tracer can
keep the uploaded line index and primitive buffers if the four packed
arrays are identical. The CPU retains those records, at most 256 KiB of
primitive data for 8,192 pieces. The index itself stays on the GPU. Scene
validation, packing, contacts and light setup still run on every upload.
The one-frame cache for deterministic look changes works independently.

An empty fill used to clear and resolve a four-sample surface on every
frame. Allocate interior targets on first use and keep them until a resize
or format change. The display shader skips missing layers. Neon sets its
own viewport, which the fill pass had set for it. Reading pixels into CPU
memory already waits for the image, so both readbacks omit the extra
`glFinish`. The waits that bound GPU submissions remain in place.

### Python delivery

Three runs per build of `anim.render`, with 60 frames at 960 × 540 and
50k rays each, including session setup and H.264 encoding. The camera
moves from (0, 0) to (0.1, 0) as its width goes from 3.55 to 2.95 over
the timeline. The scene stays fixed. Median wall times in milliseconds
were 1,267 to 982 for Spiral and 808 to 765 for Aureole. Each movie
matched byte for byte across all six runs.

The existing libdeflate path now computes PNG checksums too. For cached
1080p RGB frames, the median of three runs of nine warm writes each fell
from 23.7 to 21.0 ms for Three Spheres, 24.4 to 20.7 for Crown and 26.7 to
23.7 for Two Blocks Ring. PNG bytes matched, and decoding recovered the
input. The stb-only path is unchanged.

For one-off stills, 20 timed pairs after two warm-ups alternated which
build ran first. Median wall time for `anim.render_still` including a new
session and saving a 1080p PNG, at 100k rays, went from 55.7 to 53.7 ms
on Bowl, 95.3 to 94.4 on Spiral and 113.7 to 109.2 on Aureole. Each PNG
matched exactly. Setup and output vary enough that small changes are
inconclusive. An earlier three-run trial had Spiral 5% slower.

### Measuring changing scenes

Round now warms all shaders by walking the manifest, then times complete
passes in the same order. This includes rebuilding when shapes move. The
profiler still repeats each shot for the cost with geometry resident.

At 1080p and 10M rays, six timed pairs per core shot gave 7.129 to 7.093 s
for the sum of medians. Changes ranged from −3.1% on Paper to +2.8% on
Sodium. At 960 × 540 and 500k rays the sums changed by less than 1% in
each of core, stress and motion. Treat throughput on changing geometry as
unchanged. The clearest gain was moving the camera over a large fixed path.

RGB and HDR matched on all 23 shots with GCC and Clang at 500k rays,
the full GCC core run and 23 Intel UHD 770 comparisons at 640 × 360 and
40k rays. All 2,851 local shots also matched at 320 × 180 and 16,384 rays.
Keep the neon-only tests alongside these checks. They caught a missing
viewport setup that the collection missed.

## Indexing the lines a ray can travel along

Compared with `c0b7da8` on an RTX 4090, driver 620.73.04, GCC 16.2.1 Release.
Round core at 1920 × 1080 and 10M rays. Each shot had one warm-up and six
timed frames per build, alternating order. Median wall time for the Python
render call includes building and uploading the index and reading back RGB.

| Shot | Before (ms) | Indexed build (ms) | Change |
| --- | ---: | ---: | ---: |
| bowl | 121.5 | 125.9 | +3.6% |
| cloudbank | 265.3 | 186.7 | -29.6% |
| lotus | 1490.7 | 717.4 | -51.9% |
| fibres | 1214.1 | 421.2 | -65.3% |
| pillars | 603.4 | 464.6 | -23.0% |
| touching-glass | 274.5 | 273.6 | -0.3% |
| pollen | 1281.2 | 814.1 | -36.5% |
| sodium | 893.2 | 660.0 | -26.1% |
| cochlea | 411.7 | 305.4 | -25.8% |
| paper | 1687.7 | 1099.0 | -34.9% |
| crossing | 527.5 | 418.6 | -20.7% |
| aureole | 2435.7 | 1286.8 | -47.2% |

The median per-shot reduction was 27.9%. The sum of the medians went from
11.21 to 6.77 seconds. Bowl and Touching Glass both stayed on the direct
path. Repeating those controls with 16 more pairs and reversed starting
order gave 119.3 to 116.7 ms and 277.0 to 276.9 ms respectively. The
small slowdown on Bowl did not repeat.

At 1M rays and four measured pairs, the stress shots at 1080p went from
451 to 206 ms (Spiral) and 696 to 277 ms (Contact). On the nine 720p motion
snapshots the reductions ranged from 30% to 62%. These are full renders
of changing scenes, excluding scene generation and video encoding.

At 100k rays and 960 × 540, all ten indexed core shots also improved
over eight pairs, by 7% to 56%. A separate 1M-ray 1080p profile now puts
more time in deposition than tracing on six of the twelve core shots,
including Pollen (43 vs 37 ms). Tracing still dominates Paper and Aureole.

### Choosing the index

The tracer must retain all forward crossings and the original order of ties.
The [line index](docs/OUTLINES.md#finding-candidate-pieces) selects a list of
pieces once per bounce. It reuses the existing intersection code and the
buffer binding previously used by outline runs.

- Reducing the outline threshold and run length to four pieces helped
  Fibres and Lotus but cost time on Paper and Spiral. A stackless binary
  hierarchy of axis-aligned boxes with median splits and 4, 8 or 16 pieces
  per leaf helped the long curves in Swell. Traversal was often slower on
  smaller shots. One eight-piece trial changed Sodium after reordering.
- Tested grids of lines, with a bit per candidate or compact ordered lists.
  At 200k rays in exploratory GPU timings the 32 × 64 grid per orientation
  took about 127 ms tracing Spiral with bit masks and 66 ms with lists.
  Lists avoid stepping over words with few or no candidates. Projecting
  control triangles directly also avoids the empty corners of bounding boxes.
- Finer grids help long curves but cost CPU time and upload bandwidth.
  Use 32 slopes and 128 intercepts per orientation, doubling each dimension
  from 512 primitives. Building the table alone averaged about 0.3 ms
  for Aureole (515 KiB) and 4.4 ms for Spiral (5.0 MiB) across 20 builds.
  Tiny ray budgets may not repay that cost. The 8 MiB cap is on the uploaded
  table. Temporary CPU storage is separate.

All paired runs above matched byte for byte in light and RGB. So did all
23 Round inputs and 28 built-in scenes and saved shots at 960 × 540 and
500k rays, comparing each compiler with itself (GCC 16 and Clang 23).
The Intel UHD 770 also matched on all 23 at 640 × 360 and 40k rays.
The Intel check overlapped part of the NVIDIA timing run. A wider GCC
screen at 320 × 180 and 16,384 rays matched on 2,851 local shot files,
including animation frames. These are regression checks, alongside the
independent optics tests.

## Round baseline and the cost of short outlines

Use [Round](benchmarks/round/README.md) for paired checks and timings. The small
test replays all shots in a different order. The paired comparison includes
both RGB and HDR hashes on every render, including warm-ups and motion revisits.
At 960 × 540 and 500k rays, all 23 inputs matched between `54a14ca` and
`845a0b3`, separately with GCC 16.2.1 and Clang 23.1.5. Comparing those two
compilers with each other changed both buffers on all 23 shots, including on
the earlier revision. Keep the toolchain fixed.

The one-mask tracer on an RTX 4090 (driver 620.73.04), GCC 16.2.1 Release,
1920 × 1080 at 10M rays. Each shot had one warm-up and six timed renders
in alternating order per build. Times are medians for the Python render
call including pixel readback. All 12 shots matched exactly in both buffers,
with a median per-shot reduction of 34.6%.

| Core shot | 54a14ca (ms) | 845a0b3 (ms) | Time saved |
| --- | ---: | ---: | ---: |
| bowl | 132.5 | 123.7 | 6.6% |
| cloudbank | 381.2 | 272.1 | 28.6% |
| lotus | 2599.3 | 1591.0 | 38.8% |
| fibres | 2248.3 | 1290.3 | 42.6% |
| pillars | 978.5 | 633.9 | 35.2% |
| touching-glass | 328.7 | 288.3 | 12.3% |
| pollen | 2162.3 | 1370.9 | 36.6% |
| sodium | 1475.1 | 1002.6 | 32.0% |
| cochlea | 700.2 | 461.9 | 34.0% |
| paper | 3014.4 | 1843.4 | 38.8% |
| crossing | 844.6 | 605.8 | 28.3% |
| aureole | 4290.5 | 2586.6 | 39.7% |

A separate profile of `845a0b3` on the same GPU at 1080p and 1M rays
(`tools/bench.py --round core --size 1920x1080 --rays 1000000 --repeat 3`)
put tracing ahead of depositing light on ten of the twelve shots. The fastest
synchronized stage measurements below are rounded to milliseconds. The last
two columns count straight segments and conics in the packed `GPUScene`,
and how many of those pieces lack a tight spatial bound for skipping their run.

| Shot | Trace (ms) | Deposit (ms) | Pieces | Without culling |
| --- | ---: | ---: | ---: | ---: |
| Aureole | 208 | 47 | 270 | 270 |
| Paper | 142 | 33 | 308 | 308 |
| Lotus | 130 | 30 | 205 | 205 |
| Fibres | 121 | 13 | 124 | 124 |
| Cloudbank | 15 | 10 | 233 | 13 |

In `gpu_scene.cpp`, `cut_runs` gives spatial bounds to outlines with at
least 32 pieces of a kind. Many small outlines can leave hundreds of pieces
to check at every bounce. A useful next experiment is conservative culling
for these short outlines. Keep traversal order and all crossings needed to
identify the current medium. Other scene differences also affect the timings,
so these measurements alone do not establish how much time culling could save.
Bowl and Touching Glass remain useful controls for changes to deposition.

## One region mask per ray

Each search rebuilds the set of glass regions containing the ray from
the parity of crossings ahead. Build that set directly in the mask used
to look up the current medium. Once the incoming medium is known, the
last use of the mask at this hit is to find the medium across the surface.
Toggle the boundary's layers in place, including every layer of a contact.
The next search starts from scratch even on reflection. For circles and
ellipses with both roots ahead, the two toggles cancel. Both roots still
participate in finding the nearest hit.

Compared with `54a14ca` on an RTX 4090, GCC 16 Release. Median wall time for
a full Python `render_shot` including readback at 1920 × 1080 and 10M rays,
with one warm-up and seven measured frames per build in persistent
sessions, alternating which build went first.

| Scene | Before (ms) | After (ms) | Time saved |
| --- | ---: | ---: | ---: |
| Crown | 905.16 | 646.38 | 28.6% |
| Two Blocks Ring | 888.59 | 592.96 | 33.3% |
| Three Spheres | 343.06 | 319.78 | 6.8% |
| Crystal Field | 311.60 | 255.30 | 18.1% |
| Prism | 99.76 | 86.33 | 13.5% |
| Lens | 547.32 | 466.13 | 14.8% |
| Mirror Box | 390.05 | 353.85 | 9.3% |

Every pair above matched byte for byte in both raw light and RGB. So did
all 28 committed scenes at 960 × 540 and 500k rays, checking GCC and Clang
against their respective baselines. At 2M rays on Three Spheres, depositing
light took about 54 ms against 8 ms tracing. A trial using findMSB to fit
blocks and bypassing level selection far from the focus showed no consistent
improvement and was discarded.

On Intel UHD 770 with Mesa at 1280 × 720 and 250k rays, all seven scenes
also matched their baselines in both buffers. Five-frame medians ranged
from 6.4% less time on Two Blocks Ring to 2.8% more on Mirror Box. Other
tests were running on the CPU and NVIDIA GPU during this check. Treat it
as a portability check, with no clear overall speedup on Intel.

The independent optics stress check passed on 200 scenes (seeds 1–200,
4,000 rays each), with the same 1,019,131 turns checked as before. A new
test follows absorption through nested glass across a 32-bit word boundary.
Both builds passed the native suites and 479 focused Python tests.

## Clearing line space and measuring sparse regions

Compared with `2732d6d` on an RTX 4090, GCC 16.2.1 Release. Each clear
invocation used to write 64 consecutive words, so adjacent threads wrote
256 bytes apart. Letting adjacent threads write adjacent words needs no
extra storage and keeps the calculation of light unchanged.

| Prism, 100k rays | Before | After |
| --- | ---: | ---: |
| 960 × 540 | 2.63 ms | 1.68 ms |
| 1920 × 1080 | 8.91 ms | 5.37 ms |
| 3840 × 2160 | 32.01 ms | 18.60 ms |

These are full `render_shot` times in a persistent session, including readback,
with profiling off. Three warm-ups and 15 timed frames per run, averaging the
medians in order A, B, B, A. The saving is largely fixed per frame. In a
separate alternating run at 1080p and 10M rays, the seven-frame medians for
Crown and Two Blocks Ring were within 2% of their baselines. Both RGB and
the light before the look matched byte for byte on all 28 committed scenes
at 960 × 540 and 500k rays, comparing each compiler with itself (GCC and Clang).

Both 120-frame 720p animation exports at 1M rays matched their baseline
MP4 files byte for byte. Across three runs the median for a moving camera
fell from 2.755 to 2.639 s. Changing only the grade reuses the traced light
and took 0.604 s versus 0.577 s previously. The ranges overlap for the
grade test, so the small timing difference is inconclusive.

For detail inside a small region, a change to the precision of the initial
Lab texture alone was unreliable. On Crown at 1080p, asking for edges and
detail together took about 1.10 ms with RGBA16 and 1.29 ms with RGBA32F.
The extra texture cost was 8 bytes per pixel. Neither format affected the
look or the HDR buffer.

Across 48 one-pixel selections on flat colours, noise and rendered scenes,
the largest spurious colour detail was 0.000346 with RGBA16 and 0.000258
with RGBA32F. The largest spurious lightness detail actually rose from
0.0205 to 0.0312 L*. Keeping RGBA16 and excluding mask values below the
precision of the filter reduced these errors to under 0.0000005 and 0.00005 L*.
This addresses a numerical instability in the normalization. With several
different colours in a sparse region, the finite filters still approximate
the full Gaussian in the NumPy reference.

The accumulation check compares the exact lengths and attenuation of the
tracer's own segments with `read_light()`. At 240 × 135 and 40k rays on
Prism, Twin Prisms, Lens, Three Spheres and Crystal Field, total light in
the interior (excluding eight pixels at each edge) agreed within 0.004%.
Over the full image the difference reached 0.226%, including the footprint
of lines at the borders. PSNR with the fixed curve in `test_light_transport.py`
was 33.65–44.25 dB, within 0.05 dB of the same comparison on `9a023f6`.
This checks drawing the rays. The independent optics and stress tests check
where those rays went. The double-precision reference checks passed on
200 randomized scenes with 4,000 rays each, covering 1,019,131 turns
including 410,837 refractions.

GCC and Clang each passed 96 CPU tests, 42 GPU tests and 1,116 Python
tests. The additional Python test for stale light after clearing an
odd-sized frame passed separately on both builds.

## Runtime tracer selection, animation and PNG export

Measurements against `9a023f6` on an RTX 4090, Release builds. Each pair
used the same compiler, resolution, ray budget and authored settings.
Times below are median milliseconds for a full `render_shot` at 1920×1080
in a persistent session, including readback. One warm-up, then three timed
frames per build with alternating order. First-use shader compilation and
PNG encoding are outside these times. Small differences can be GPU noise.

| Scene | Compiler | Rays | Before | After |
| --- | --- | ---: | ---: | ---: |
| crown | GCC 16 | 40M | 5112 | 3984 |
| two_blocks_ring | GCC 16 | 40M | 4862 | 3869 |
| crystal_field | GCC 16 | 40M | 1582 | 1249 |
| swell | GCC 16 | 10M | 4748 | 4322 |
| lens_lock | GCC 16 | 10M | 2358 | 2231 |
| three_spheres | GCC 16 | 10M | 381 | 351 |
| two_blocks_arc | Clang 23 | 5M | 628 | 488 |
| two_blocks_lamps | Clang 23 | 5M | 655 | 514 |
| crown | Clang 23 | 5M | 625 | 508 |
| lens_lock | Clang 23 | 5M | 1282 | 1223 |
| crystal_field | Clang 23 | 5M | 205 | 177 |

The tracer specializes one segment run without ellipses, with or without
conics. Both layouts and the general shader support contacts and surface
overrides. Each program is built on demand and cached. Selecting from the
packed buffers keeps the set bounded even when the scene changes every
frame. The driver may compile another program the first time a layout is
encountered. A trial assuming one conic run from scene statistics changed
pixels on kernel_rose and cloister and was discarded.

On an Iris Xe (Mesa) the layout with conics is compiled with the ellipse loop
left in. Without it Mesa allocates registers worse and slats_and_bowl,
two_blocks_ring, cloister and rainbow took 10 to 17 % longer than with the
general tracer. With it, at 1280×720 and 1M rays, median of five frames in
milliseconds, before and after: crown 1199, 1009; crystal_field 516, 446;
swell 1694, 1652; the four above within 2 %. All 28 scenes and shots give the
same light and pixels as before. Compiling a layout for the first time takes
1 to 1.5 s there, once: the driver keeps it.

Compared RGB bytes and raw `read_light()` bytes for every measured pair.
All 12 built-ins and 16 saved shots also matched their own compiler's
baseline at 960×540 and 500,000 rays. GCC and Clang can differ from one
another. To profile a saved shot with the existing fastest-frame benchmark,
run `python tools/bench.py shots/crown.json --rays 40000000 --repeat 3`.

For a deterministic three_spheres exposure and warmth animation, 120 frames
at 1280×720, 1M rays per frame, the median of three complete `anim.render`
runs including FFmpeg fell from 4.52 s to 0.66 s. The movies matched byte
for byte. Replaying a look saves the entire trace only while its inputs
remain fixed. With the moving camera in `three_spheres_center_zoom` every
frame retraced. At the same resolution and ray count, 120 frames over
eight seconds took 3.26 s before and 2.98 s after. The MP4 bytes matched
in all six runs.

For a Python still including session setup, rendering and saving a PNG,
`anim.render_still` went from 989 to 251 ms on prism and from 2054 to
1018 ms on crown. These are medians of three calls with cached shaders,
GCC, 1920×1080 and 10M rays. Shot loading and interpreter startup are
outside the measurement.

On 1080p three_spheres, crown and two_blocks_ring frames, seven warm writes
per image gave median PNG times of 227–234 ms for stb and 25–28 ms with
libdeflate level 1 (GCC). Python went from 716–821 ms using Pillow to
24–25 ms through the native writer. Decoded RGB was identical. Files were
about 32% smaller than stb's and 5–8% larger than Pillow's. With libdeflate
disabled Python uses the same stb fallback as the CLI.

## Reference Baseline

The benchmark scenes and scripts behind this table have been removed; it is
kept for the proportions.

- Date: 2026-04-03 00:06
- Commit: e8da824
- Run dir: bench/baseline/ (local, git-ignored)
- Total median: 30750ms
- Per-scene:

| Scene | Median (ms) | % of total |
|-------|-------------|------------|
| bench_mirror_hall | 8399 | 27.3% |
| bench_deep_bounce | 7511 | 24.4% |
| bench_dense_grid | 2895 | 9.4% |
| bench_prism_beam | 2591 | 8.4% |
| bench_grazing | 2041 | 6.6% |
| bench_dispersion_fan | 1784 | 5.8% |
| bench_all_shapes | 1623 | 5.3% |
| bench_tir_trap | 1191 | 3.9% |
| bench_arc_focus | 991 | 3.2% |
| bench_glass_sphere | 936 | 3.0% |
| bench_mixed_materials | 485 | 1.6% |
| bench_bezier_waveguide | 303 | 1.0% |
| **TOTAL** | **30750** | **100%** |

---

## Attempt 1: GPU max reduction
- Branch: opt/gpu-max-reduce
- Hypothesis: Replace CPU-side glReadPixels (14.7MB transfer + CPU scan) with GPU compute shader max reduction (4-byte readback). Should eliminate CPU-GPU sync overhead.
- Risk: low
- Changes: src/core/renderer.cpp — rewrote compute_max_gpu() to use max_reduce.comp
- Build: OK
- Fidelity: PASS (PSNR 94-109dB, SSIM 1.0 on all scenes)
- Performance:

| Scene | Before (ms) | After (ms) | Speedup | Confidence |
|-------|-------------|------------|---------|------------|
| bench_mirror_hall | 8399 | 8374 | 1.003x | noise |
| bench_deep_bounce | 7511 | 7446 | 1.009x | noise |
| bench_dense_grid | 2895 | 2793 | 1.036x | confirmed |
| bench_prism_beam | 2591 | 2519 | 1.029x | confirmed |
| bench_grazing | 2041 | 1964 | 1.039x | confirmed |
| bench_dispersion_fan | 1784 | 1716 | 1.040x | confirmed |
| bench_all_shapes | 1623 | 1547 | 1.049x | confirmed |
| bench_tir_trap | 1191 | 1130 | 1.054x | confirmed |
| bench_arc_focus | 991 | 892 | 1.111x | likely |
| bench_glass_sphere | 936 | 850 | 1.101x | confirmed |
| bench_mixed_materials | 485 | 450 | 1.078x | confirmed |
| bench_bezier_waveguide | 303 | 308 | 0.984x | noise |
| **TOTAL** | **30750** | **29989** | **1.025x** | **confirmed** |

- Verdict: MERGED (commit fd351ac)
- Cumulative speedup vs reference: 1.025x
- Analysis: The 2.5% total speedup is larger than expected for a once-per-scene operation. The improvement is proportionally larger on lighter scenes (glass_sphere 10%, arc_focus 11%) where the readback overhead is a bigger fraction of total time. Heavy scenes (mirror_hall, deep_bounce) show noise-level change as expected — their compute dominates. This confirms the bottleneck is in the compute shader.
- Lessons: The readback was a measurable drag on lighter scenes. The compute shader trace loop is clearly the main bottleneck for all heavy scenes.

---

## Attempt 2: Workgroup size 256
- Branch: opt/workgroup-256
- Hypothesis: Larger workgroups (256 vs 64) provide more warps for latency hiding and reduce dispatch overhead. Should help if shader is memory-latency-bound.
- Risk: low
- Changes: trace.comp (local_size_x = 256), renderer.cpp (group calc)
- Build: OK
- Fidelity: PASS (PSNR 67-84dB — lower due to different total threads per dispatch)
- Performance: 0.998x total (regression)
- Verdict: REJECTED
- Cumulative speedup vs reference: 1.025x (no change)
- Analysis: The trace shader is compute-bound, not memory-latency-bound. Larger workgroups increase register pressure, reducing actual occupancy. The PSNR drop is because 256-thread groups dispatch 50176 threads vs 50048, changing the exact ray set traced.
- Lessons: Don't pursue memory latency hiding. Focus on reducing computation per ray (shader ALU work). The shader is ALU-bound.

---

## Attempt 3: Multi-batch dispatch
- Branch: opt/multi-batch
- Hypothesis: Group 4 compute dispatches before 1 draw call to amortize draw overhead (pipeline state changes, barriers, draw indirect). Reduces draws from 200 to 50 per scene.
- Risk: low
- Changes: renderer.h/cpp (new trace_and_draw_multi method), cli/main.cpp (use multi-batch loop)
- Build: OK
- Fidelity: PASS (PSNR 86-112dB, SSIM ≥0.999998)
- Performance:

| Scene | Before (ms) | After (ms) | Speedup | Confidence |
|-------|-------------|------------|---------|------------|
| bench_mirror_hall | 8375 | 8240 | 1.019x | confirmed |
| bench_deep_bounce | 7442 | 7319 | 1.026x | confirmed |
| bench_dense_grid | 2811 | 2711 | 1.068x | confirmed |
| bench_prism_beam | 2515 | 2437 | 1.063x | confirmed |
| bench_grazing | 1966 | 1909 | 1.069x | confirmed |
| bench_dispersion_fan | 1711 | 1644 | 1.085x | confirmed |
| bench_all_shapes | 1531 | 1486 | 1.092x | confirmed |
| bench_tir_trap | 1125 | 1083 | 1.100x | confirmed |
| bench_arc_focus | 883 | 859 | 1.154x | confirmed |
| bench_glass_sphere | 855 | 833 | 1.124x | confirmed |
| bench_mixed_materials | 443 | 448 | 1.083x | confirmed |
| bench_bezier_waveguide | 277 | 275 | 1.102x | confirmed |
| **TOTAL** | **29934** | **29244** | **1.052x** | **confirmed** |

- Verdict: MERGED (commit 8f56394)
- Cumulative speedup vs reference: 1.052x
- Analysis: Confirmed 5.2% improvement. Light scenes gain more (10-15%) because draw overhead is a bigger fraction. Heavy scenes still gain 2-3% from fewer pipeline state transitions. The pattern is exactly as predicted: overhead amortization helps proportionally more where overhead is a bigger fraction.
- Lessons: Per-batch overhead (barrier + draw + state changes) was ~5% of total time. 4 dispatches per draw was sufficient — more would require proportionally more SSBO memory.

---

## Attempt 4: Two-pass intersection (distance-only first pass)
- Branch: opt/shader-opts
- Hypothesis: Splitting intersection into distance-only search + material reconstruction for the winner should reduce register pressure. Carrying 1 float (best_t) instead of 11 floats (Hit struct) through the search loop should improve GPU occupancy.
- Risk: medium
- Changes: trace.comp — split each hit_* function into dist_* (returns float t) and make_hit_* (returns full Hit)
- Build: OK
- Fidelity: PASS (PSNR 85-109dB)
- Performance: **0.828x total (17% REGRESSION)**
- Verdict: REJECTED
- Cumulative speedup vs reference: 1.052x (no change)
- Analysis: The two-pass approach was dramatically worse. Root cause: the "reconstruction" pass re-reads the winning shape from the SSBO (second memory access), and the switch/branch to dispatch to different make_hit_* functions causes thread divergence. The GLSL compiler already handles the Hit struct efficiently — it likely keeps the active `best` hit in registers and the conditional assignment `if (h.t < best.t) best = h` compiles to predicated moves (no branch). The "optimization" added work without removing any.
- Lessons: **Do not fight the GLSL compiler on register allocation.** The compiler handles struct-of-arrays vs array-of-structs decisions. Extra SSBO reads are extremely expensive relative to register operations. Branching on shape type causes warp divergence. Focus optimizations on reducing TOTAL work, not reorganizing existing work.

---

## Attempt 5: Shader micro-optimizations (retest with GPU active)
- Branch: opt/shader-micro-v2
- Hypothesis: Precompute inv_wl_sq, use inv_denom in segment intersection, skip exp() when absorption=0. Previous test was invalid (GPU was throttled in P8 state due to monitor off).
- Risk: low
- Changes: trace.comp — 3 small edits
- Build: OK
- Fidelity: PASS (PSNR 92-112dB)
- Performance: 0.998x total (noise)
- Verdict: REJECTED — no measurable improvement
- Cumulative speedup vs reference: 1.052x (no change)
- Analysis: With GPU properly active (P0, 2520 MHz), the micro-opts have zero impact. The GLSL/NVIDIA compiler already performs these strength reductions (CSE on division, dead code elimination for exp(0)). Manually rewriting these patterns does not help.
- Lessons: **The NVIDIA GLSL compiler is very good at micro-optimization.** Don't waste time on strength reductions the compiler already does. Focus on algorithmic changes that the compiler CANNOT do: reducing total work (fewer intersection tests, fewer bounces), or restructuring memory access patterns.

---

## Attempts 6-9: Various (all rejected)
- Attempt 6 (precomputed segment normals): REJECTED — larger struct (48→56 bytes) hurt cache
- Attempt 7 (multi-batch 10): REJECTED — larger SSBO hurts heavy scenes, draw overhead already amortized
- Attempt 8 (AABB early-out): SKIPPED — analysis showed AABB saves only ~3 ops per rejected circle vs discriminant check
- Attempt 9 (mega-dispatch): REJECTED — no improvement, PSNR dropped near WARN

---

## CRITICAL FINDING: GPU Timing Analysis
- Added GPU profiling (glFinish barriers to split compute vs draw time)
- **Result: 99%+ of time is in the INSTANCED DRAW, not the compute shader!**
  - mirror_hall: compute=17ms (0.2%), draw=8565ms (99.8%)
  - deep_bounce: compute=15ms (0.3%), draw=5112ms (99.7%)
  - dense_grid: compute=28ms (1.0%), draw=2685ms (98.9%)
- The compute shader traces 10M rays in 15-30ms. All previous shader optimization attempts were targeting <1% of the runtime.
- The draw bottleneck is millions of tiny triangles (2.4M quads = 4.8M triangles, each ~3px) with RGBA32F additive blending.

---

## Attempt 10: Direct-to-image accumulation
- Branch: opt/direct-image
- Hypothesis: Replace SSBO→instanced draw with imageAtomicAdd in the compute shader. Eliminates the 99% draw bottleneck.
- Risk: high
- Changes: trace.comp (Wu AA line rasterizer + imageAtomicAdd), renderer.cpp/h (R32UI images), postprocess.frag (read R32UI), removed SSBO/draw pipeline
- Build: OK
- Fidelity: FAIL (PSNR 6-25dB — line width mismatch: Wu=1px vs original=3px)
- Performance: 1.39x total speedup (mirror_hall 1.51x, deep_bounce 1.50x) — huge gains
- Verdict: REJECTED due to fidelity failure
- Follow-up attempt with thick DDA lines: still FAIL (PSNR 5-24dB) and slower (0.95x)
- Analysis: Direct-to-image produces a fundamentally different spatial distribution of light than smoothstep quad rasterization. Matching the exact AA profile in software is extremely difficult. The brightness was 3.3× off even with matching smoothstep parameters.
- Lessons: The draw pipeline IS the bottleneck, but replacing it with software rasterization in compute either doesn't match fidelity (Wu) or is too slow (thick DDA). Need to find ways to make the EXISTING draw pipeline faster instead.

---

## Attempt 11: RGBA16F two-stage accumulation
- Branch: opt/rgba16f-fbo
- Hypothesis: Use RGBA16F staging buffer for per-batch blending (2× faster than RGBA32F), then composite to RGBA32F for precision.
- Risk: high
- Performance: 3.44x-3.92x total speedup (extraordinary)
- Fidelity: FAIL — hot pixels in mirror_hall/deep_bounce overflow float16 precision. 3 of 12 scenes PASS (bezier_waveguide 65dB, dense_grid 51dB, mixed_materials 58dB), but 9 FAIL (PSNR 10-37dB).
- Verdict: REJECTED — float16 fundamentally cannot accumulate thousands of small values at hot pixels.
- Lessons: RGBA16F blending is 2-3× faster than RGBA32F on the RTX 4090. The speedup confirms the bottleneck is blending bandwidth. But float16's 10-bit mantissa causes catastrophic precision loss when many small values accumulate at the same pixel.

---

## Attempt 12: Reduce line thickness (1.5→0.75/1.0 px)
- Branch: opt/thin-lines
- Hypothesis: Thinner lines = fewer pixels per segment = less blending work.
- Performance: thickness=0.75: 1.58x, thickness=1.0: 1.31x
- Fidelity: FAIL — thinner lines produce fundamentally different spatial distribution (PSNR 17-42dB)
- Verdict: REJECTED
- Lessons: Line thickness directly controls visual appearance. Even with intensity compensation, the spatial distribution change fails fidelity.

---

## Attempt 13: Direct-to-image with NV_shader_atomic_float (R32F)
- Branch: opt/direct-image-float32
- Hypothesis: Use GL_NV_shader_atomic_float for imageAtomicAdd on R32F images. Full float32 precision + DDA thick line rasterizer.
- Performance: 0.95x (slight regression!)
- Fidelity: FAIL (PSNR 15-46dB)
- Verdict: REJECTED — imageAtomicAdd contention on hot pixels makes compute atomics SLOWER than hardware ROPs.
- Lessons: Hardware rasterizer + ROPs are highly optimized for additive blending. Compute shader atomics cannot compete due to serialization at contended pixels.

---

## FINAL SUMMARY

### Speedup achieved
**1.052x cumulative** vs reference baseline (from GPU max reduction + multi-batch dispatch).

### What worked
1. **GPU max reduction** (+2.5%): Replaced CPU readback of entire float FBO with GPU compute shader max reduction. Reduced overhead on light scenes.
2. **Multi-batch dispatch** (+5.2%): Grouped 4 compute dispatches per draw call to amortize draw pipeline overhead. Reduced number of draw calls from 200 to 50.

### What didn't work and why
3. **Workgroup size 256**: Slight regression. Shader is ALU-bound, not memory-latency-bound.
4. **Two-pass intersection**: 17% regression. Extra SSBO re-reads and branch divergence outweigh register pressure savings.
5. **Shader micro-opts** (inv_denom, inv_wl_sq, skip exp): No improvement. NVIDIA GLSL compiler already performs these optimizations.
6. **Precomputed segment normals**: Larger GPUSegment struct (48→56 bytes) hurt cache.
7. **More dispatches per draw (10)**: Larger SSBO hurts heavy scenes.
8. **Mega-dispatch**: No improvement vs 4 small dispatches.
9. **Line thickness reduction**: Fails fidelity. Different spatial distribution.
10. **Direct-to-image (R32UI)**: 1.39x speedup but FAIL fidelity (Wu AA mismatch).
11. **RGBA16F staging**: 3.44-3.92x speedup but FAIL fidelity (float16 precision loss on hot pixels).
12. **Direct-to-image (R32F + NV atomics)**: Slower than hardware ROPs due to atomic contention.

### Root cause analysis
**GPU profiling revealed that 99%+ of rendering time is in the INSTANCED DRAW pipeline (RGBA32F additive blending), NOT in the compute shader.** The compute shader traces 10M rays in just 15-30ms. The draw renders 120M+ line segments as anti-aliased quads with additive blending, requiring terabytes of RGBA32F bandwidth.

This is a fundamental architectural constraint of the current pipeline. The line rendering approach (compute → SSBO → instanced quads → RGBA32F additive blend) is bandwidth-bound at the ROP blending stage. All attempts to replace or optimize this blending pathway either:
- Fail fidelity (different line profiles, precision loss)
- Are slower (compute atomics can't match dedicated ROP hardware)

### Remaining opportunities
1. **Hybrid RGBA16F/32F**: Use RGBA16F for scenes where per-pixel accumulation is low (3 of 12 scenes pass), RGBA32F for dense scenes. Requires runtime density detection.
2. **Segment deduplication**: Merge overlapping line segments before drawing to reduce triangle count.
3. **Tile-based accumulation**: Render in tiles, accumulating fewer segments per tile.
4. **Alternative line rendering**: Use GL_LINES with glLineWidth instead of quads (needs driver support testing).
5. **Vulkan port**: Vulkan's render passes and subpass dependencies could enable more efficient blending pipelines.
6. **Resolution reduction**: Lower internal resolution with upscaling (changes output).

---

## Attempt 14: Line-space accumulation (2026-12, opt-in)

Replaces the instanced-quad draw, the stage this log identifies as 99% of a
frame, with deposits into a hierarchy of rays and one gather pass over the
image. Design and usage: `docs/LINE_SPACE.md`. Enabled with
`RenderSession(line_space=True)` or `--line-space`; the quad pipeline stays the
default because most scenes do not reach `pass`.

Intel Iris Xe (Mesa), 1920x1080, authored ray counts, same rays in both paths,
best of several frames:

| Scene | Quads (ms) | Line space (ms) | Speedup | PSNR (dB) | SSIM | Verdict |
|-------|-----------|-----------------|---------|-----------|------|---------|
| crystal_field | 36033 | 4730 | 7.6x | 51.6 | 0.9963 | warn |
| diamond | 93282 | 6356 | 14.7x | 51.2 | 0.9956 | warn |
| double_slit | 20222 | 1252 | 16.1x | 56.0 | 0.9977 | pass |
| fiber | 7153 | 862 | 8.3x | 55.7 | 0.9983 | warn |
| lens | 92784 | 4274 | 21.7x | 45.5 | 0.9943 | warn |
| mirror_box | 90470 | 6237 | 14.5x | 51.6 | 0.9953 | warn |
| mirrors | 40843 | 3864 | 10.6x | 52.4 | 0.9968 | warn |
| prism | 10753 | 686 | 15.7x | 56.2 | 0.9979 | pass |
| ring | 62033 | 4905 | 12.6x | 53.5 | 0.9972 | warn |
| three_spheres | 82071 | 5813 | 14.1x | 52.5 | 0.9958 | warn |
| twin_prisms | 54004 | 3220 | 16.8x | 45.7 | 0.9973 | warn |

GPU memory about 600 MB. A frame costs roughly 0.2 s of
tracing per 10M rays, a fixed 0.08 s gather, and the deposits, which dominate.
Line space is ahead of quads from about 100k rays at 1080p.

Retained lessons:

- Deposits are memory-bound: about 0.6 ns each on prism, where light stays in
  beams, and about 2 ns on mirrors, where it scatters.
- Top-level ray length: 16 rows is the best compromise (frame time in seconds
  for prism / mirrors / crystal_field / lens: 8 rows 1.2 / 6.3 / 5.4 / 8.6;
  16 rows 0.75 / 3.6 / 7.0 / 4.6; 32 rows 0.83 / 4.5 / 8.7 / 4.0). Longer rays
  mean fewer deposits per segment but more scattered ones.
- Slot layout: keeping the 2L+1 offsets of one start cell adjacent is 25-40%
  faster on scattered scenes than one plane per offset. Grouping all levels of
  a 16x16 image tile together was about five times slower. Ordering start
  cells by column first, so that the successive blocks of one line are close
  in memory, was no faster: prism equal, mirrors 4.2 s against 3.7 s,
  crystal_field 6.4 s against 4.9 s, and no gain at 2160p.
- Gathering in place in the slot buffer, instead of through two float
  textures, gives the same image bit for bit with 350 MB less memory.
- A fitted 5x5 kernel with negative taps scored 35.5 dB on lens (dark fringes
  beside saturated beams); the best non-negative kernel, five taps, scored 43.7.
- Hard segment ends (whole rows, chosen by their centres) and widening across
  the rays only, in line space, replaced fractional end rows and that five-tap
  image kernel: 0 to +5 dB per scene (mirrors 47.9 to 52.2, fiber 50.1
  to 55.0), prism and double_slit reach `pass`, and one or two fewer deposits
  per segment. Centre weight of the three-tap kernel: 0.5-0.6 suits dense
  scenes, 0.7-0.8 the beam scenes; 0.6 is used.
- Widening each single-row ray at right angles to itself (neighbours along
  (1, -D) for a ray along (D, 1), half weight when diagonal) instead of
  straight across the columns: beam chamber 33.5 to 35.5 dB, other scenes
  within 0.3 dB.
- Block ends rounded to the nearest column instead of at random (antithetic
  pair, exact in expectation): +1 dB at 50k-200k rays, +0.5 at 1M, lens 44.7
  to 45.5, twin_prisms 44.5 to 45.7, and no random number per deposit position.
- Worst cases: `beam_chamber_starter.py` frame 0, 35.7 dB, a one-pixel rim
  along the walls of a chamber saturated far beyond white; a single zero-width
  ray holding all the light of a frame, 16-25 dB, saturated lines 4-5 pixels
  wide against 3.
- While ends were rounded at random, depositing all three outcomes doubled
  deposit time for +0.1 to +0.7 dB at 10M rays (+2 dB at 200k); rounding to
  the nearest column made it moot.
- One slot buffer per orientation keeps each under the 2 GB block limit, so
  3840x2160 runs (2.4 GB) instead of falling back to quads; same time and
  image at 1080p. The lead there is small and unstable: prism 38.0 s with
  quads, 12 s in three line-space runs and 34 s in three others of the same
  build; mirrors 143.9 s, then 69 s and 133 s. Deposit time on prism for the
  same 19M segments, in the faster runs: 0.53 s at 1080p, 1.85 s at 1440p,
  2.7 s at 1800p, 8.65 s at 2160p; top-level rays of 32 or 64 rows halve and
  quarter the deposits at 2160p without making it faster (6.2 s, 8.5 s).
- Measuring: for a few minutes after a compile the machine runs the same
  frame five times slower (prism 3.7-4.3 s instead of 0.65 s). Time a known
  frame first and wait until it is back to normal.
- `glClearBufferData` on the 600 MB slot buffer took 240 ms (Mesa clears on the
  CPU); a compute pass that writes zeros brought the fixed cost per frame from
  0.36 s to 0.08 s.
- Finer hierarchies buy little (NumPy model): half-pixel columns halve the
  single-line error at four times the memory; rays between row centres instead
  of row boundaries gain 0.6 dB. Work-group size (16, 64, 256) makes no
  difference to the deposit pass.
- Exact agreement with the quads is out of reach at pixel resolution: the quad
  cross-section depends on each line's sub-pixel position, which whole-pixel
  rays cannot carry.
- Reciprocal HRC as a renderer in place of the tracer:
  about 50 ms at 1024x1024, but direct light and hard shadows only; relative
  RMSE 0.47-1.19 against lpt2d on the authored scenes.
- Two GPU jobs at once on this machine corrupted a render; benchmark one at a
  time.

## Tracer rewrite and line space as the default (2026-12)

The measurements above this section compare against the quad pipeline of the
time, whose tracer dropped segments below fixed brightness thresholds, drew
absorption flat along a segment and clamped colours per wavelength. They do
not carry over.

Since the rewrite (`trace.comp` header; `docs/LINE_SPACE.md` for the current
table) accuracy is measured against the same rays drawn at four times the
resolution, on the light before the look (`RenderSession.read_light`). By that
measure line space is 5 to 10 dB closer than quads on every authored scene and
4 to 16 times faster at authored settings.

Per ray, the rewrite costs more than the tracer it replaced: rays are no
longer dropped when dim, colours are non-negative in all three channels (three
writes per deposit where a clamped single-wavelength colour often wrote one or
two), and segment ends are deposited row by row. Prism at authored settings
takes 2.2 s where the previous line-space build took 0.7 s. Noise per ray, in
display RGB against a 40x reference: 3.4 to 4.5 times fewer rays needed where
nothing disperses (mirrors, double_slit), 2.3 times on prism, no change where
almost every path goes through dispersive glass (three_spheres,
crystal_field).

## Rays traced in an order that keeps neighbours together (2026-12)

Deposits into line space were 75 to 93 % of a frame. Two experiments said why:
writing one channel per deposit instead of three saved 3 to 9 %, and tracing
the rays of a batch in order of direction, which changes nothing else, halved
the deposit time. A deposit costs its cache miss, and rays in the shuffled
order of the Sobol sequence miss every time.

Kept: `ray_of` in `trace.comp`. A batch still traces the rays numbered base to
base + count, each once, so the image does not depend on the batch size; it is
cut into aligned blocks of 2^k numbers, and within a block the low k bits are
reversed, which goes through the block in the order of the first Sobol
coordinate. Owen scrambling of the value keeps neighbours together (it swaps
the halves of every interval). The first coordinate chooses the light and,
with what is left of it, the direction, so neighbours leave the same light
side by side. The shuffle of the index that came before the Sobol point is
gone: it existed to give seeds different sets, which the scrambling does.

| Scene (authored settings, 1080p, whole CLI run) | Before | After |
| --- | --- | --- |
| crystal_field | 16.9 s | 9.4 s |
| diamond | 16.4 s | 11.2 s |
| double_slit | 3.6 s | 2.5 s |
| fiber | 3.6 s | 2.2 s |
| lens | 9.6 s | 8.8 s |
| mirror_box | 15.0 s | 10.9 s |
| mirrors | 9.6 s | 5.4 s |
| prism | 3.2 s | 2.3 s |
| ring | 14.1 s | 9.6 s |
| three_spheres | 16.4 s | 10.7 s |
| twin_prisms | 7.9 s | 7.9 s |

The image is the same one: against the exact image of its rays, PSNR is
unchanged to 0.1 dB on every scene, and old and new differ as two seeds do.

Not kept: top-level blocks of 32 rows (deposits 1.7 times slower although
there are half as many) or 8 rows (1.2 times slower); batch sizes that are
powers of two (no difference).

## Deposits a band of rows at a time (2026-12)

At 3840x2160 a deposit took 5 to 10 ns against 1.2 ns at 1920x1080, with the
memory in 2 MB pages and whatever the batch size. What a segment writes lies
all along it, at 3840x2160 one block to a page, over 2.4 GB of slots; at
1920x1080 scenes whose rays go every way (crystal_field) showed the same in
smaller. Restricting each pass over the segments to the blocks in one band of
rows brought the cost of a deposit back to 1.3 to 1.8 ns at any size.

Kept: `kBandCells` in `linespace.cpp`, bands of at most 1.5 million start
cells (rows times columns), the same size within an orientation. 1.1 and 1.6
million measure the same; 2.2 million (one band at 1920x1080) is twice as slow
on crystal_field and three_spheres; 0.6 million a tenth slower everywhere for
the passes it adds.

| Frame, authored settings | 1920x1080 before | after | 3840x2160 before | after |
| --- | --- | --- | --- | --- |
| crystal_field | 8.8 s | 4.9 s | | 10.0 s |
| diamond | 10.5 s | 8.3 s | | 16.3 s |
| fiber | 1.6 s | 1.7 s | | 2.9 s |
| lens | 8.4 s | 8.4 s | | 15.4 s |
| mirrors | 5.2 s | 5.0 s | 46.0 s | 9.5 s |
| prism | 1.6 s | 1.7 s | 8.9 s | 3.1 s |
| ring | 9.0 s | 6.7 s | | 12.7 s |
| three_spheres | 10.1 s | 7.7 s | | 14.7 s |

The total of a banded image is that of its rays to 5e-5
(`test_an_image_deposited_in_bands_holds_the_light_of_its_rays`).

`tools/bench.py` made these tables; the `LPT2D_LINESPACE_PROFILE` environment
variable is gone, replaced by `RenderSession(..., profile=)` and
`lpt2d-cli --profile`.
