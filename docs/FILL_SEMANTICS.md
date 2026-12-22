# Fill Semantics

Interior fill for closed shapes (circle, polygon, ellipse). Rasterized as flat-colored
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

- Circle, polygon, ellipse: fully supported (CPU triangulation, 4x MSAA).
- Segment, arc, bezier, path (closed or not): ignored.
- Polygon fill boundary uses 8 arc samples per rounded corner (hardcoded).

## Material interaction

`Material.fill` is a float intensity multiplier. Fill color comes from the material's
spectral coefficients, normalized so the brightest RGB channel = 1.0, then scaled by
`fill`. Fill does not participate in ray tracing — no emission, no refraction, no
secondary bounces from filled interiors.
