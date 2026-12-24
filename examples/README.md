# Examples

This directory is the canonical public example pack for the repo.

The goal is a small, workflow-first set of examples that show how the project
is meant to be used now.

## Canonical Pack

- [beam_chamber_starter.py](python/beam_chamber_starter.py)
  Procedural-from-scratch authoring.
- [iris_ring_starter.py](python/iris_ring_starter.py)
  Composition: a ring of prisms from builders and groups, under a coloured
  projector.
- [thick_arc_demo.py](python/thick_arc_demo.py)
  A curved mirror as one closed path: smooth corners that are exact arcs, sharp
  cap corners and one rounded cap.
- [twin_prisms_scene_patch.py](python/twin_prisms_scene_patch.py)
  Load, patch, and animate an authored shot.
- [three_spheres_center_zoom.py](python/three_spheres_center_zoom.py)
  Camera-only animation on a saved authored shot.
- [dusk_pebbles.py](python/dusk_pebbles.py)
  Soft bodies under a sky: frosted pebbles, a warm lamp that goes over them.
- [amber_drop.py](python/amber_drop.py)
  One body of clear glass and the caustic it throws as a lamp goes round it.
- [prism_spectrum.py](python/prism_spectrum.py)
  A thin beam of white light through a prism near least deviation.
- [lighthouse.py](python/lighthouse.py)
  A turning beam; each frosted body it meets lights up.
- [snow_lamp.py](python/snow_lamp.py)
  A lamp carried along ground that takes its light in: one smooth outline.

What these five rest on is in [docs/PICTURES.md](../docs/PICTURES.md).

Run examples from the repo root:

```bash
python examples/python/beam_chamber_starter.py
python examples/python/iris_ring_starter.py --hq
python examples/python/thick_arc_demo.py
python examples/python/twin_prisms_scene_patch.py --frame 0
python examples/python/three_spheres_center_zoom.py
```

Shared example flags:

- `--hq` - render the HQ preset instead of preview
- `--frame N` - render a still instead of a movie
- `--output PATH` - override the default output path
- `--save-json PATH` - write the shot of that frame as JSON instead of rendering

## Corners

`thick_arc_demo.py` shows a path with smooth corners (its curved sides,
exact circular arcs), sharp ones and a rounded one. What each means, and how
shapes are traced, is in [docs/OUTLINES.md](../docs/OUTLINES.md);
a vertex is `(x, y)`, `(x, y, radius)` or `(x, y, "smooth")`.

## Practical Heuristics

- Mirror-box plus projector setups are still the most reliable starting point
  for optics-heavy examples.
- Keep camera bounds, enclosure bounds, and canvas aspect ratio aligned to
  avoid accidental letterboxing and misleading framing.

## Relationship To Other Surfaces

- Built-in JSON shots in [`scenes/`](../scenes) are the
  scenes the GUI and CLI open by name.
- Render outputs belong under [`renders/`](../renders) or
  local scratch space, not in the example pack itself.
