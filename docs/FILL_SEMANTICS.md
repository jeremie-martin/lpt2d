# Fill Semantics

The fill of a closed shape is a faint light of its own: even over its inside,
in the colour of what it is made of (`material_id`, whatever its surface). It
is drawn as flat triangles into a texture and added to the traced light at
display. It is not traced: it lights nothing else,
and `read_light()` does not hold it.

## A fill is light

`Material.fill` is in the unit of light (`GLOSSARY.md`), and is exposed as
light is: `(light + fill) * 2^exposure`, and everything the look does after
that. A stop more exposure brightens a body and what is around it alike, and a
fill brighter than white glows and goes to white as light does.

A white material with `fill` 0.25 at an exposure of -2.5 is a dark grey. A look
that is 1.5 stops brighter wants about a third of the fill for the same grey.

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
material with `fill` 0.1 adds 0.1 to every channel, before exposure. Fill does not participate
in ray tracing: no emission, no refraction, no secondary bounces from filled
interiors.
