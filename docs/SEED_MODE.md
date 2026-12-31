# Seed Mode

`seed_mode` is an authored trace setting:

- `deterministic` (the default): every frame uses the same random numbers, so
  noise stands still and an animation does not flicker.
- `decorrelated`: the seed is derived from the frame number, so noise differs
  from frame to frame, and frame `N` is the same each time it is rendered.

There is one seed per frame, and the rays of a frame are numbered through all
its batches (`src/core/renderer.cpp`, `trace_seed`). Nothing depends on wall
clock time or on what a session rendered before.

It is saved in the shot, under `trace`, because it changes what the shot looks
like over time: the GUI, the CLI and Python must agree on it. The frame number
is not saved. It is render context: Python takes it from the timeline, the CLI
from `--frame`, the GUI from the Shot tab's frame number.

## Sampling method

The renderer chooses how to spend the shot's ray budget. Its sampling method
applies to the entire session, including previews and retries. It does not
change the shot file. Set the same method when reproducing an export. Both
methods follow the seed rules above.

- `standard` is the default. At a surface each ray can be reflected,
  transmitted, scattered or absorbed.
- `weighted` keeps more paths at partially absorbing surfaces and reduces
  their weights. It also stratifies [line-space rounding](LINE_SPACE.md).
  It changes the noise, including at a fixed seed. It uses no pilot renders
  or image filter.

Suppose the first three outcomes occupy a total probability `S`. Weighted
sampling draws on an interval of length `L = max(S, 0.25)`. An event of
width `p` is chosen with probability `p/L`. Its contribution at each
wavelength is multiplied by the surface response at that wavelength times
`L/p`. This preserves the expected energy of each event. For example, a
half-reflecting mirror returns every ray at half weight. The lower bound
on `L` limits the extra work on dark surfaces. The usual roulette on paths
carrying little light still applies.

When inspecting `trace_paths`, compare the energy carried by the returned
segments. A count of paths alone no longer measures reflectance.

## What carries over between frames

Python's `anim.render` calls the animation callback for every selected
frame. It keeps one session and compares each shot with an owned snapshot
of the last successful animation frame. In-place edits are visible.

| Change | Work for the next frame |
| --- | --- |
| Look only, deterministic seed | Apply the look to the previous light |
| Camera or ray settings, including a decorrelated seed | Trace new rays with the uploaded scene. Redraw interiors if the view moved. |
| Lamps, sky, canvas or trace intensity | Refresh lighting and interiors, keeping geometry and contacts |
| Shapes, group placement or materials | Prepare the scene again |

A lit sky encloses the view, so moving the camera with a sky also refreshes
lighting. Trace intensity affects the light seen in glowing bodies and
neon. Decorrelated frames always trace again.

Use `RenderSession.render_animation_frame(shot, frame)` for the same
behavior in a custom loop. `render_shot` prepares the scene and traces on
every call. Both can keep the [ray index](OUTLINES.md#finding-candidate-pieces)
when the packed geometry is unchanged.
