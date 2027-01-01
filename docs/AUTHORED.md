# Authored Format

This repo treats authored shot JSON as a strict `version: 18` format.

## Policy

- Python and C++ writers always emit authored JSON as `version: 18`, and
  loaders accept nothing else.
- A loader refuses what it does not understand: an unknown key, a missing
  one, one given twice, a number outside its range (an index below 1, a share outside 0 to 1,
  a negative intensity). It does not correct a file silently.
- Numbers are written with the fewest digits that read back as the same
  float.
- Format changes land as explicit repo-wide migrations across scenes, tests,
  examples, and docs.

### From version 17 to 18

- Set the shot's `version` to `18`. In its `look` and in each standalone
  preset, add `"style": "film"` and copy the seven neutral finishing fields
  from [Look](#look).
  These are `warmth`, `tint`, `shadows`, `highlights`, `curve`, `shadow_tone`
  and `highlight_tone`. Presets have no version key.
- The light a material sends out is no longer of its `color`. A material of
  version 17 whose `emission` is above 0 and whose `color` is not white has to
  say so to shine as before, or it turns **white**:
  `"emission_spectrum": {"type": "color", "color": [r, g, b]}` with the numbers
  of its `color`. In Python, `emissive(1.0, base)` becomes
  `emissive(1.0, base, color=...)`.
- An `absorber` has a `color`, that of its `fill`: `[1.0, 1.0, 1.0]` for the
  white it was.
- The inside of a closed shape that glows shows its light: a `fill` that stood
  in for that can go.

## Committed Scene Conventions

Committed files in [`scenes/`](../scenes) follow one
normalized authored model:

- every persisted shape, light, and group has a stable non-empty authored `id`
- committed ids do not use legacy generated names such as `root_*`
- scenes define a top-level `materials` library
- every shape binds to that library through `material_id`
- authored JSON keeps explicit `camera`, `canvas`, `look`, `trace`,
  `materials`, `shapes`, `lights`, and `groups` blocks
- `look`, `trace`, and material objects store their full canonical field sets; the
  `emission_spectrum` of a material is written only where it is not even white
- authored `trace` includes `seed_mode`; `denoise` is written only where it is `true`
  ([DENOISER.md](DENOISER.md))

## Materials

A material is one of five kinds, named by `type`. Each kind has only the
fields that mean something for it:

| `type` | What it does to a ray | Fields |
|---|---|---|
| `glass` | Reflects and refracts by Fresnel's and Snell's laws; fills the inside of its shapes (see Media). | `ior` and `dispersion`, or `glass`; `absorption`, `color`, `roughness` |
| `mirror` | Reflects the share `reflectance` and absorbs the rest. | `reflectance`, `color`, `roughness` |
| `splitter` | Reflects the share `reflectance`; the rest goes through, bent only where the index changes: not at all unless it is the surface of a glass. A half-silvered mirror. | `reflectance`, `color`, `roughness` |
| `diffuse` | Scatters the share `reflectance` every way (Lambert) and absorbs the rest. | `reflectance`, `color` |
| `absorber` | Stops all light. `color` is that of its `fill`. | `color` |

Every kind also has `emission` and `fill`.

- A glass is known by the two numbers every table of glasses gives. `ior` is
  its refractive index for yellow light (587.6 nm, the d line), at least 1.
  `dispersion` is how much higher the index is for blue (486.1 nm) than for
  red (656.3 nm): crown glass is 0.008, a dense flint 0.03, diamond 0.026;
  the committed scenes use up to 0.057 for show. Between and beyond those
  wavelengths the index follows Cauchy's A + B / wavelength² through them.
- Or it is a real glass, by name: `"glass": "N-BK7"` in place of the two
  numbers. Its index at every wavelength is then its maker's formula
  (Sellmeier), which a dense flint leaves the two-number line by as much as
  0.01 towards the violet. The names: `N-BK7`, `N-BAK4`, `F2`, `SF10`,
  `N-SF11`, `fused silica`, `fluorite`, `sapphire`, `diamond`,
  `cubic zirconia`, `moissanite`, `water`, `acrylic`, `polycarbonate`
  (`src/core/glass.cpp`).
- `absorption` is per unit of distance inside the glass: over `1 / absorption`
  light falls to 1/e, and white light has also taken on `color`. At each
  wavelength the coefficient is `absorption * (1 - ln(color))`, so white glass
  only dims and coloured glass both dims and tints. With no absorption the
  colour of a glass has no effect.
- `color` is linear sRGB, each channel from 0 to 1. It is realised as the
  smooth reflectance spectrum that looks that colour (Jakob and Hanika); a
  grey is exactly flat and white is exactly 1. On a mirror, a splitter and a
  diffuse surface it tints what is reflected or scattered.
- `roughness`, from 0 to 1, makes the surface of a glass, a mirror or a
  splitter one of facets too small to see, each as smooth as the material at
  0, whose slopes follow the GGX distribution of that width (its `alpha`).
  A ray goes from facet to facet until it leaves (Heitz et al. 2016), so a
  rough mirror of reflectance 1 returns all its light, and what goes from a
  to b is what goes from b to a. Half of a beam that meets a rough mirror
  head on leaves within `2 * atan(roughness / sqrt(3))` of the mirror
  direction. Roughness belongs to a surface: where a glass meets more of the
  same glass there is none, and a splitter lets through unturned what it does
  not reflect.
- `emission` is light the surface of the shape sends out, per unit of length
  (`GLOSSARY.md`). Its `emission_spectrum` is any a light can have; left out,
  it is even and white. It has nothing to do with `color`, which is what the
  material does to light that falls on it: a white tube can shine red, and a
  wall can glow in one colour and reflect in another. The inside of a closed
  shape that glows shows as bright as its surface (`FILL_SEMANTICS.md`).
- `fill` adds light evenly over the inside of closed shapes (`FILL_SEMANTICS.md`).

```json
"materials": {
  "flint":   {"type": "glass", "ior": 1.62, "dispersion": 0.017, "absorption": 0.2,
              "color": [1.0, 1.0, 1.0], "roughness": 0.0, "emission": 0.0, "fill": 0.0},
  "crown":   {"type": "glass", "glass": "N-BK7", "absorption": 0.0,
              "color": [1.0, 1.0, 1.0], "roughness": 0.0, "emission": 0.0, "fill": 0.0},
  "silver":  {"type": "mirror", "reflectance": 0.97, "color": [1.0, 1.0, 1.0],
              "roughness": 0.0, "emission": 0.0, "fill": 0.0},
  "pellicle": {"type": "splitter", "reflectance": 0.5, "color": [1.0, 1.0, 1.0],
               "roughness": 0.0, "emission": 0.0, "fill": 0.0},
  "paper":   {"type": "diffuse", "reflectance": 0.8, "color": [1.0, 1.0, 1.0],
              "emission": 0.0, "fill": 0.0},
  "stop":    {"type": "absorber", "color": [1.0, 1.0, 1.0], "emission": 0.0, "fill": 0.0}
}
```

In Python: `glass()`, `mirror()`, `splitter()`, `diffuse()`, `absorber()` and
`emissive()` in `anim`, each taking `color` as a name, three numbers or
nothing for white. `emissive(emission, base, color=...)` is the base made to
glow in that colour, or in any `spectrum=LightSpectrum.lamp("neon")`. The base
keeps its own colour for what it reflects and gives none of it to the light:
`emissive(1.0, diffuse(0.8, color="red"))` is a red wall that shines **white**,
and `emissive(1.0, diffuse(0.8, color="red"), color="red")` one that shines red. `glass(1.62, dispersion=0.017)` is a glass of its own,
`glass("N-BK7")` a real one; `glasses()` lists the names and
`material.index(nm)` is the index at a wavelength.

## Look

How light becomes a picture. Light is what `RenderSession.read_light()`
returns, per ray traced and per unit of lamp intensity, so a look means the
same at any ray count and image size.

```json
"look": {"style": "film", "exposure": -2.5, "depth": 0.04, "color": 1.2, "white": 2.2, "white_softness": 3.0,
         "glow": 0.0, "glow_spread": 0.3, "background": [0.0, 0.0, 0.0], "opacity": 1.0,
         "warmth": 0.0, "tint": 0.0, "shadows": 0.0, "highlights": 0.0,
         "curve": [0.25, 0.5, 0.75], "shadow_tone": [0.0, 0.0], "highlight_tone": [0.0, 0.0]}
```

All fields above are required in version 18, including in standalone look
presets. For an earlier version 18 file missing `style`, add `"style": "film"`
inside the look to keep its pixels. If the seven finishing fields are also
missing, copy the last two lines above. Standalone presets contain just the
object inside `look`. See [Display](GLOSSARY.md#display-look) for the controls.

- `style` is one of `"film"` (default), `"agx"`, `"aces2"` and `"neutral"`.
  Change it with `shot.look.style = "aces2"` in Python or `--style aces2` on
  the CLI. Only Film uses `white` and `white_softness`. Other styles preserve
  both settings so switching back restores the picture.
- Every number must be finite. Exposure is in stops. `white` and `white_softness`
  must be positive. `depth`, `color` and `glow` must be nonnegative.
- `glow_spread`, `opacity` and each channel of `background` run from 0 to 1.
- `warmth` and `tint` run from −1 to 1, `shadows` from −2 to 2, `highlights`
  from −3 to 3.
- `curve` holds three output brightnesses in strictly increasing order, each
  strictly between 0 and 1.
- `shadow_tone` and `highlight_tone` are each a pair `[x, y]` in the unit disc
  (x² + y² ≤ 1). Right is red, up is towards yellow-green, left is cyan.

Python uses the same names. For example, to keep the shot's exposure and
bring out detail in a beam, use
`shot.look = shot.look.with_overrides(highlights=-1.5, shadow_tone=(-0.2, -0.3))`.
The corresponding CLI flags are `--highlights -1.5 --shadow-tone -0.2,-0.3`.
The loader, writer and renderer reject invalid looks.

## Light Spectra

A light's `spectrum` is one of four kinds:

- `{"type": "range", "wavelength_min": 550.0, "wavelength_max": 700.0}`
  emits evenly between two wavelengths, within 380 to 780 nm. The same
  wavelength twice is a laser.
- `{"type": "color", "color": [1.0, 0.4, 0.0]}` is white light through a
  filter of that colour (linear sRGB): the smooth spectrum that looks that
  colour, over the whole visible range.
- `{"type": "blackbody", "temperature": 2800.0}` is what a body at that many
  kelvin radiates (Planck's law), from 500 to 40 000 K: a candle is 1 900, a
  filament 2 800, the sun 5 800.
- `{"type": "lines", "lines": [[589.0, 0.0, 2.0], [589.6, 0.0, 1.0]]}` is
  light about a few wavelengths, as a gas discharge, a laser or a diode
  emits. Each line is its wavelength in nm, how wide it is at half its
  height (0 for a sharp line; otherwise a bell), and its share of the
  light relative to the other lines'. From 1 to 16 lines.

In Python: `LightSpectrum.range(lo, hi)`, `LightSpectrum.colored(color)`,
`LightSpectrum.blackbody(kelvin)` and `LightSpectrum.of_lines(lines)`.

`LightSpectrum.lamp(name)` is the spectrum of a real lamp (`lamps()` lists
them, and the GUI's spectrum panel offers them): `candle`, `tungsten`,
`halogen`, `sun` and `daylight` are black bodies; `sodium`, `mercury`,
`hydrogen`, `helium` and `neon` the lines of those gases; `white LED`,
`warm LED` and `fluorescent` a few bells; `HeNe laser`, `green laser`,
`argon laser`, `blue laser`, `violet laser` and `red laser` one or two lines.
A lamp is not a kind of spectrum: what is saved is the spectrum it gave.

A light's `intensity` is the power it emits (per unit length for neon) when its spectrum is a range, a
black body or lines, whatever the range, the temperature or the lines: a narrow band is not a
dimmer light, though the eye is less sensitive to some wavelengths than
others. A colour is a filter in front of a white light of that intensity, so a
darker colour is a dimmer light.

## Neon

A `NeonLight` is a line that shines in every direction. Add it to `lights`
in a scene or a group. For a white centre and a pink halo, try

```python
from anim import Scene, neon

sign = neon([(-0.8, 0), (0, 0.7, "smooth"), (0.8, 0)], (1, 0.04, 0.22), id="sign")
scene = Scene(lights=[sign])
```

This saves as

```json
{"id": "sign", "type": "neon",
 "vertices": [[-0.8, 0], [0, 0.7, "smooth"], [0.8, 0]], "closed": false,
 "width": 0.022, "intensity": 0.4, "glow": 2.5, "reach": 0.45,
 "spectrum": {"type": "color", "color": [1, 0.04, 0.22]}}
```

All fields are required in JSON. The numbers above are the Python defaults.

- `vertices` and `closed` follow [Path](OUTLINES.md), including rounded and
  smooth corners. The line needs positive length. It has no material,
  surface or inside. Rays pass straight through, even across a closed ring.
  The builder also accepts `smooth=True` or `corner_radius=...` for plain points.
- `intensity` is power per world unit of the centre line. Doubling its length
  doubles the power. For a thin emissive tube of emission *e*, start with
  `intensity=2*e` for its two long sides and `glow=pi*e`.
- `glow` scales the visible white line and coloured halo together. Set
  `intensity=0` for a sign that leaves the room dark, or `glow=0` for just the
  traced light. Both numbers must be nonnegative. Film glow (`look.glow`)
  spreads highlights later and applies to the entire frame.
- `width` is the nominal line width. The white centre is about 40% of that
  wide at half brightness. The halo ends at distance `reach` from the line.
  Both distances are positive and in world units. A group stretches the
  curve itself and multiplies both distances by the geometric mean of its
  absolute scale factors. Bounds follow the centre line.
- Give the builder a colour name, linear RGB or `spectrum=...` (default white).
  `LightSpectrum.lamp("neon")` supplies the lines of neon gas to any lamp.

Each length element `ds` sends `intensity * ds / (2 pi)` per radian.
Uniform headings keep the tangent as bright as any other direction, so
there are no dark wedges beyond an end or steps where the line turns.
In empty space a white bar of length `2a` gives
`intensity * asinh(a/d) / pi` at distance `d` on its perpendicular bisector.
The tracer chooses pieces by length and samples the actual conic arcs,
using a cubic approximation to invert arc length on short intervals.
See [The image of a neon](FILL_SEMANTICS.md#the-image-of-a-neon) for what
the lamp adds on film.

## Sky

A scene stands in a `sky`: light the same from every side, as in a room
evenly lit.

```json
"sky": {"intensity": 0.1, "spectrum": {"type": "blackbody", "temperature": 9000.0}}
```

- `intensity` is the light it gives a point of empty space, in the unit an
  image is read in (a lamp of 1 gives 1 / (2 pi r)). 0 is no sky.
- `spectrum` is one of a light's.

It has no place and casts no beam, so it is how a picture is given a floor of
light without the marks a lamp leaves:

- what gives back all the light it takes is not seen under it. A perfect
  mirror, whatever its shape, leaves the light as it was: every direction it
  hides it replaces with one that carries as much;
- glass shows as the light it holds: its index times the sky's where light
  reaches it from every side, less near a rim that light from outside cannot
  follow;
- what takes light in has a soft dark about it. At a distance `d` from the
  middle of a black disc of radius `R` the sky is hidden over `2 asin(R / d)`
  of the whole turn.

A broad lamp from one side is another thing. It leaves, at every corner and at
every end of a thin shape, lines where the light changes that all meet at that
point, and a rounded corner of glass is a small lens under it. These are the
light's own and not the renderer's; a sky has none of them.

In Python, `scene.sky = Sky(0.1, LightSpectrum.blackbody(9000.0))`. The sky
comes in through a circle around every shape and the frame; a shape far from
the frame makes that circle large and the frame's share of the rays small.

## Projector

A projector is a beam from an aperture: `position`, `direction`,
`source_radius` (half the aperture's width; 0 is a point), `spread` (the full
angle of the beam, 0 for a collimated one, up to 2 pi), `source` (`line`: rays
start along the aperture; `ball`: around a circle of that radius) and
`softness`. The beam is even in the middle and fades to nothing as a raised
cosine over the share `softness` of the way from its axis to its edge: 0 is a
hard edge, 1 a bell. Its rays are placed by that profile, each carrying the
same, so a soft beam costs no more rays than a hard one.

In a group, a shape is traced as the group's transform makes it, exactly, an
uneven scale included (see [OUTLINES.md](OUTLINES.md)). A group's scale is
never 0. A projector's beam is transformed by its two edges: an even scale
leaves its angle as it is, an uneven one opens or closes it.

## Paths

`Path` is the shape for anything made of joined lines: `vertices`, and
`closed` (false: a line with two ends; true: an outline that returns to its
first vertex and, with three vertices or more, has an inside).

A vertex is written `[x, y]` for a sharp corner, `[x, y, radius]` for one cut
by a circular arc of that radius, or `[x, y, "smooth"]` for one the outline
curves past; after the corner it can name the surface of the edge that sets out
from it (see Surfaces). The two ends of an open path are always sharp. What each corner
is exactly is in [OUTLINES.md](OUTLINES.md); all of it is geometry: rays,
fill, perimeter and emission follow the same outline.

Python:

```python
from anim import Path, Scene, mirror

scene = Scene(
    materials={"steel": mirror(1.0)},
    shapes=[
        Path(
            id="blade",
            vertices=[(-0.8, -0.2), (-0.8, 0.2), (0.7, 0.2, 0.02), (1.0, 0.0, "smooth"), (0.7, -0.2)],
            closed=True,
            material_id="steel",
        )
    ],
)
```

JSON:

```json
{
  "id": "blade",
  "type": "path",
  "vertices": [[-0.8, -0.2], [-0.8, 0.2], [0.7, 0.2, 0.02], [1.0, 0.0, "smooth"], [0.7, -0.2]],
  "closed": true,
  "material_id": "steel"
}
```

A builder of one shape returns that shape, a builder of several (`mirror_box`,
`double_slit`, `grating`, ...) a list. The builders make paths: `polygon(vertices, ...)` and `polyline(vertices,
...)` take `corner_radius=` or `smooth=True` for every vertex that does not
carry its own corner; `curve(points)` is the smooth curve past its points;
`rectangle`, `regular_polygon`, `prism`, `thick_segment` and `waveguide` (one
band along a line) are polygons. `arc_vertices(center, radius, angle_start, sweep)` gives the vertices of an
exact circular arc, to join with others into a closed shape with a round side.
`thick_arc(...)` is a path whose curved
sides are smooth vertices placed so that the curve between them is the circle
exactly; `biconvex_lens(...)`, `plano_convex_lens(...)` and
`hemispherical_lens(...)` build a lens the same way, with convex faces that
are exact circular arcs. `tube(line, thickness, ...)` is a bar of constant
thickness along points or along any shape's own line, with round ends; along a
closed line it is a ring ([OUTLINES.md](OUTLINES.md), "Bars Along A Line").

A shape's own numbers are checked on load and on save: a radius or a
semi-axis must be positive, a path needs 2 vertices (3 when closed).

## Surfaces

What a closed shape of glass is made of and what its surface does can be two
materials. `material_id` is the body: the medium inside, and the fill.
`surface_id`, on a circle, an ellipse or a closed path, is what a ray meets at
the outline, and what shines from it. Left out, the surface is the material's
own.

```json
{"id": "ball", "type": "circle", "center": [0.0, 0.0], "radius": 0.3,
 "material_id": "amber", "surface_id": "half silver"}
```

An edge of a path can have a surface of its own in place of the path's. The
vertex it sets out from names it, after its corner; a sharp corner is then
written as a radius of 0. This block has a mirrored top:

```json
{"id": "block", "type": "path", "closed": true, "material_id": "frosted",
 "vertices": [[-0.6, -0.2, 0.08], [-0.6, 0.2, 0.08, "silver"], [0.6, 0.2, 0.08], [0.6, -0.2, 0.08]]}
```

- A **mirror**, a **diffuse** surface and an **absorber** hide what is behind
  them: they do from inside the glass what they do from outside, and nothing
  goes through. Nothing is reflected by the glass's index either, however
  slanting the ray.
- A **splitter** reflects its share. The rest goes through, bent by Snell's
  law, where the glass alone could let it through; past the critical angle all
  of it is reflected.
- Of a **glass** only the roughness counts: the media on the two sides give the
  indices. So a clear block can have one frosted side, and a frosted or a
  mirrored one a clear side (name the body's own material).
- On a corner that is cut by a curve, rounded or smooth, between edges of
  different surfaces, the one gives way gradually to the other along the curve
  ([OUTLINES.md](OUTLINES.md)). At a sharp corner the one ends where the other
  starts.
- Where a shape's edge lies inside another body a surface that is not glass is
  there all the same: a mirror on the larger of two overlapping bodies reflects
  within the smaller too. Only a surface of glass disappears there.
- Where two bodies touch there is one surface between them, and one that nothing
  goes through comes before the others ([OUTLINES.md](OUTLINES.md), "Where
  Bodies Touch").
- On an open shape, or on one that is not glass, a surface is refused.

In Python, `Circle(..., surface_id="silver")`, a vertex
`(x, y, 0.08, "silver")`, and `rectangle(..., corner_radius=0.08,
top="silver")` for the sides of a block (`top`, `right`, `bottom`, `left`).

## Media

A `glass` material fills what a closed shape encloses: a circle, an ellipse or
a closed path. On an open shape (a segment, an arc, an open path) it would
bound nothing, and such a scene is refused. What follows is the same for
every ray:

- The medium at a point is that of the smallest shape around it. Glass
  inside water is glass; where two different glasses partly overlap, the
  smaller shape's glass fills the overlap, and the larger shape's edge inside
  it is no surface, unless it has been given another than its own.
- Where shapes of one material overlap there is no surface at all, with the same
  exception.
- A glass of index 1 that takes no light in is empty space, and inside another
  glass a hollow.
- Bodies that touch are in contact, with no air between them.
- A light may sit anywhere, across a surface too: each ray starts in the
  medium of the point it starts at.
- Media nest as deep as shapes do; a scene can hold 1024 separate bodies of
  them.

## Editing A Scene In Python

A scene is held as Python holds things: `shapes`, `lights` and `groups` (and a
group's own) are Python lists and `materials` a dict, of objects Python owns.

```python
scene.shapes.append(Circle(id="ball", radius=0.2, material_id="glass"))
scene.materials["glass"] = glass("N-BK7")
scene.materials["glass"].absorption = 0.5
ball = scene.require_shape("ball")
ball.radius = 0.3                       # the ball in the scene
path.vertices[0] = (0.0, 0.5, "smooth")
```

A shape, light, group or material taken from a scene is that object for as
long as it is held, whatever the scene's lists do meanwhile. A list or a dict
given to a scene is copied; what is in it is not, so a shape put in two scenes
is one shape, changed in both. `scene.clone()`, `copy.copy` and
`copy.deepcopy` give a scene that shares nothing.

The lists take anything, as lists do. What does not belong is named when the
scene is used (rendered, saved, checked): `shapes[3] is a str, not a shape`.
`_lpt2d.scene_fault(scene)` says what a session would refuse to render, `''`
when nothing.

## Surface Alignment

The same authored concepts should mean the same thing in:

- Python `Shot` and `Scene`
- C++ `Shot` and `Scene`
- GUI save and load
- CLI load and save
- built-in JSON scenes

Frame-specific render choices such as the runtime `frame` stay outside
the authored document. They are render context, not saved shot state.
