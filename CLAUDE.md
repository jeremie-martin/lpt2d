# Repo Guide

This file is for Claude Code and other contributors working directly inside the
repository.

## Making Pictures

Before making or judging a picture, read `~/lpt2d-pictures/README.md` if it exists
on this machine: past pictures with what the artist said of each, and how to work.
It is private: copy nothing from it into the repository.

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

Install the Python package and extension module:

```bash
uv pip install -e .
```

Python examples and tests import `_lpt2d` from the editable install, not from
`build/` directly. After C++ or nanobind changes, rebuild and rerun
`uv pip install -e .` before trusting Python behavior.

## Test And Analysis

```bash
python -m pytest tests -q
./build/lpt2d-core-tests   # no graphics needed
./build/lpt2d-gl-tests     # the preview and the window, on the GPU
cmake --build build --target static-analysis-cppcheck
cmake --build build --target static-analysis-iwyu
```

`cppcheck` and IWYU are optional cleanup passes, not part of every build.

`tools/stress.py` is not part of the test suite. It traces random scenes and
checks every piece of every ray against a double-precision model of the
scene: ends on a surface, nothing crossed on the way, each turn by the mirror
law or Snell's law between the media actually there, no light made. Run it
after a change to the tracer or to outlines; a scene that fails is saved under
`.scratch/stress/` and `--explain` prints the offending pieces.

```bash
python tools/stress.py --scenes 10 --seed 1   # several at once, each with other seeds
```

A scene takes some 15 s of one processor core, whatever the graphics card.

Use [Round](benchmarks/round/README.md) for renderer changes. The ordinary Python
suite checks replay. Compare builds with the same compiler. Expect exact RGB
and HDR agreement for speed-only work. For a deliberate change, explain the
intended effect and check it against an independent reference. Use the larger
core run for performance claims.

```bash
python tools/bench_round.py build/before build --out build/check.json
python tools/bench.py --round core --size 1920x1080 --rays 1000000
```

By default `tools/bench.py` times a frame of every built-in scene and says what the time
went to (tracing, depositing into line space, gathering); `--save` and
`--against` compare two runs. Run it before and after a change meant to be
faster, one after the other, with nothing else on the GPU.

```bash
python tools/bench.py --save .scratch/before.json
python tools/bench.py --against .scratch/before.json
python tools/bench.py prism --measures --size 1920x1080 --repeat 30  # the measures of a frame
```

`tools/drive` uses the editor as a person does: the whole program with its loop,
offscreen on the real GPU, with a mouse and a keyboard in Python and widgets found
by their label. `scenarios.py` runs through what one does with it, `Editor` in
`drive.py` is for trying one thing. Not part of the test suite; run it after a
change to the GUI, then read `.scratch/drive/*/log.jsonl` and look at the screenshots.

```bash
cmake --build build --target lpt2d-drive lpt2d-cli
EGL_PLATFORM=surfaceless python tools/drive/scenarios.py files look
```

## Run

```bash
# GUI (0: frame view / free view, F1: shortcuts)
./build/lpt2d --scene diamond

# CLI
./build/lpt2d-cli --scene scenes/prism.json --output render.png

# Also save the light before the look is applied (linear float image)
./build/lpt2d-cli --scene scenes/prism.json --output render.png --hdr render.pfm

# Save a resolved shot without rendering
./build/lpt2d-cli --scene prism --save-shot /tmp/prism.json

# Canonical Python example
python examples/python/beam_chamber_starter.py --frame 0
```

## What A Test Must Do

- Assert something that is false when the code is wrong. Printing, checking
  that an image is not empty or that a value is stored are not tests.
- Measure light on `read_light()` and rays on `trace_paths()`, against a
  formula or a symmetry; compare pixels only where the look is the subject.
- Use the fewest rays that make the bound hold; helpers are in
  `tests/_render.py`.
- `tests/test_optics.py` has the laws one ray obeys, `test_contacts.py` what
  it does where bodies touch, `test_outlines.py` what a path is traced as (no ray
  needed), `test_tubes.py` bars along a line, `test_light_transport.py` and
  `test_line_space.py` how rays are drawn, `test_light_sources.py` the amount
  of light, `test_look.py` the display stage, `test_measures.py` the measures
  of a picture, `test_denoise.py` the denoiser.

`RenderResult.time_ms` is the frame time measured inside the renderer, without
the creation of the session.

## Current Repo Truth

- Authored shot JSON is strict `version: 18`. A material is one of five kinds
  (`MaterialKind`) with a colour in linear sRGB; `gpu_material()` in
  `gpu_scene.cpp` is the only place a kind becomes numbers for the tracer.
