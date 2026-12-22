# Authored Format

This repo treats authored shot JSON as a strict `version: 13` format.

## Policy

- Python and C++ writers always emit authored JSON as `version: 13`, and
  loaders accept nothing else.
- A loader refuses what it does not understand: an unknown key, a missing
  one, a number outside its range (an index below 1, a share outside 0 to 1,
  a negative intensity). It does not correct a file silently.
- Numbers are written with the fewest digits that read back as the same
  float.
- Format changes land as explicit repo-wide migrations across scenes, tests,
  examples, and docs.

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

## Materials

A material is one of five kinds, named by `type`. Each kind has only the
fields that mean something for it:

| `type` | What it does to a ray | Fields |
|---|---|---|
| `glass` | Reflects and refracts by Fresnel's and Snell's laws; fills the inside of its shapes (see Media). | `ior`, `dispersion`, `absorption`, `color`, `roughness` |
| `mirror` | Reflects the share `reflectance` and absorbs the rest. | `reflectance`, `color`, `roughness` |
| `splitter` | Reflects the share `reflectance`; the rest goes through unbent. A half-silvered mirror. | `reflectance`, `color`, `roughness` |
| `diffuse` | Scatters the share `reflectance` every way (Lambert) and absorbs the rest. | `reflectance`, `color` |
| `absorber` | Stops all light. | |

Every kind also has `emission` and `fill`.

- `ior` is the refractive index, at least 1. `dispersion` is Cauchy's B in
  nm²: the index at a wavelength is `ior + dispersion / wavelength²`. Crown
  glass is about 4 000, a dense flint 13 000; the committed scenes use up to
  30 000 for show.
- `absorption` is per unit of distance inside the glass: over `1 / absorption`
  light falls to 1/e, and white light has also taken on `color`. At each
  wavelength the coefficient is `absorption * (1 - ln(color))`, so white glass
  only dims and coloured glass both dims and tints. With no absorption the
  colour of a glass has no effect.
- `color` is linear sRGB, each channel from 0 to 1. It is realised as the
  smooth reflectance spectrum that looks that colour (Jakob and Hanika); a
  grey is exactly flat and white is exactly 1. On a mirror, a splitter and a
  diffuse surface it tints what is reflected or scattered.
- `roughness`, from 0 to 1, spreads light about its exact direction. The
  direction is turned by a random angle, most likely none and at most
  `pi * roughness` after a reflection and half that after a refraction (a
  triangular distribution), and kept on its side of the surface. At 1 the
  light is scattered every way, as by a diffuse surface.
- `emission` is light the surface of the shape sends out, per unit of length,
  in the material's colour (`GLOSSARY.md`).
- `fill` paints the inside of closed shapes (`FILL_SEMANTICS.md`).

```json
"materials": {
  "flint":   {"type": "glass", "ior": 1.62, "dispersion": 13000.0, "absorption": 0.2,
              "color": [1.0, 1.0, 1.0], "roughness": 0.0, "emission": 0.0, "fill": 0.0},
  "silver":  {"type": "mirror", "reflectance": 0.97, "color": [1.0, 1.0, 1.0],
              "roughness": 0.0, "emission": 0.0, "fill": 0.0},
  "pellicle": {"type": "splitter", "reflectance": 0.5, "color": [1.0, 1.0, 1.0],
               "roughness": 0.0, "emission": 0.0, "fill": 0.0},
  "paper":   {"type": "diffuse", "reflectance": 0.8, "color": [1.0, 1.0, 1.0],
              "emission": 0.0, "fill": 0.0},
  "stop":    {"type": "absorber", "emission": 0.0, "fill": 0.0}
}
```

In Python: `glass()`, `mirror()`, `splitter()`, `diffuse()`, `absorber()` and
`emissive()` in `anim`, each taking `color` as a name, three numbers or
nothing for white.

## Light Spectra

A light's `spectrum` is one of three kinds:

- `{"type": "range", "wavelength_min": 550.0, "wavelength_max": 700.0}`
  emits evenly between two wavelengths, within 380 to 780 nm. The same
  wavelength twice is a laser.
- `{"type": "color", "color": [1.0, 0.4, 0.0]}` is white light through a
  filter of that colour (linear sRGB): the smooth spectrum that looks that
  colour, over the whole visible range.
- `{"type": "blackbody", "temperature": 2800.0}` is what a body at that many
  kelvin radiates (Planck's law), from 500 to 40 000 K: a candle is 1 900, a
  filament 2 800, the sun 5 800.

In Python: `LightSpectrum.range(lo, hi)`, `LightSpectrum.colored(color)` and
`LightSpectrum.blackbody(kelvin)`.

A light's `intensity` is the power it emits when its spectrum is a range or a
black body, whatever the range or the temperature: a narrow band is not a
dimmer light, though the eye is less sensitive to some wavelengths than
others. A colour is a filter in front of a white light of that intensity, so a
darker colour is a dimmer light.

## Projector

A projector is a beam from an aperture: `position`, `direction`,
`source_radius` (half the aperture's width; 0 is a point), `spread` (the full
angle of the beam, 0 for a collimated one, up to 2 pi), `source` (`line`: rays
start along the aperture; `ball`: around a circle of that radius) and
`softness`. The beam is even in the middle and fades to nothing as a raised
cosine over the share `softness` of the way from its axis to its edge: 0 is a
hard edge, 1 a bell. Its rays are placed by that profile, each carrying the
same, so a soft beam costs no more rays than a hard one.

In a group, a projector's beam is transformed by its two edges: an even scale
leaves its angle as it is, an uneven one opens or closes it.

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

A smooth corner is replaced by a curve that touches both of its edges and
takes as much of each as the corner at its other end leaves free: all of it up
to a sharp corner, up to the arc of a rounded one, half when that corner is
smooth too. All of this is geometry: rays, fill, perimeter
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

`builders.thick_arc(...)` builds such a polygon: its curved sides are smooth
corners placed so that the curve between them is the circle exactly, and the
corners of its two flat caps are sharp or rounded.
`builders.biconvex_lens(...)`, `plano_convex_lens(...)` and
`hemispherical_lens(...)` build a lens the same way: one closed polygon whose
convex faces are exact circular arcs.

## Media

A `glass` material fills a region: one closed shape, or the
open shapes of that material in one group taken together (two arcs making a
lens). What follows from that is the same for every ray:

- The medium at a point is that of the smallest region around it. Glass
  inside water is glass; where two different glasses partly overlap, the
  smaller shape's glass fills the overlap, and the larger shape's edge inside
  it is no surface.
- Where shapes of one material overlap there is no surface at all.
- A light may sit anywhere, across a surface too: each ray starts in the
  medium of the point it starts at.
- Open shapes that do not close have no inside to start in; a ray is in their
  medium only between crossing them once and crossing them again.
- Media nest as deep as shapes do; a scene can hold 1024 separate bodies of
  them.

## Surface Alignment

The same authored concepts should mean the same thing in:

- Python `Shot` and `Scene`
- C++ `Shot` and `Scene`
- GUI save and load
- CLI load and save
- built-in JSON scenes

Frame-specific render choices such as the runtime `frame` stay outside
the authored document. They are render context, not saved shot state.
