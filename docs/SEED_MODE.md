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

## What carries over between frames

Python's `anim.render` calls the animation callback for every selected
frame. It keeps one session and compares each shot with an owned snapshot
of the last successful animation frame. In-place edits are visible.

| Change | Work for the next frame |
| --- | --- |
| Look only, deterministic seed | Apply the look to the previous light |
| Camera or ray settings, including a decorrelated seed | Trace new rays with the uploaded scene. Redraw interiors if the view moved. |
| Lamps, sky, canvas, trace intensity or `denoise` | Refresh lighting and interiors, keeping geometry and contacts |
| Shapes, group placement or materials | Prepare the scene again |

A lit sky encloses the view, so moving the camera with a sky also refreshes
lighting. Trace intensity affects the light seen in glowing bodies and
neon. Decorrelated frames always trace again.

Use `RenderSession.render_animation_frame(shot, frame)` for the same
behavior in a custom loop. `render_shot` prepares the scene and traces on
every call. Both can keep the [ray index](OUTLINES.md#finding-candidate-pieces)
when the packed geometry is unchanged.
