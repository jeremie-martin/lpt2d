# lpt2d

`lpt2d` is a physically accurate 2D spectral light path tracer built for
procedural animation. The repo combines a C++ renderer, a Python authoring
surface, strict JSON shot interchange, and a GUI for exploration.

## Current Baseline

- authored shot JSON is strict `version: 12`
- the loader temporarily accepts `version: 11` wavelength-range lights and saves them back as v12 spectra
- Python and CLI rendering both go through the C++ `RenderSession`
- committed scenes use named material libraries plus `material_id` bindings
- polygons support per-vertex join intent (`join_modes`) plus per-vertex bevel radii
- the canonical example pack lives in [`examples/python/`](/home/holo/prog/lpt2d/examples/python)

## How A Frame Is Made

Three stages, each with one job:

1. **Trace** (`src/shaders/trace.comp`). Rays are followed from the lights
   through the scene: reflection, refraction with dispersion, absorption,
   scattering. This is the path tracer, and there is only one. Its output is a
   list of straight pieces of ray paths, each with a colour.
2. **Draw**. Those pieces are added up into an image of light. There are two
   ways to do it, and both draw the same pieces: *line space* (the default:
   faster and sharper, `docs/LINE_SPACE.md`) and *quads* (one blended
   rectangle per piece; `--quads`, and what the GUI preview uses). Neither
   changes what light does, only how lines become pixels.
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

# Authoritative renderer evaluation
python -m evaluation
```

`python -m evaluation` is the central render-speed and render-fidelity
validation command. It builds the project, runs the explicit evaluation scene
corpus, scores performance with a baseline-normalized geometric mean across
benchmark cases, reports grep-friendly summary keys, and writes a detailed
JSON report.

## Test

```bash
python -m pytest tests -q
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
- `evaluation/` - fidelity comparison and timing measurement
- `tests/` - workflow, physics, and regression tests
- `docs/` - compact project documentation
- `renders/` - curated outputs and render notes

## Key Docs

- [docs/README.md](/home/holo/prog/lpt2d/docs/README.md)
  Documentation index.
- [docs/AUTHORED.md](/home/holo/prog/lpt2d/docs/AUTHORED.md)
  Authored JSON policy and committed scene conventions.
- [docs/GLOSSARY.md](/home/holo/prog/lpt2d/docs/GLOSSARY.md)
  Canonical terminology across C++, Python, JSON, GUI, and shaders.
- [docs/OUTLINE_JOIN_SEMANTICS.md](/home/holo/prog/lpt2d/docs/OUTLINE_JOIN_SEMANTICS.md)
  Reference model for hard, smooth, and rounded boundary joins.
- [docs/SEED_MODE.md](/home/holo/prog/lpt2d/docs/SEED_MODE.md)
  Shared seed semantics across Python, CLI, GUI, and renderer.
- [examples/README.md](/home/holo/prog/lpt2d/examples/README.md)
  Canonical examples and how to run them.
- [evaluation/](/home/holo/prog/lpt2d/evaluation/)
  Fidelity comparison and timing measurement.
- [IDEAS.md](/home/holo/prog/lpt2d/IDEAS.md)
  Centralized unscheduled ideas and follow-up work.
- [CLAUDE.md](/home/holo/prog/lpt2d/CLAUDE.md)
  Repo guide for coding agents and contributors working in-tree.
- [OPTIMIZATION_LOG.md](/home/holo/prog/lpt2d/OPTIMIZATION_LOG.md)
  Accepted performance work and rejected experiments.

## Design Priorities

- Physical accuracy is non-negotiable.
- Python is the primary authored surface.
- Python, JSON, CLI, and GUI should tell the same story about a shot.
- Render-based tests and benchmarks matter more than vague confidence.
- Simplicity matters more than elaborate abstraction.
