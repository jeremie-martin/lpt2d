# Fill Semantics

The fill of a closed shape is a faint light of its own: even over its inside,
in the colour of what it is made of (`material_id`, whatever its surface), and
in that of its emission if it glows. It is drawn as flat triangles into a
texture and added to the traced light at display. It is not traced: it lights
nothing else, and `read_light()` does not hold it.

## A fill is light

`Material.fill` is in the unit of light (`GLOSSARY.md`), and is exposed as
light is. The look applies white balance to `(light + fill) * 2^exposure`
before glow and the rest of the display steps. A stop more exposure brightens a body and what is around it alike, and a
fill brighter than white glows and goes to white as light does.

A white material with `fill` 0.25 at an exposure of -2.5 is a dark grey. A look
that is 1.5 stops brighter wants about a third of the fill for the same grey.

## A body that glows

A closed shape whose material has `emission` shows the light of its own surface
inside, with nothing to set by hand: `pi * emission`, in the colour of its
`emission_spectrum`, added to its fill.

A surface of emission e sends e / 2 per radian in every direction outwards.
Right beside it that light comes from half of all directions: `pi e / 2`
(`tests/test_light_sources.py`). A point inside a body that glows has the same
brightness on every side, so twice that. A lamp alone in the dark is
therefore a stop brighter than the light that touches its flat or round sides,
at any emission, exposure and size. Where its own light comes back to it, in the
hollow of a bend or between bright walls, what is around it comes nearer to
`pi e`; other lamps can make the air brighter than the body.

It is part of the light: `trace.intensity` multiplies it as it does the rays, and
it is added to theirs, and to that of bodies it overlaps, before the sum is
brought into the colours a display can show. A blue line over a green one shows
as both together do. `read_light()` and `--hdr` are what was traced and leave it
out. Of a block of glass the material inside
says what the inside shows: a `surface_id` that glows lights the scene and is not
seen in the glass.

`fill` adds the material's own `color` on top: a white material with a fill, in
warm light, has a hotter and whiter core than what it sends out. For a core
narrower than the body, lay a thinner shape along the same line, with a fill
and no emission: `tube(line, 0.03, "core")` in `tube(line, 0.08, "neon")`.

A glowing body of glass shows the same light over whatever is seen through it.
An open shape has no inside and shows only the light it sends out. Bodies that
overlap add up, as fills do.

Exposure can change after drawing. Both the four samples of a pixel and
their average use 32-bit floats when even one sample of a faint body or
the sum of overlapping bodies could fall outside the normal range of
16-bit floats. Neon also uses the larger buffers for the sum of many faint
contributions. Otherwise the renderer keeps the smaller buffers.

## The image of a neon

The renderer adds the white line and halo of a [neon](AUTHORED.md#neon)
where it adds body glow, before gamut mapping, exposure and the look.
`trace.intensity` scales both this image and the rays. Only the rays appear
in `read_light()`, `--hdr` and a lamp's measured share.

Each point of the line contributes to the image over two discs. At distance
`r` from an element of length `ds`, write `B(r,a) = max(1 - (r/a)^2, 0)^3`.
Multiply both contributions below by `glow * ds`.

- White gives `6 * 35/(32a) * B(r,a)` with `a = 0.4 * 128/(35 pi) * width`.
  Across a long straight line this integrates to
  `6 * max(1 - (d/a)^2, 0)^(7/2)` at perpendicular distance `d`.
- The halo gives `0.55 * h/pi * B(r,reach) / (r^2 + h^2)`, where `h` is
  half the smaller of width and reach. Between those scales it falls roughly
  as `h/d`. For the tint, divide linear RGB by its largest channel and
  raise each channel to 1.8. Black contributes no halo. A spectrum given
  by wavelengths or temperature uses its colour brought into gamut.

The shader integrates both kernels in closed form along each chord, clipping
to each disc. A shared end splits an integral exactly. Nearby turns and
crossings add, and there is no switch between nearest pieces inside a bend.
Curves are divided until the deviation from a chord is small compared with
the filtered radii. In pixels the core radius becomes `(a^4 + 2.8^4)^(1/4)`,
and the halo uses `hypot(h, 1.25)` and `hypot(reach, 2.8)`. Each broadened
kernel is scaled by the ratio of its original area integral to its filtered
one. Even a line narrower than a pixel keeps its total light
(`tests/test_neon.py`).

## Shape support

Every closed shape is filled: a circle, an ellipse, a closed path with
whatever corners. What is filled is the outline that is traced
([OUTLINES.md](OUTLINES.md)), with 4x multisampling at its edge. Open shapes
have no inside.

No outline is cut into triangles. A fan of triangles from one of its points
counts, in a stencil and sample by sample, the turns the outline makes about
each sample; the fill goes where that count is not 0, once. The count is a
whole number, so a pixel inside holds the fill exactly and a pixel outside
nothing, whatever the shape and however many sides it has
(`tests/test_fill.py`). An outline that crosses itself is filled wherever it
turns about a point at all.

## Material interaction

`Material.fill` multiplies the material's `color` (linear sRGB): a white
material with `fill` 0.1 adds 0.1 to every channel, before exposure. Fill does
not participate in ray tracing: no refraction, no secondary bounces from filled
interiors. What a glowing shape sends out leaves from its outline and is the
same whatever its fill.
