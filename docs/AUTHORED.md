# Authored Format

This repo treats authored shot JSON as a strict `version: 12` format.

## Policy

- Python and C++ writers always emit authored JSON as `version: 12`.
- As a temporary migration exception, Python and C++ loaders also accept
  `version: 11` authored shots and upgrade legacy light `wavelength_min` /
  `wavelength_max` fields into v12 `spectrum` objects in memory.
- Versions older than `11` are rejected.
- Format changes should land as explicit repo-wide migrations across scenes,
  tests, examples, and docs.

## Committed Scene Conventions

Committed files in [`scenes/`](../scenes) follow one
normalized authored model:

- every persisted shape, light, and group has a stable non-empty authored `id`
- committed ids do not use legacy generated names such as `root_*`
- scenes define a top-level `materials` library
- every shape binds to that library through `material_id`
- authored JSON keeps explicit `camera`, `canvas`, `look`, `trace`,
  `materials`, `shapes`, `lights`, and `groups` blocks
- `look`, `trace`, and material objects store their full canonical field sets
- authored `trace` includes `seed_mode`

## Light Spectra

Authored v12 lights use a `spectrum` object instead of top-level wavelength
fields:

- `{"type": "range", "wavelength_min": 550.0, "wavelength_max": 700.0}`
  preserves the old uniform wavelength-band behavior exactly.
- `{"type": "color", "linear_rgb": [1.0, 0.4, 0.0], "white_mix": 0.25}`
  fits the same sigmoid spectral model used by material colors, then samples
  real wavelengths across the visible range.

The CLI can convert range spectra to fitted color spectra with:

```bash
./build/lpt2d-cli --scene old.json --convert-light-spectrum range-to-color --save-shot converted.json
```

That conversion preserves the old range's linear RGB vector as closely as the
three-coefficient model allows by scaling the light intensity.

## Polygon Fields

`Polygon` has four corner controls:

- `corner_radius`
  Radius of the circular arc that cuts every corner, inward-pointing ones
  included.
- `corner_radii`
  The same per vertex. When non-empty, it must match `vertices.size()` and
  overrides `corner_radius`.
- `join_modes`
  Per vertex, `auto`, `sharp` or `smooth`. When non-empty, it must match
  `vertices.size()`.
- `smooth_angle`
  An `auto` corner is smooth when its two edges turn by no more than this many
  radians.

A smooth corner is cut from the middle of one edge to the middle of the next
by a curve that touches both. All of this is geometry: rays, fill, perimeter
and emission follow the same outline. See [OUTLINES.md](OUTLINES.md).

## Polygon Examples

Python authoring example:

```python
from anim import Polygon, Scene, mirror

scene = Scene(
    materials={"steel": mirror(1.0)},
    shapes=[
        Polygon(
            id="blade",
            vertices=[
                [-0.8, -0.2],
                [-0.8, 0.2],
                [0.7, 0.2],
                [1.0, 0.0],
                [0.7, -0.2],
            ],
            material_id="steel",
            join_modes=["auto", "sharp", "smooth", "smooth", "auto"],
            corner_radii=[0.0, 0.0, 0.02, 0.0, 0.0],
            smooth_angle=0.9,
        )
    ],
)
```

Authored JSON example:

```json
{
  "id": "blade",
  "type": "polygon",
  "vertices": [[-0.8, -0.2], [-0.8, 0.2], [0.7, 0.2], [1.0, 0.0], [0.7, -0.2]],
  "join_modes": ["auto", "sharp", "smooth", "smooth", "auto"],
  "corner_radii": [0.0, 0.0, 0.02, 0.0, 0.0],
  "smooth_angle": 0.9,
  "material_id": "steel"
}
```

`builders.thick_arc(...)` is a specialized convenience case: when
`smooth_angle > 0`, it keeps the four flat cap joins explicitly `sharp` and
leaves the curved-chain joins in `auto`, so later edits to `smooth_angle`
remain a real threshold rather than a baked smoothing override.

## Surface Alignment

The same authored concepts should mean the same thing in:

- Python `Shot` and `Scene`
- C++ `Shot` and `Scene`
- GUI save and load
- CLI load and save
- built-in JSON scenes

Frame-specific render choices such as the runtime `frame` stay outside
the authored document. They are render context, not saved shot state.
