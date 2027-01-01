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
- [pebble_room.py](python/pebble_room.py)
  Frosted pebbles in a room of earth colours; a lamp goes over them.
- [jade_drop.py](python/jade_drop.py)
  One body of green glass and the caustic it throws, in a pale room.
- [shafts.py](python/shafts.py)
  A lamp passes behind a wall with gaps; shafts swing through a dark chamber.
- [lighthouse.py](python/lighthouse.py)
  Two coloured beams turn opposite ways; each frosted body they meet lights up.
- [prism_spectrum.py](python/prism_spectrum.py)
  A thin white beam through a prism; its colours fall on a white floor.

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
- `--output PATH` - where to write; by default the directory it is run from, under the
  example's name
- `--save-json PATH` - write the shot of that frame as JSON instead of rendering
- `--sampling standard|weighted|ears` - choose a sampler for rendering. Weighted
  is the default. The sampler is a render setting and is absent from exported JSON.

To compare [EARS](../docs/SEED_MODE.md#path-continuation-with-ears) with
weighted sampling as the light moves across Pebble Room, try frame 105.

```bash
python examples/python/pebble_room.py --hq --frame 105 --sampling weighted --output weighted.png
python examples/python/pebble_room.py --hq --frame 105 --sampling ears --output ears.png
```

For a movie, omit `--frame` and use an `.mp4` output. The examples fit the
EARS plan on frame zero even for a still so you can reproduce a frame from
a longer run. Each frame traces the scene at its own time.

Those two PNGs use the same number of primary rays. A faster render can
be noisier. To see how many rays fit into roughly the same time and check
the result against independent references, measure three consecutive frames
with the benchmark tool. Use a release build with the Python extension.

```bash
mkdir -p build/pebble
for frame in 0 104 105 106; do
    python examples/python/pebble_room.py --hq --frame "$frame" --save-json "build/pebble/f$frame.json"
done
python tools/bench_quality.py build --width 1920 --height 1080 \
    --clip build/pebble/f{104,105,106}.json --calibrate-on build/pebble/f0.json \
    --baseline-sampling weighted --sampling ears --match-time 16000000 \
    --reference-rays 128000000 --out build/pebble/time.json
```

Replace `--match-time` with `--rays` and change the output filename to
measure the same ray budget on both sides. The matched ray count depends
on the GPU, driver and scene.

## Corners

`thick_arc_demo.py` shows a path with smooth corners (its curved sides,
exact circular arcs), sharp ones and a rounded one. What each means, and how
shapes are traced, is in [docs/OUTLINES.md](../docs/OUTLINES.md);
a vertex is `(x, y)`, `(x, y, radius)` or `(x, y, "smooth")`, and after the corner
can name the surface of its edge: `(x, y, 0.08, "silver")`.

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
