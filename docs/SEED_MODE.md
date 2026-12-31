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

For consecutive deterministic frames, Python's `anim.render` keeps the
last frame's light on the GPU and reapplies the look if the scene, camera,
canvas and trace settings are unchanged. The callback still runs for every
frame. Editing an object in place counts as a change. Decorrelated frames
always trace again.

Use `RenderSession.render_animation_frame(shot, frame)` for the same behavior
in a custom loop. `render_shot` traces on every call. Both methods keep the
[ray index](OUTLINES.md#finding-candidate-pieces) when the packed geometry
is unchanged. For example, a moving lamp requires new rays but can use the
same index. Reuse one session across frames to benefit from this.
