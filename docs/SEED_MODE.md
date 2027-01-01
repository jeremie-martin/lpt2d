# Seed Mode

`seed_mode` is an authored trace setting:

- `deterministic` (the default): every frame uses the same random numbers, so
  noise stands still and an animation does not flicker.
- `decorrelated`: the seed is derived from the frame number, so noise differs
  from frame to frame, and frame `N` is the same each time it is rendered.

There is one seed per frame, and the rays of a frame are numbered through all
its batches (`src/core/renderer.cpp`, `trace_seed`). Nothing depends on wall
clock time or on what a session rendered before. Progressive previews can
change the number of rays submitted per refresh. At the same ray count
and framing they use the same [accumulation boundaries](LINE_SPACE.md)
as a final render. Reproduce pixels with the same renderer build, sampling
plan, GPU and driver. Even on the same GPU, different compilers can round
the geometry and colour data differently before tracing. See the
[Round comparison procedure](../benchmarks/round/README.md#performance).

It is saved in the shot, under `trace`, because it changes what the shot looks
like over time: the GUI, the CLI and Python must agree on it. The frame number
is not saved. It is render context: Python takes it from the timeline, the CLI
from `--frame`, the GUI from the Shot tab's frame number.

## Sampling method

The tracer requires OpenGL 4.3 with at least 12 compute shader storage blocks
and 12 storage buffer binding points. An active EARS policy needs 13 of each
for roulette, 14 for splitting. The renderer checks both limits before
installing a policy and reports what the current GPU provides.

The renderer chooses how to spend the shot's ray budget. Its sampling method
applies to the entire session, including previews and retries. It does not
change the shot file. Set the same method when reproducing an export. Both
methods follow the seed rules above and stratify
[line-space rounding](LINE_SPACE.md) in the same way.

- `weighted` is the default, in the GUI, the CLI and Python. It keeps more
  paths at partially absorbing surfaces and reduces their weights. It uses no
  pilot renders or image filter.
- `standard` is the plain method, kept as the independent check of the
  other: at a surface each ray is reflected, transmitted, scattered or
  absorbed. The noise of the two differs, also at a fixed seed.

Each surface poses a binary choice. Glass and splitters reflect or
transmit. Opaque surfaces reflect (specular or diffuse) or absorb.
For opaque surfaces with mean reflectance `S`, weighted sampling proposes
a return probability of `S / max(S, 0.25)`. A half-reflecting mirror
returns every ray at half weight. The denominator limits the extra work
on dark surfaces.

Both samplers count the less likely outcome on the 32-bit grid. A
positive mass gets at least one tick. Each wavelength's contribution
is multiplied by its surface response divided by the actual probability
of the event. The same rule applies to roulette on paths and individual
wavelengths carrying little light.

Both methods draw the light and direction, wavelength, position and first
event from scrambled Sobol points. Weighted sampling uses four more
coordinates of each point for the first few scattering decisions, including
rough facets, diffuse directions and dispersion. It then continues on the
per-ray pseudorandom stream. This spreads the early paths more evenly
without changing the angular distribution of a material.

When a path first needs a spectrum, it carries four wavelengths.
For a full continuous spectrum the weighted method gives more samples to
wavelengths that contribute strongly to linear RGB. It draws one sample
from each quarter of that distribution. Each of the 1,024 equal-probability
intervals contributes its actual width divided by `400 / 1024` nm, so the
expected integral is still uniform in wavelength. This correction comes
before the source spectrum and the material response. Shorter continuous
ranges use uniform wavelength samples.

When dispersion sends wavelengths in different directions, select one
of the four according to its remaining visible power. Use 31 bits so
even the last endpoint fits in an unsigned 32-bit integer. Each positive
lane has at least one tick. Divide its contribution by the actual
selection probability. At a smooth interface a sharp spectral line keeps
its own wavefront. A continuous range spans different directions.

Light sources and spectral lines each partition a 32-bit coordinate.
Every positive power has at least one outcome. Zero powers have none.
Each draw carries the physical power fraction divided by its actual
fraction of the integer grid. An additional random offset within a tick
keeps even a one-tick lamp's range of headings or a line's spectral width.
If a relative weight would fall below the normal float range, preparation
reports it. Positive probability does not guarantee a hit in one frame.

When glass absorbs wavelengths differently, weighted sampling draws
their combined light in [one packet](LINE_SPACE.md#absorption). A tenth
Sobol coordinate chooses how the light fades between the two endpoint
colours. An eleventh offsets the cuts along the piece. Both are scrambled
per bounce and only affect drawing. The path continues with the full
transmitted spectrum.

When inspecting `trace_paths`, compare the energy carried by the returned
segments. A count of paths alone no longer measures reflectance.
The last column identifies the primary across all batches and layers.
Multiply by `2**24` to recover its integer index. All branches and
spectral pieces from a primary keep that index. Drawing uses a separate
random coordinate. Each row takes 48 bytes. The entire returned array
is limited to 512 MiB by default, including all children. Pass
`max_bytes=...` to set another limit. The call raises `ValueError`
before exceeding it and never returns a truncated image of the paths.

## Estimating a ray budget

If you have a noise target, measure it at the intended size with the final
look. In Python the shot's ray count sets the ceiling. For example, to aim
for an RMS noise of two RGB8 code values per channel across the picture,

```python
import anim

estimate = anim.estimate_rays(shot, rgb_noise=2, sampling="weighted")
print(estimate.rays, estimate.predicted_noise, estimate.pilot_rays)
shot.trace.rays = estimate.rays
```

Use the same sampler for the final render. Choose `"weighted"` (the default),
`"standard"`, a [lamp allocation](#sampling-plans) or a
[path continuation plan](#path-continuation-with-ears). For a film, measure a few
representative frames including the most demanding ones. Keeping a single
budget throughout preserves the sampling pattern on static parts of the set.
To share setup with the final render in an existing session, call
`session.estimate_rays(shot.to_cpp(), rgb_noise=2)`. The session retains
the second probe as its last frame. Both forms leave the shot unchanged.

The estimate uses two renders with different scrambles (frames −2 and −1).
Each uses `pilot_rays` rays, by default 65,536, up to the ceiling. The
returned `pilot_rays` counts both probes together. They are extra work and
never added to the production image. Allow for the separate cost of making
a sampling plan when using one.

The variance of the difference of two independent images is twice the
variance of one. So `pilot_noise` is the RMS difference of the RGB8 channels
divided by √2. To predict noise at N rays from a probe of P rays, scale each
absolute channel difference by √(P/N). For a scaled difference of k + f,
with k whole codes and 0 ≤ f < 1, use the expected squared difference
`(1 − f) k² + f (k + 1)²`. This assumes a uniformly placed rounding boundary
and lets a sub-code difference still contribute a one-code change.

`rays` is the smallest count at least as large as a probe that leaves a
10% margin below the target, or the ceiling if that is out of reach.
`predicted_noise` gives the forecast at this count, even when it exceeds
the target. Check it before reducing a budget. A high pilot cost can
outweigh the saving on a small render.

The probes are never denoised, whatever `trace.denoise` says. What a denoiser
leaves no longer falls as 1/√N, and part of it is the same in both probes.

This estimates variation across scrambles. The response of the look,
clipping and the convergence rate of a particular scene can all affect
the forecast. Rare light paths may miss both probes. A small global noise
estimate can hide a noisy caustic, a systematic shift or flicker. Use
[independent references](../benchmarks/round/README.md#sampling-quality)
to judge a change of sampler or a claim of matching another render.

## Sampling plans

For an animation that changes lighting on a fixed set, Python can measure
how much noise each light contributes and give it a fixed share of the rays.
Use a representative shot with the actual scene, camera and trace settings.
Include the lamps that will shine during the sequence.

```python
import anim

plan = anim.plan_sampling(shot)
print(plan.lamps, plan.shares, plan.pilot_rays)
anim.render(animate, timeline, "film.mp4", settings=shot, sampling=plan)
still = anim.render_frame(animate, timeline, settings=shot, frame=10, sampling=plan)
```

Keep the same plan for previews, exports and individual frames. It contains
only numbers. A new session starts with an empty cache and renders the same
image. Choose a new plan if the lighting changes substantially. A poor
allocation can increase noise, particularly where a faint lamp becomes bright.

- `plan_sampling(shot, rays=32768, max_lamps=8)` runs two independent probes
  per active layer on a raster with a longest side of at most 512 pixels.
  For large lamp counts, the longest side decreases so the error rasters
  share a 64 MiB budget. The cost in rays is `plan.pilot_rays`. The two
  probes use each layer's decorrelated scrambles for frames −4 and −3,
  outside the timeline and distinct from the noise estimate. Use those
  negative indices only to replay the probes. They contribute no light
  to the final image.
- The highest-power lamps get separate layers. A neon's power depends on
  its length after placement. Scene order breaks ties. `plan.lamps` indexes
  the selection in scene order, starting at zero with ungrouped lamps, then
  each group's lamps. Keep that order stable. The last entry of `plan.shares`
  covers the remaining lamps, sky and emissive surfaces together.
- The probes compare linear light before the look. For each source, sum its
  squared differences over the frame, weighting pixels by inverse brightness
  with a floor of 4% of mean brightness. This approximates error after a
  square-root response. Allocate in proportion to the square root of each sum.
  For independent estimates with variance `v_i / n_i`, this allocation minimizes
  total variance at a fixed budget. These probes are estimates. The rule keeps
  at least 5% of each source's power share before normalization to protect
  poorly sampled paths.
- `shot.trace.rays` still sets the frame budget. Each measured layer gets at
  least one ray, with remaining rays assigned by largest remainder. A layer with
  power `P` and `n` rays contributes its weighted path sum times `P / n`.
  The renderer adds the contributions in floating point before glow and the
  look. The same weights apply to `trace_paths`. If a layer fades to zero,
  its allocation contributes zero without tracing. The other layers keep
  their samples, so their noise stays still as the lamp goes out.
- With too few rays, a missing lamp or a newly active layer without a share,
  the renderer uses ordinary weighted sampling for the frame. A plan measured
  with only one active layer also uses ordinary weighted sampling.
- During animation the renderer caches up to 512 MiB of layer textures.
  If a cache target cannot be allocated, the renderer traces that layer
  again when needed. The sample allocation and the sum stay the same.

Plans have a setup cost and a separate accumulation pass per active layer.
For stills, rapidly moving geometry or changing seeds, compare with ordinary
weighted sampling. Use [the quality benchmark](../benchmarks/round/README.md#sampling-quality)
to check smaller budgets.

## Path continuation with EARS

Python can learn how much work to spend **after a ray meets a surface**.
This is an experimental form of [efficiency-aware Russian roulette and
splitting](https://graphics.cg.uni-saarland.de/publications/rath-sig2022.html)
for a renderer where every visible piece of a path deposits light.
Compare with `sampling="weighted"` to isolate its effect.

Pass `sampling="ears"` to `anim.render`, `render_still` or `render_frame`
to train once in the same session that draws the picture. Each call
evaluates `animate` on frame zero even when you select a different frame
or a subrange. If the output includes frame zero the callback runs just
once for it. This keeps the sampling policy the same when you export a
frame from a movie.

```python
import anim

anim.render(animate, timeline, "film.mp4", settings=settings, sampling="ears")
image = anim.render_frame(animate, timeline, settings=settings, frame=10, sampling="ears")
```

If the lights are off on frame zero or you want several exports, fit an
explicit plan once on a representative frame.

```python
sample = anim.resolve_frame(animate, timeline, settings=settings, frame=30)
plan = anim.plan_ears(sample)
image = anim.render_frame(animate, timeline, settings=settings, frame=10, sampling=plan)
anim.render(animate, timeline, "film.mp4", settings=settings, sampling=plan)
```

Train on a representative shot with the lights and geometry present.
`resolve_frame` calls the callback once and applies the same overrides as
the renderer. If you already have a populated `anim.Shot`, pass it
directly to `plan_ears`. Use the same plan for a still, an entire sequence
or a single frame exported later. The plan holds a table of rates.
Moving or rotating a lamp or object still requires new paths.
An outdated plan can waste time or increase noise, especially when a new
path starts lighting a dark region.
Check several frames and retrain for a different scene. Choose either this
plan or a lamp allocation per session.

With `anim.estimate_rays(shot, rgb_noise=2, sampling="ears")`, the pilot
uses the supplied shot. The two noise probes cost extra. Pass the fitted
plan instead to estimate the noise you'll get using that plan on another frame.

A low-level `RenderSession` has no timeline. Pass a plan at construction,
or fit and install one directly in a weighted session.

```python
from contextlib import closing
from _lpt2d import RenderSession

with closing(RenderSession(sample.canvas.width, sample.canvas.height, sampling="weighted")) as s:
    plan = s.train_ears(sample, rays=1024, split=True)
    result = s.render_shot(sample)
    light = s.read_light()
    s.clear_ears()  # return to ordinary weighted sampling
```

- Fitting or clearing discards the session's last frame. A failed fit
  keeps the previously installed plan. The pilot reads back at most 4 MiB
  at a time (or one longer path), keeps only visited steps, and releases
  its GPU storage before fitting the rates. A whole pilot can exceed one
  storage block. To bound work, `rays × depth × 24` must fit in 640,000,000
  bytes and one path must fit in a storage block. Pass
  `sampling=plan` when creating another session. With `split=False` the
  pilot may thin continuations but never branches.
- The default pilot traces 1,024 primary rays on a separate random stream.
  Vary the unsigned 32-bit `seed` of `plan_ears` or `train_ears` to check
  how sensitive a fit is to the pilot paths. If a rare scattering event
  changes the choice across seeds, try `anim.plan_ears(sample, rays=4096)`
  on a representative frame. A larger pilot costs more and can still
  miss paths that become important later. Each pilot uses a distinct
  input permutation from production for both the Sobol coordinates and
  the later random choices, even if a frame hashes to the pilot seed.
  It contributes no light to the frame. `plan.mode` reports the chosen
  method. `weighted` falls back to ordinary dim-path roulette when the pilot
  finds no useful evidence. `full` keeps the full continuations observed
  in the pilot. `roulette` and `split` use the fitted rates.
  `plan.decisions` counts eligible
  pilot hits, `plan.splits` counts sites chosen for branching, and
  `plan.terminated` estimates the number of branches stopped by roulette.
  These describe the pilot. `total_rays` and `traced_rays` in the render
  result still count primary rays. The time to fit the plan is separate.
  In `trace_paths`, children keep the original ray number. Several pieces
  can start where one piece ends.
- Use `profile="counts"` to measure `session.profile()["extra_paths"]`,
  the number of additional children contributing to completed renders since
  the last resize. Segment and deposit counts follow the same rule. Times
  include retries. Counting slows down rendering. Time a normal session
  separately.
- Allow for one extra shader compilation on first use of each new variant.
  At small budgets the pilot alone can cost more than it saves. A scene
  with little scattering may never use splitting. In a scene with rare
  scattering into the view, splitting can improve noise at extra cost.
  Check both wall time and error with the
  [quality runner](../benchmarks/round/README.md#sampling-quality).
  To see what extra rays can buy in a similar time, try
  `--baseline-sampling weighted --sampling ears --match-time 10000000 --reference-rays 134217728`.
  The runner times a few budgets, then measures error with separate seeds.

For a single shot, the CLI can train on the input after applying overrides.
It reports the pilot separately when profiling. To reuse one plan over
multiple frames, use Python.

```sh
./build/lpt2d-cli --scene benchmarks/round/shots/crossing.json \
  --sampling ears --profile counts --output crossing.png
```

### How the decisions work

The pilot follows paths without whole-path roulette. At each hit it measures
the work and the squared light of the remaining path. The estimate uses the
visible length of each edge and integrates its squared colour, including
absorption. It blends absolute error with extra weight in darker parts of
the picture. A pair of continuations can share the same specular reflection.
We discount that predictable part when deciding whether to branch.

The CPU makes two updates on the pilot. It groups hits by position, scattering
and direction relative to the view. A cell learns two rates per unit of
incident power. Roulette uses the square root of the ratio of second moment
to work. Splitting uses conditional variance and includes the cost to replay
the path to the split. The model charges the branching overhead to tracing
each primary and child. The shared prefix is drawn once, and drawing uses
the same cost per segment in every mode. Both rates include a factor from total
work and estimated variance. The fitter starts with full continuation and
keeps the lowest estimated work times variance across both updates and a
roulette-only search if any candidate splits. Full continuation can still
use the pilot's record counts to size batches. The model approximates GPU
costs, residual noise after stratification and overlap between pieces. It only decides how
to spend work. A pilot with no usable signal leaves weighted sampling intact.

For drawing, a twelfth scrambled Sobol coordinate gives each primary a uniform
lifetime. Before splitting, a surviving path has a lifetime uniform below its
current expected multiplicity `p`, initially one. Reducing the limit to `q < p` keeps a
fraction `q / p`, with a lower limit of 1/256. A split into `k` children
raises the limit to `k p`. Child `i` adds `i p` to the parent's lifetime.
The family covers the whole interval in expectation, once per tick, with
the same distribution of future scattering choices in each stratum. Each
piece is drawn with the reciprocal of its current multiplicity. For example,
one survivor in four that splits three ways gives each child weight 4/3.
The common prefix is drawn once. A primary can branch once into two to
eight children. The GPU queues one record per branching primary. Extra
children replay the prefix without drawing it.

At the split each child rotates the remaining random coordinates by a
different multiple of one over the family size. At a smooth half-silvered
mirror, for example, a pair always sends one ray each way. Lifetimes use
integer ticks so even a value beside the wrap boundary puts exactly one
child in each stratum. On a shared suffix with expected count `a` given
the split, the number surviving rounds `a` up or down. Its variance is
`f (1 - f)` for the fractional part `f`. The cost model uses this
correction for shared light and estimates how long paths agree from the
pilot's scattering probabilities. After paths diverge the model remains
an approximation.

The pilot estimates the initial batch size and space needed for segments.
It includes the variance of whole suffixes surviving together. Counting
all siblings as surviving together gives a conservative sizing estimate
after a split. Without a pilot the first submission reserves for full paths.
All samplers update the estimate from the average number of records per
primary in accepted batches of this frame and reuse it on the next frame.
That hint changes only the work submitted together. Path inspection always
reserves for full paths.

An independent limit allows at most 64 million path steps in a submission.
When splitting, reserve at least half the traversal budget for replay.
The GPU checks the actual queue against the remaining budget at full depth
before any child starts. If it would exceed the limit, skip the replay,
discard that submission and reserve for the maximum family size until the
next fit. This bounds traversal even when the scene changes and all the rays
outlive the pilot. Time per step still depends on scene complexity and the GPU.
The tracer counts every segment even if it runs out of space to store them.
In that case the GPU dispatches no deposits. On readback the renderer retries
with more space, or uses guaranteed batch sizes for the rest of the frame
if the count exceeded the buffer budget. Only accepted batches advance
the ray sequence, contribute light or count toward the reported number of children.

## What carries over between frames

Python's `anim.render` calls the animation callback for every selected
frame. It keeps one session and compares each shot with an owned snapshot
of the last successful animation frame. In-place edits are visible.

| Change | Work for the next frame |
| --- | --- |
| Look only, deterministic seed | Apply the look to the previous light |
| Trace intensity, `denoise` or the same change of scale to all lights | Reuse paths if their sampling distribution stays identical. Refresh glowing interiors. |
| A different view, canvas or seed | Trace new rays with the uploaded geometry. Redraw interiors when necessary. |
| Lamps or sky | Refresh lighting and interiors, keeping geometry and contacts. A plan can reuse unaffected layers. |
| Shapes, their placement or materials | Prepare the scene again |

A lit sky encloses the view, so moving the camera with a sky also refreshes
lighting. Trace intensity affects the light seen in glowing bodies and
neon. With a decorrelated seed, a different frame number requires new paths.

A plan retains a layer only while its placement, spectrum, ray count and
other tracing inputs stay identical. Checks use the resolved view, including
automatic framing. Intensity is applied when combining layers, so a lamp
can brighten or dim without retracing it. Cached images share a 512 MiB
budget, allowing 16 bytes per pixel per layer. When space is tight the
renderer keeps the largest allocations first. Cache misses change the
work and leave the image reproducible.

`RenderResult.total_rays` counts rays represented in the image, including a
plan's zero-weight allocations. With all lights off it is zero.
`traced_rays` counts how many of those were new on this call. Replaying a
look costs zero rays. These counts exclude probes and repeated attempts
to accumulate the same rays after overflow.

Use `RenderSession.render_animation_frame(shot, frame)` for the same
behavior in a custom loop. `render_shot` prepares the scene and traces on
every call. Both can keep the [ray index](OUTLINES.md#finding-candidate-pieces)
when the packed geometry is unchanged.
