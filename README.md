# lpt2d

`lpt2d` is a physically accurate 2D spectral light path tracer built for
procedural animation. The repo combines a C++ renderer, a Python authoring
surface, strict JSON shot interchange, and a GUI for exploration.

## Current Baseline

- authored shot JSON is strict `version: 18`: materials are glass, mirror, splitter, diffuse or absorber,
  with a colour, a glass by its index and dispersion or a real one by name; lights and materials that
  glow emit a wavelength range, a colour, a black body or spectral lines, as real lamps do; a scene stands in a `sky`, light the same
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
3. **Display** (`src/shaders/postprocess.frag`). The look is applied: exposure,
   glow, one curve from dark to white, colour.

The tracer is checked on its own against optics formulas
(`tests/test_optics.py`), and the two ways of drawing against the same rays
drawn at four times the resolution (`tests/test_light_transport.py`).

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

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

# Print what the frame's time went to
./build/lpt2d-cli --scene scenes/prism.json --output render.png --profile times

# Save a resolved shot without rendering
./build/lpt2d-cli --scene prism --save-shot /tmp/prism.json

# Canonical Python example
python examples/python/beam_chamber_starter.py --frame 0
```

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
- Look presets are whole looks kept as files in `looks/`. The Look tab lists
  them, tries each on the image as the pointer passes over it, and saves the
  current look as a new one.
- "Measure light shares" (Scene tab) shows how much of the light in the frame
  each light gives.
- Shapes are outlined as they are traced. Export PNG writes the bytes the CLI
  writes for the saved shot, whatever the viewport is looking at. F1 lists the
  shortcuts.

### Working with several versions

Choose **Shots** (`Ctrl+O`) to browse the open file's folder. With a new shot
you start in the built-in scenes. Type or paste a folder or file path, filter
by file name, or click a picture to open it. Pictures are quick renders of
the files on disk. Only visible tiles request a render, one at a time while
the browser is open. The last 96 stay in memory until the app closes.

**Save New Version** (`Ctrl+Alt+S`) saves beside the open shot and switches
to the new file, keeping undo history. For example, if the folder contains
`two_blocks.json` and `two_blocks_v002.json`, either one gives you
`two_blocks_v003.json`. The shot's internal name stays the same. These
are ordinary shot files. Creating a version uses a hard link to give the
finished file a new name without overwriting another save. If the folder
doesn't support hard links, use **Save As** (`Ctrl+Shift+S`) to pick a name
or another folder. A shot without a file asks for one first. `Ctrl+S`
updates the current file.

The menu bar shows the current filename and a `*` for unsaved edits.
**Copy Path** (`Ctrl+Shift+C`) copies its absolute path. Before switching
shots or quitting with edits, you can save, save a new version, discard
the edits or cancel.

To compare, **Hold Image** (`Ctrl+H`), open another version, then press
the backtick key to switch back and forth. The held image keeps its
original label. The current file is still the one you edit and save.

## Test

```bash
python -m pytest tests -q
./build/lpt2d-core-tests      # C++: core, and the GUI's logic without a window
```

Optional C++ analysis targets:

```bash
cmake --build build --target static-analysis-cppcheck
cmake --build build --target static-analysis-iwyu
```

## Repository Layout

- `src/` - C++ core, CLI, GUI, shaders, and Python bindings
- `anim/` - Python authoring and rendering library
- `examples/` - canonical public example pack
- `scenes/` - built-in authored shots
- `looks/` - look presets: looks on their own, as JSON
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
