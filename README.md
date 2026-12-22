# lpt2d

`lpt2d` is a physically accurate 2D spectral light path tracer built for
procedural animation. The repo combines a C++ renderer, a Python authoring
surface, strict JSON shot interchange, and a GUI for exploration.

## Current Baseline

- authored shot JSON is strict `version: 12`
- the loader also accepts `version: 11` wavelength-range lights and saves them back as v12 spectra
- Python and CLI rendering both go through the C++ `RenderSession`
- committed scenes use named material libraries plus `material_id` bindings
- every shape but a circle and an ellipse is traced as one kind of outline: straight pieces and conic
  arcs that share their end points exactly, with sharp, rounded or smooth polygon corners
  ([docs/OUTLINES.md](docs/OUTLINES.md))
- the canonical example pack lives in [`examples/python/`](examples/python)

## How A Frame Is Made

Three stages, each with one job:

1. **Trace** (`src/shaders/trace.comp`). Rays are followed from the lights
   through the scene: reflection, refraction with dispersion, absorption,
   scattering. This is the path tracer, and there is only one. Its output is a
   list of straight pieces of ray paths, each with a colour.
2. **Draw**. Those pieces are added up into an image of light. There are two
   ways to do it, and both draw the same pieces: *line space* (the default:
   faster and sharper, `docs/LINE_SPACE.md`) and *quads* (one blended
   rectangle per piece; `--quads`). Neither changes what light does, only how
   lines become pixels.
3. **Display** (`src/shaders/postprocess.frag`). The look is applied: exposure,
   tone mapping, colour.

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

# Same render drawing blended quads instead of line-space accumulation
# (several times slower on long renders; see docs/LINE_SPACE.md)
./build/lpt2d-cli --scene scenes/prism.json --output render.png --quads

# Also save the light before the look is applied, as a linear float image
./build/lpt2d-cli --scene scenes/prism.json --output render.png --hdr render.pfm

# Save a resolved shot without rendering
./build/lpt2d-cli --scene prism --save-shot /tmp/prism.json

# Canonical Python example
python examples/python/beam_chamber_starter.py --frame 0
```

The GUI edits a shot and shows its frame: the shot's camera on its canvas,
traced a step at a time up to the shot's ray count, with the same tracer,
line-space accumulation and look as the CLI. Shapes are outlined as they are
traced. Export PNG writes the bytes the CLI writes for the saved shot. F1
lists the shortcuts.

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
- [docs/OUTLINES.md](docs/OUTLINES.md)
  Sharp, smooth and rounded polygon joins.
- [docs/LINE_SPACE.md](docs/LINE_SPACE.md)
  How traced rays become pixels, how exact it is, and what it costs.
- [docs/SEED_MODE.md](docs/SEED_MODE.md)
  Shared seed semantics across Python, CLI, GUI, and renderer.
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
