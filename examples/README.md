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
  Auto-smoothed thick-arc shading, explicit sharp cap joins, and selective
  end-cap beveling.
- [twin_prisms_scene_patch.py](python/twin_prisms_scene_patch.py)
  Load, patch, and animate an authored shot.
- [three_spheres_center_zoom.py](python/three_spheres_center_zoom.py)
  Camera-only animation on a saved authored shot.

Run examples from the repo root:

```bash
python examples/python/beam_chamber_starter.py
python examples/python/iris_ring_starter.py --hq
python examples/python/thick_arc_demo.py
python examples/python/twin_prisms_scene_patch.py --frame 0
python examples/python/three_spheres_center_zoom.py --fast
```

Shared example flags:

- `--hq` - render the HQ preset instead of preview
- `--frame N` - render a still instead of a movie
- `--output PATH` - override the default output path
- `--save-json PATH` - write the shot of that frame as JSON instead of rendering
- `--fast` - half-float buffers, for previews. With `--quads` they lose light
  as rays pile up, so do not judge exposure on them
- `--quads` - draw rays as blended quads instead of accumulating them in line
  space, the default: several times slower on anything but very short
  renders, and a little blurrier (`docs/LINE_SPACE.md`)

## Polygon Join Notes

- `thick_arc_demo.py` shows the current builder behavior: `smooth_angle`
  drives polygon `auto` smoothing, the flat cap joins are authored `sharp`, and
  end-cap beveling remains separate geometric rounding.
- Explicit per-vertex polygon join overrides are authored with
  `Polygon(..., join_modes=[...])`; see
  [docs/AUTHORED.md](../docs/AUTHORED.md) for concrete
  Python and JSON examples.
- The conceptual distinction between `auto`, `sharp`, `smooth`, and geometric
  rounding is documented in
  [docs/OUTLINE_JOIN_SEMANTICS.md](../docs/OUTLINE_JOIN_SEMANTICS.md).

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
