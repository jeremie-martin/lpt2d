# lpt2d

`lpt2d` is a physically accurate 2D spectral light path tracer built for
procedural animation. The repo combines a C++ renderer, a Python authoring
surface, strict JSON shot interchange, and a GUI for exploration.

## Current Baseline

- authored shot JSON is strict `version: 18`: materials are glass, mirror, splitter, diffuse or absorber,
  with a colour, a glass by its index and dispersion or a real one by name; a block of glass can have
  another surface than its own, all round or edge by edge; lights and materials that glow emit a wavelength
  range, a colour, a black body or spectral lines, as real lamps do; a scene stands in a `sky`, light the same
  from every side ([docs/AUTHORED.md](docs/AUTHORED.md))
- Python and CLI rendering both go through the C++ `RenderSession`
- committed scenes use named material libraries plus `material_id` bindings
- every shape but a circle and an ellipse is traced as one kind of outline: straight pieces and conic
  arcs that share their end points exactly; a path, open or closed, has sharp, rounded or smooth corners
  ([docs/OUTLINES.md](docs/OUTLINES.md))
- the canonical example pack lives in [`examples/python/`](examples/python)

## How A Frame Is Made

Three stages, each with one job:

1. **Trace** (`src/shaders/trace.comp`). Rays are followed from the lights
   through the scene: reflection, refraction with dispersion, absorption,
   scattering. This is the path tracer, and there is only one. Its output is a
   list of straight pieces of ray paths, each with a colour.
2. **Draw**. Those pieces are added up into an image of light, in *line
   space* (`docs/LINE_SPACE.md`). This changes nothing of what light does,
   only how lines become pixels, and is checked against the exact image of
   the same pieces.
3. **Display** (`src/shaders/postprocess.frag`). The look balances and exposes
   light, spreads glow and adjusts shadows and highlights. After the film
   response, it shapes brightness and grades colour for the screen.

With `trace.denoise` the image of light is denoised between 2 and 3
([docs/DENOISER.md](docs/DENOISER.md)).

The tracer is checked on its own against optics formulas
(`tests/test_optics.py`), and the two ways of drawing against the same rays
drawn at four times the resolution (`tests/test_light_transport.py`).

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

The CLI, GUI and Python share a lossless RGB PNG encoder. It uses zlib and
compresses strips of rows in parallel. Install the zlib development package
before configuring the build.

For the Python package and examples:

```bash
uv pip install -e .
```

This builds:

- `build/lpt2d` - interactive GUI
- `build/lpt2d-cli` - headless renderer
- `build/liblpt2d-core.a` - core static library
- `_lpt2d` - Python extension module installed by the editable package build

## Run

```bash
# GUI
./build/lpt2d --scene diamond

# CLI render
./build/lpt2d-cli --scene scenes/prism.json --output render.png

# Also save the light before the look is applied, as a linear float image
./build/lpt2d-cli --scene scenes/prism.json --output render.png --hdr render.pfm

# Few rays, denoised: about what ten times as many give
./build/lpt2d-cli --scene scenes/prism.json --output render.png --rays 500000 --denoise

# Print what the frame's time went to
./build/lpt2d-cli --scene scenes/prism.json --output render.png --profile times

# Save a resolved shot without rendering
./build/lpt2d-cli --scene prism --save-shot /tmp/prism.json

# Canonical Python example
python examples/python/beam_chamber_starter.py --frame 0
```