- Committed scene JSON uses named materials plus `material_id` bindings.
- A closed shape of glass can have another material as its surface
  (`surface_id`), and an edge of a path one of its own (the fourth entry of the
  vertex it sets out from). `material_id` is the inside: medium and fill. The
  surface is what a ray meets, and what shines. In the tracer a region's word
  holds the first and a primitive's word the second. Round a corner between
  two surfaces a ray takes one or the other by its place (`second_share`).
  The tracer is compiled a second time for scenes that have such a surface
  (`SURFACES`) or bodies that touch, so that the others do not pay for it.
- The tracer is also compiled for the common packed layouts, each when first needed
  (`Renderer::trace_program`): a layout only says how many runs there are. The light
  and pixels must be the same bytes with each. Time both an Intel and an NVIDIA card
  before changing them: what helps one can slow the other (`OPTIMIZATION_LOG.md`).
- `render_animation_frame` keeps the light of the last frame while only the look
  changes and the rays are deterministic; `render_shot` always traces.
- Bodies that touch along a line have one interface there. `find_contacts`
  (`src/core/contacts.*`) cuts the outlines on upload and one piece is traced for
  all, whatever the order of the shapes; `docs/OUTLINES.md` has the rule for
  which surface a ray meets. The tracer compares no distances for it.
- Python and CLI rendering both use the in-process C++ `RenderSession`. The
  GUI renders the same frame in its own context (`Preview`), and its PNG
  export goes through the same submissions (`FrameTrace`): same bytes.
- Paths are traced with the `weighted` sampler unless a session is asked for another
  (`kDefaultSampling` in `renderer.h`, `sampling=` in Python, `--sampling`); the shot does not say
  which. `standard` is the plain method and the check of it: tests of light run both. `ears` needs a
  fit first and gains 0.1 to 0.3 dB at equal time, so it is not the default (`docs/SEED_MODE.md`).
  EARS lives in `src/core/ears.h`, `ears.cpp` (the fit), `ears_gl.cpp` (pilot, upload) and
  `src/shaders/ears.glsl`; `trace.comp` and `renderer.cpp` only hook it in.
- `seed_mode` lives in `Shot.trace`; `frame` is runtime-only render
  context.
- The GUI, CLI, Python API, and JSON format are all expected to preserve the
  same authored shot meaning.
- Light is accumulated in white-normalised CIE XYZ and converted to sRGB at
  display; `RenderSession.read_light()` and `--hdr` return it before the look
  as linear sRGB floats. Measure renders on that, not on 8-bit output. Its
  unit is physical: ray length in the pixel over the pixel's area, per ray and
  per unit of lamp intensity (a lamp of 1 gives 1 / (2 pi r)).
- A saved shot is one the loader accepts: `save_shot_json` refuses a scene
  `validate_scene` refuses. The GUI, the CLI and `Shot.save` name what has no
  id first and never rename an id that is there.
- `Look` holds the display settings. Keep `postprocess.frag` and `finish.h`
  together with `shown()` in `tests/_render.py`, the same formula in NumPy.
  The GUI draws the same cubic segments the shader uses. A glow's sizes are
  shares of the frame's height (`src/core/glow.*`). A material's `fill` is
  exposed like light.
- `trace.denoise` shows the light denoised (`src/core/denoise.*`, `docs/DENOISER.md`); off, a
  frame is the same bytes as without it. `denoise.comp`, `tools/denoiser/model.py` and
  `tests/_denoise.py` are one formula: change them together, then train and export again.
  `read_light()` stays what was traced, `read_light(exposure)` is denoised. Measure with the
  first: what is denoised is a guess.
- A picture is measured only when asked: `session.measure("tone", ...)` for the
  frame last shown, `anim.measure(image, ...)` for any, `measure_film` for a
  film. `measure.comp` is the one implementation and `tests/_measures.py` the
  same formulas in NumPy: change both together. `docs/FRAME_ANALYSIS.md` has
  each definition and what it cannot tell.
- Glass fills what a closed shape encloses (a circle, an ellipse, a closed
  `Path`); on an open shape it is refused. A ray is in the smallest of the
  regions around it, found from what lies ahead of it each time it sets out
  and not carried from one piece of its path to the next (`trace_scene.glsl`,
  "Media"): media nest as deep as shapes do. A scene holds at most 1024
  separate bodies of them.
- What glows (`emission`) shines in its own `emission_spectrum`, not in its
  `color`, also as the surface of a body of glass. A closed shape's inside shows
  `pi * emission` of its `material_id`, whatever its surface, added to the rays'
  light before the gamut (`body_glow`, `docs/FILL_SEMANTICS.md`).
