# Fill Semantics

Interior fill for closed shapes. Rasterized as flat-colored
triangles into a separate RGB16F texture, composited additively onto ray-traced light
during post-processing.

## Pipeline position

```
1. color = traced light / normalisation * exposure   (fill is NOT here)
2. color += fill                                     (fill enters as authored)
3. background and ambient
4. highlights / shadows
5. light brighter than display white fades to grey
6. tone mapping, per channel
7. contrast
8. saturation, temperature, hue rotation
9. gamma
10. grain, vignette, opacity, dither
```

Fill bypasses normalisation and exposure. Its brightness is absolute, not
relative to the light in the scene: changing the exposure or adding lights
shifts the balance between fill and traced light without changing the fill.
Everything from step 3 on applies to fill as well.

## Colour shift at high fill

Steps 5 and 6 act on fill as on light. As fill grows, its strongest channel
saturates first and the others catch up, so the colour moves towards white:
a high `fill` looks paler than the colour that was authored. Applying fill
after tone mapping would show the exact colour, but fill and light would then
no longer share a tone curve.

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
material with `fill` 0.1 adds 0.1 to every channel. Fill does not participate
in ray tracing: no emission, no refraction, no secondary bounces from filled
interiors.