For scenes where surfaces absorb some of the light, try
`--sampling weighted` in the GUI or CLI, or pass `sampling="weighted"`
to `anim.render`, `render_frame`, `render_still` or `RenderSession`.
This can reduce noise per ray. Paths can also run longer, so compare
[quality at equal time](benchmarks/round/README.md#sampling-quality).
The [sampling method](docs/SEED_MODE.md#sampling-method) applies to that
session. Opening a shot without the option uses the standard sampler.

For a display noise target, `anim.estimate_rays(shot, rgb_noise=2)` uses two
probes to [estimate a ray budget](docs/SEED_MODE.md#estimating-a-ray-budget).
It leaves the shot unchanged. Inspect the prediction before using the budget.

For Python animations with changing lights on a fixed set, try a
[sampling plan](docs/SEED_MODE.md#sampling-plans). Measure it once with
`plan = anim.plan_sampling(representative_shot)` and pass `sampling=plan`
to both the animation and any individual frames you render separately.
An intensity change can then cost zero new rays. Moving a lamp only
requires new paths for its layer when the view and geometry stay fixed.

The experimental [EARS sampler](docs/SEED_MODE.md#path-continuation-with-ears)
learns where to stop or split a path. Try `sampling="ears"` in
`anim.render`, `render_frame` or `render_still` to fit once on frame zero.
To fit on another frame or reuse a plan across calls, pass
`sampling=anim.plan_ears(representative_shot)`. For a CLI still, use
`--sampling ears` to fit on that shot. The [Python examples](examples/README.md)
accept the same flag. Keep standard for a predictable baseline. Try weighted
for lower error at a fixed ray count. In a long session, EARS can save
enough time to trace more rays. A fresh session can be slower. Check
[time and error](OPTIMIZATION_LOG.md#learning-which-paths-to-continue)
at your intended size and budget.

The GUI edits a shot. Its viewport opens on the frame view: the shot's camera
on its canvas, traced a step at a time up to the shot's ray count, with the
same tracer, line-space accumulation and look as the CLI, in the pixels an
export has. Panning or zooming makes it a free view: a camera of its own that
renders what it looks at, at the window's size, with the frame drawn over it
and what the frame leaves out dimmed. The light and the look are the frame's
there too (the same rays, and a glow as large as in the frame), so what is seen
inside the frame is what is exported. `0`
goes back to the frame, and back again to where the free view was.

- Tools are down the left side: select, erase (click an object or drag across
  several; a stroke is one undo step), measure, and one per kind of shape and
  light. `A` opens the list of things to add at the pointer, a right click the
  menu of what can be done there.
- Open **Look** with `3`. Hover over a **Film style** to try it at the same
  exposure. Film is the original response. Try AgX for pastel highlights,
  ACES 2 for rich colour or PBR Neutral for clean, bright hues. Choosing a
  style changes just that setting. Use `Look(style="agx")` in Python or
  `--style agx` on the CLI. Older version 18 files need
  [`"style": "film"`](docs/AUTHORED.md#look) in their look.
- For bright beams try pulling **Highlights** left, then lift **Shadows**. Drag a dot on the brightness curve up or down, or
  drag out from the centre of a colour wheel. Hold Shift for fine motion on
  the curve or wheels. Double-click a control to reset it. Ctrl-click a slider
  to type a value. See [Finishing a picture](docs/PICTURES.md#finishing-a-picture).
- Look presets are whole looks kept as files in `looks/`. The Look tab lists
  them and saves the current look as a new one. Hover to preview a preset
  or film style. Press Esc to stop previewing or click to apply it in one
  undo step. Saving over a preset asks for confirmation.
- The Lamps tab lists all that gives light: lights, materials that glow, the
  sky. Each has its brightness in stops, its colour, and a solo that shows its
  light alone in the preview. "Who lights the frame?" measures each source's
  share of traced light before the look. The measurement leaves out fill,
  body glow and the visible line and halo of a [neon](docs/AUTHORED.md#neon).
- The **Neon** tool draws a lamp along a line, straight or curved, or a ring.
  **Intensity** is how much it lights the room, **Glow** how bright the line
  and its halo look, **Reach** how far the halo goes.
- Hover an object in the picture to find its name and materials in **Scene**
  or its source in **Lamps**. Hover a row to outline what it represents,
  even with outlines off (`V`). Clicking in the picture brings the matching
  rows into view. Hovering leaves the lists in place.
- Click a **Materials** row to inspect it, see who uses it and make it the
  material for new shapes. **Select 4 shapes**, for example, selects all
  four users. If they are outside the frame, press `F` to see them and `0`
  to return. Drag a material row onto a shape to give it that material.
  Esc cancels the drag. A drop changes just that shape in one undo step.
- Select a shape to edit its material in **Properties**. Shift-click more
  shapes and choose a material from **Apply to … shapes** to change their
  bodies together. Coatings and edge materials stay in place. Click a
  material name below the picker to edit its fields. `N` and `Shift+N`
  cycle each selected shape, including group members, through compatible
  body materials.
  **Separate** gives the selection its own copy wherever it uses that
  material. **More** holds emission and fill, plus Duplicate and Delete
  when inspecting a library row. Press Esc to return to the sky controls.
- Click a glowing material in **Lamps** to select the objects using it.
  A coating overridden on every edge still counts as a use in Materials.
  It appears in Lamps only if it shines somewhere.
- Press `1` for Scene, `2` for Lamps, `3` for Look and `4` for Shot. The
  Picture section below the tabs shows live lightness and hue histograms.
  `F1` lists the shortcuts.
- Shapes are outlined as they are traced. **Export PNG** (`Ctrl+E`) writes
  the same frame as the CLI, even in free view or with a lamp soloed.

### Opening, saving and comparing shots

Choose **Shots** (`Ctrl+O`) to browse the current folder in pictures. A new
shot starts in **Built-in shots**. Filter by filename and click a picture,
or enter a folder, file path or built-in name. The pictures show the files
on disk. The browser renders visible shots one at a time and caches the last
96 pictures.

**Save** (`Ctrl+S`) asks for a personal file for a new or built-in shot.
**Save As** (`Ctrl+Shift+S`) lets you choose a different file. The browser
expands `~` and adds a missing `.json` or `.png` extension. The editor asks
before replacing a file and protects built-in shots even if you type their
paths. If a render or save fails, your edits stay open. You can still save
a shot that exceeds the renderer's limits.

Shots, presets and exports are written beside their destination and published
only after writing succeeds. Choose a direct file path for PNGs and presets.
The editor refuses to replace symbolic links for either. If the destination
changes while the frame renders, export again to confirm replacement.

**Save New Version** (`Ctrl+Alt+S`) saves beside the current file and switches
to the new version, keeping the shot name and undo history. If the folder
contains `study.json` and `study_v002.json`, either gives you
`study_v003.json`. A built-in shot gets its numbered version in your home
folder. An untitled shot asks for a base name.

Once a shot has versions, the strip below the picture shows the original
and numbered files in order. Click one to open it or **+** to save a new
version. The current file is outlined in blue. An asterisk marks edits on
its tile and in the menu bar. **View → Version Strip** remembers whether
to show the strip. **Copy Path** (`Ctrl+Shift+C`) copies the open file's
absolute path.

Before switching shots or quitting with changes, press Enter to **Save New
Version**, or choose **Save**, **Discard** or **Cancel**. Saving continues
the original action once the file is written.

Right-click a tile and choose **Compare with This**, or use **Compare**
in the menu bar to pick a version, **Last Saved** or **Another Shot**.
**Last Saved** uses the shot as you opened or last saved it. **Another Shot**
reads the file from disk, even if you choose the open file. The reference
renders in the background at preview size
with its own ray count and look. The green label names the reference and
the blue one names the current shot. Edits and saves apply to the current shot.

- Drag the divider to wipe between pictures, or choose **Side by side**.
- Zoom with the wheel and drag to pan both pictures. `0` resets zoom, pan
  and the divider while keeping the chosen layout.
- Hold the backtick key to see the reference alone. Release to return.
- Press Esc or click **End Compare** to go back to editing the picture.

The tile menu also offers **Rename**. Changing the base name moves the file
out of that set of versions. Where the desktop provides `gio trash`, **Move
to Trash** asks for confirmation and moves a closed file to the desktop
trash. Built-in shots and symbolic links are protected.

## Test

```bash
python -m pytest tests -q
./build/lpt2d-core-tests      # C++: core, and the GUI's logic without graphics
./build/lpt2d-gl-tests        # C++: the preview and the GUI, on the GPU
```

Optional C++ analysis targets:

```bash
cmake --build build --target static-analysis-cppcheck
cmake --build build --target static-analysis-iwyu
```

## Renderer benchmarks

[Round](benchmarks/round/README.md) is the regular performance and fidelity
suite. The Python tests replay its 23 shots at small size. For renderer changes,
compare two Release builds on the same GPU, then profile the expensive stages.

```bash
python tools/bench_round.py build/before build --out build/check.json
python tools/bench.py --round core --size 1920x1080 --rays 1000000
```

## Repository Layout

- `src/` - C++ core, CLI, GUI, shaders, and Python bindings
- `anim/` - Python authoring and rendering library
- `examples/` - canonical public example pack
- `scenes/` - built-in authored shots
- `shots/` - finished pictures to open, vary and save new versions of
- `looks/` - look presets: looks on their own, as JSON
- `benchmarks/round/` - frozen shots, motion snapshots and benchmark protocol
- `tests/` - optics, light transport, look, file format and authoring tests
- `docs/` - compact project documentation
- `renders/` - curated outputs and render notes

## Key Docs

- [docs/README.md](docs/README.md)
  Documentation index.
- [docs/AUTHORED.md](docs/AUTHORED.md)
  Authored JSON policy and committed scene conventions.
- [docs/GLOSSARY.md](docs/GLOSSARY.md)
  Canonical terminology across C++, Python, JSON, GUI, and shaders.
- [docs/FRAME_ANALYSIS.md](docs/FRAME_ANALYSIS.md)
  The measures of a picture and of a film, and what each cannot tell.
- [docs/OUTLINES.md](docs/OUTLINES.md)
  What shapes are traced as; paths and their sharp, rounded and smooth corners.
- [docs/LINE_SPACE.md](docs/LINE_SPACE.md)
  How traced rays become pixels, how exact it is, and what it costs.
- [docs/SEED_MODE.md](docs/SEED_MODE.md)
  Shared seed semantics across Python, CLI, GUI, and renderer.
- [docs/PICTURES.md](docs/PICTURES.md)
  What was found when making pictures with it, and how each was checked.
- [examples/README.md](examples/README.md)
  Canonical examples and how to run them.
- [IDEAS.md](IDEAS.md)
  Centralized unscheduled ideas and follow-up work.
- [CLAUDE.md](CLAUDE.md)
  Repo guide for coding agents and contributors working in-tree.
- [OPTIMIZATION_LOG.md](OPTIMIZATION_LOG.md)
  Accepted performance work and rejected experiments.

## Design Priorities

- Physical accuracy is non-negotiable.
- Python is the primary authored surface.
- Python, JSON, CLI, and GUI should tell the same story about a shot.
- Tests on rendered light matter more than vague confidence.
- Simplicity matters more than elaborate abstraction.