- One closed `Path` can have a hole: an edge gone along twice, there and back,
  is no surface (`PathContours` in `outline.cpp`), and what is left are contours:
  go through `Outline::contours()` or `flatten()`, never from one to the next.
  `tube()` makes its rings so.
- A scene stands in a `sky`: light the same from every side, its intensity the
  light at any point of empty space. It is no `Light`: it has no place or id.
  A perfect mirror is not seen under it (`tests/test_light_sources.py`).
- `scene_fault` says what is wrong with what a scene means and `look_fault` with
  a look; `RenderSession` refuses such a scene or look, and `validate_scene`
  (load and save) adds the ids.
- `RenderSession.trace_paths()` returns the tracer's ray paths undrawn: per
  piece, both ends, the colour at each, how far behind its start the ray
  meets its neighbours (the radius of its wavefront), and the ray's number.
  `tests/test_optics.py` checks them against formulas (Snell, Fresnel, lens
  focal lengths, prism deviation, absorption); a change to the tracer is not
  done until that file passes, and new tracer behaviour gets a check there.

## Architecture

The central authored document is `Shot`:

- `Scene` - shapes, lights, groups, materials
- `Camera2D` - authored framing
- `Canvas` - output size
- `Look` - how light becomes a picture
- `TraceDefaults` - ray-tracing defaults

Main runtime layers:

- `src/core/scene.*` - scene model, transforms, geometry helpers
- `src/core/validation.cpp` - checks for scenes, looks, framing and trace settings
- `src/core/serialize_json.cpp` - strict authored JSON save/load using
  `nlohmann::ordered_json`
- `src/core/session.*` - `RenderSession`, the headless render entry point used
  by Python and CLI
- `src/core/gpu_scene.*` - prepare the tracer's buffers from a scene, its bounds and canvas
- `src/core/renderer.*` - GPU tracing, rasterization, post-process, readback
- `src/core/denoise.*` - the denoiser: a small network that steers a filter
  (`src/shaders/denoise.comp`); its numbers are made by `tools/denoiser/`
- `src/core/measure.*` - the measures of a picture, on the GPU
  (`src/shaders/measure.comp`)
- `src/shaders/trace.comp` - the tracer; its header states what a ray carries
  and how media, spectrum and absorption are handled. Intersection and
  medium queries live in `src/shaders/trace_scene.glsl`. A ray knows the
  primitive it left, so intersections need no distance tolerance
- `src/core/outline.*` - what every shape but a circle and an ellipse is traced
  as: straight pieces and conic arcs sharing end points (`docs/OUTLINES.md`).
  `trace_shape` is a shape as traced where its group puts it; the renderer,
  the fill, scene bounds and the editor's picking all use it
- `src/core/tube.*` - a bar of constant thickness along any line, as a path
- `src/core/linespace.*` - line-space accumulation: how traced segments
  become pixels. Its accuracy is judged against the exact image of the same
  rays, which `exact_light` in `tests/_render.py` computes from
  `trace_paths()` (`tests/test_light_transport.py`, `docs/LINE_SPACE.md`)
- `src/editor/` - the GUI's logic without a window: the
  document and its undo history, picking and handles against traced outlines,
  scene edits, look presets (`looks/`), and `Preview`: the shot's frame
  rendered a step at a time, or a free view of it (the same rays and look seen
  by the viewport's own camera).
  Tested in `tests/cpp/test_editor.cpp` and `tests/cpp/test_preview.cpp`
- `src/app/` - the GUI's window: ImGui tools, panels, viewport, commands
- `src/bindings/` - nanobind bridge for the Python package. `lpt2d_bindings.cpp`
  registers the model and shot I/O (`model.cpp`), picture measures
  (`measures.cpp`) and rendering (`session.cpp`)
- `anim/` - Python authoring: scene types, builders, tracks, rendering to video

## Project Layout

- `examples/` - canonical public example pack
- `scenes/` - built-in authored shots
- `shots/` - finished pictures to open, vary and save new versions of
- `looks/` - look presets for the GUI: one look per file, as a shot's `look` object
- `tests/` - see above; C++ unit tests in `tests/cpp/`
- `docs/` - small stable documentation set
- `renders/` - curated render outputs

## Practical Notes

- Edit GLSL in `src/shaders/`; the build regenerates embedded shader headers.
- Edit scene JSON under `scenes/`; no rebuild is required.
- No `atomicCompSwap` on shared memory in a compute shader: on the Iris Xe it
  makes later `atomicAdd`s on shared memory wrong (`count_tile` in `measure.comp`).
- Use the `parse_...()` functions of `scene.h` (`parse_seed_mode()`, ...) instead of
  duplicating enum parsing logic.
- Keep docs aligned with the code. Delete superseded design notes instead of
  leaving them behind as parallel truth.
