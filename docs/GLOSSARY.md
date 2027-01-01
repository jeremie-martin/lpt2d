# Glossary

Canonical terminology for lpt2d. Every term listed here should be used
consistently across C++, Python, JSON, shaders, GUI, and documentation.

---

## Document Model

| Term | Definition |
|------|-----------|
| **Shot** | The top-level authored document. Contains Scene, Camera2D, Canvas, Look, TraceDefaults, and a name. |
| **Scene** | Content container: shapes, lights, groups, and a named material library. |
| **Camera2D** | Authored camera framing. Optional `bounds`, `center`, or `width`. |
| **Canvas** | Output pixel dimensions (`width`, `height`). |
| **Look** | Settings saved in JSON for converting light to pixels in `postprocess.frag`. |
| **TraceDefaults** | Authored ray-tracing parameters (`rays`, `batch`, `depth`, `intensity`, `seed_mode`, `denoise`). |
| **TraceConfig** | Runtime trace parameters (`batch_size`, `depth`, `intensity`, `seed_mode`, `frame`, `denoise`). |

## Shapes

| Term | Definition |
|------|-----------|
| **Circle** | Center + radius. Fields: `center`, `radius`. |
| **Segment** | Line segment between two points. Fields: `a`, `b`. |
| **Arc** | Circular arc. Fields: `center`, `radius`, `angle_start`, `sweep`. |
| **Ellipse** | Axis-aligned then rotated ellipse. Fields: `center`, `semi_a`, `semi_b`, `rotation`. |
| **Path** | An outline through `vertices`, open or `closed`: a polyline, a polygon, a lens, a curve. A vertex is `[x, y]` (sharp), `[x, y, radius]` (rounded) or `[x, y, "smooth"]`, and can name the surface of its edge after that. |
| **Shape** | Union type of all shape variants. |

## Path Geometry

| Term | Definition |
|------|-----------|
| **vertex / vertices** | What a path is given by: a place and how the outline passes it. The field is always `vertices`. |
| **edge** | The line from one vertex to the next; a closed path has one more, back to the first. |
| **outline** | What a shape other than a circle or an ellipse is traced as: a chain of straight pieces and conic arcs that share their end points. See `OUTLINES.md`. |
| **corner** | How the outline passes a vertex: sharp (through it), rounded (a circular arc of the vertex's radius) or smooth (a curve touching both edges, the vertex a control point). All are geometry. |
| **winding** | Which way round a closed path runs. It does not matter: outlines are made counter-clockwise (`signed_area2()`). |

## Lights

| Term | Definition |
|------|-----------|
| **PointLight** | Omnidirectional point source. Fields: `position`, `intensity`, `spectrum`. |
| **SegmentLight** | Linear source between two points. Fields: `a`, `b`, `intensity`, `spectrum`. |
| **[NeonLight](AUTHORED.md#neon)** | A glowing line with a Path's `vertices` and `closed`. It sends light of its `spectrum` equally in all directions at `intensity` per unit length. The visible line has nominal `width`, brightness `glow` and a halo ending at `reach`. It has no surface. |
| **ProjectorLight** | A beam from an aperture. Fields: `position`, `direction`, `source_radius` (half the aperture; 0 a point), `spread` (full angle; 0 collimated), `source` (`line` or `ball`), `softness` (the share of the beam, from its edge inwards, that fades out: 0 a hard edge, 1 a bell), `intensity`, `spectrum`. |
| **LightSpectrum** | What a light emits at each wavelength: `range` evenly between two wavelengths, `color` white light through a filter of a colour, `blackbody` Planck's law at a temperature, `lines` bells or sharp lines about a few wavelengths. `LightSpectrum.lamp(name)` gives that of a real lamp (`src/core/lamp.cpp`). |
| **Light** | Union type of all light variants. |
| **intensity** | Emitted power, per world unit of length for neon and total for other lamps. A colour filters white light of this power. |
| **sky** | Scene field: light the same from every side, `intensity` at any point of empty space, with a light's `spectrum`. It has no place; 0 is none. |
| **emission** | Material field: power per unit length that the surface of a shape gives off, evenly along it and by Lambert's law, outwards from a closed shape and on both sides of an open one. The inside of a closed one shows `pi * emission` ([FILL_SEMANTICS.md](FILL_SEMANTICS.md)). |
| **emission_spectrum** | Material field: the spectrum of that light, as a light's; even white when left out. It is not `color`. |

## Materials

| Term | Definition |
|------|-----------|
| **Material** | What a surface does to light, and what its inside is. One of five kinds; the fields of each are in [AUTHORED.md](AUTHORED.md). |
| **glass** | Kind: reflects and refracts (Fresnel, Snell), and fills the inside of its shapes as a medium. |
| **mirror** | Kind: reflects a share and absorbs the rest. |
| **splitter** | Kind: reflects a share; the rest goes through, unbent unless it is the surface of a glass. |
| **diffuse** | Kind: scatters a share every way by Lambert's law and absorbs the rest. |
| **absorber** | Kind: stops all light. Its colour is that of its fill. |
| **ior** | Index of refraction of a glass for yellow light (587.6 nm), at least 1. |
| **dispersion** | How much higher the index of a glass is for blue (486.1 nm) than for red (656.3 nm); its Abbe number is `(ior - 1) / dispersion`. |
| **glass** (field) | The name of a real glass, in place of `ior` and `dispersion`: its index is then its maker's at every wavelength (`src/core/glass.h`). |
| **absorption** | Beer-Lambert absorption inside a glass: over a distance of 1 / absorption light falls to 1/e and white light takes on the material's colour (coefficient `absorption * (1 - ln(colour))` at each wavelength). |
| **reflectance** | The share of the light a mirror or a splitter reflects, or a diffuse surface scatters. |
| **roughness** | Width (`alpha`) of the GGX distribution of the slopes of a surface's facets: 0 is smooth, 1 very rough. |
| **color** | Linear sRGB, 0 to 1 per channel, realised as the smooth spectrum that looks that colour (Jakob & Hanika). Greys are exactly flat. |
| **fill** | Light added evenly over the inside of a closed shape, in the material's colour and the unit of light; exposed like it. 0 is none. |
| **material_id** | String reference to a named entry in `Scene.materials`: what a shape is made of. |
| **surface_id** | The material of the surface of a closed shape of glass, where that is not the glass's own; for an edge of a path, named by the vertex it sets out from ([AUTHORED.md](AUTHORED.md)). |

### Material Constructors

`glass()`, `mirror()`, `splitter()`, `diffuse()`, `absorber()`, `emissive()` in `anim/types.py`. `color` is a
name, three numbers, or nothing for white.

## Transform & Groups

| Term | Definition |
|------|-----------|
| **Transform2D** | Local-to-world transform: `translate`, `rotate` (radians), `scale` (Vec2). Applied: scale -> rotate -> translate. |
| **Group** | Container with `id`, `transform`, `shapes`, `lights`. One level only (no nesting). |

## Camera & Viewport

| Term | Definition |
|------|-----------|
| **Camera2D** | Authored camera framing (saved in Shot JSON). |
| **ViewCamera** | Where the GUI's viewport looks (`center` + `zoom`). Not serialized, unrelated to `Camera2D`. |
| **frame view** | The GUI's viewport showing the shot's frame, whole, in the pixels an export has. |
| **free view** | The GUI's viewport looking anywhere else: the preview renders what it sees at the window's size (`FreeView`: a world rectangle and a raster). Same rays and look as the frame; a glow keeps the size it has in the frame. |
| **ViewTransform** | GUI world <-> window coordinate conversion. |
| **frame** | The world rectangle a shot's image covers: the camera's bounds fitted to the canvas. Also, in `trace`, the frame number. |
| **Bounds** | Axis-aligned bounding box: `min`, `max` (both Vec2). |

## Rendering

| Term | Definition |
|------|-----------|
| **RenderSession** | Headless GPU render context. Methods: `render_shot()`, `trace_shot()` (the same without its picture), `postprocess()` (new look, same light), `read_light()` (the light before the look), `trace_paths()` (ray paths, undrawn), `measure()` (the frame last shown), `region()` (the pixels inside a shape), `resize()`, `close()`. |
| **RenderResult** | A frame with `width`, `height`, `total_rays` and `time_ms`. In Python, `result.pixels` copies the top-down RGB8 bytes. `memoryview(result)` reads them without a copy and keeps the frame alive. |
| **rays** | Total ray count for a render. |
| **batch** / **batch_size** | Rays per GPU compute dispatch. |
| **depth** | Maximum ray bounce depth. |
| **frame** | Runtime frame index (for seed decorrelation and animation). |
| **SeedMode** | `deterministic` (same seed every frame) or `decorrelated` (varied per frame). |

## Display (Look)

All styles take the same linear sRGB light. Light from glowing bodies joins
the rays before out-of-gamut colours are eased towards grey. Fill joins
after that. Exposure, white balance, glow and the shadow and highlight gains
all precede the style. Only glow borrows light from other pixels.

Each style applies Depth per channel, mapping `x` to `x² / (x + depth)` with
a minimum depth of 0.00001. Film first boosts highlights according to White
and Softness, then applies Depth, a mild contrast power and its original
per-channel shoulder. The other three take the result of Depth directly,
multiplied by a fixed gain. These gains match Film at an exposed grey of
0.18 with default Depth (0.04), White (2.2) and Softness (3). It reaches
0.13108 linear display green, about 101 in 8-bit sRGB. This match is at one
grey. Blacks, contrast and highlights can differ. It never measures the
picture or edits exposure.

| Style | Gain | Response to strong light |
|---|---:|---|
| `film` | 1 | Channels approach white separately. Orange passes through yellow. |
| `agx` | 0.67746118 | [Troy Sobotka's AgX Base](https://github.com/sobotka/AgX/tree/a66ad4b1e74952531d95634d60fe25de0025462e) mixes primaries and compresses a 16.5-stop log range into pastel highlights. Its sRGB view uses a 2.2 display exponent, undone here for linear grading. |
| `aces2` | 1.54814901 | [OpenColorIO 2.5.0](https://github.com/AcademySoftwareFoundation/OpenColorIO/tree/v2.5.0) converts Rec.709 to ACES via Bradford adaptation, then applies the ACES 2.0 SDR 100 nit Rec.709 D65 output transform. Lightness and colourfulness compress at constant perceptual hue. The shader evaluates the equations with OCIO's hue tables, regenerated by `tools/aces2.py`. |
| `neutral` | 1.16167142 | [Khronos PBR Neutral](https://github.com/KhronosGroup/ToneMapping/tree/main/PBR_Neutral) subtracts up to 0.04 from all channels, compresses peaks above 0.76 and mixes towards white without rotating the RGB hue. |

All four return linear display RGB. Saturation scales colour around grey,
the brightness curve scales the channels together and the wheels tint the
result. Then comes the common soft fit to the display gamut, background,
sRGB encoding, opacity and dither. The final pixels include this grade.
`tests/test_look.py` checks the three new responses before grading to within
0.000006 per linear channel on reference swatches. The same swatches on
the GPU, averaged after dither and decoded, must match within 0.001 including
half-float fill and byte quantisation. The full pipeline is also checked
against NumPy on two traced spectra.

| Term | Definition |
|------|-----------|
| **light** | What a pixel holds before the look (`RenderSession.read_light()`, `--hdr`): the length of ray inside the pixel, times the ray's colour, over the pixel's area in world units, per ray traced and times the lights' intensity. A point lamp of intensity 1 alone in empty space gives 1 / (2 pi r) at distance r, at any ray count, image size and zoom. |
| **exposure** | Stops: light and fill are multiplied by 2^exposure. 1 is then the display's white. One stop is the same as twice the lamps' intensity. |
| **warmth**, **tint** | White balance. The RGB gains are 2^warmth, 2^(−tint), 2^(−warmth), divided by their luminance so a neutral input keeps its luminance. This applies to fill too. |
| **glow** | In a look, how much of what is brighter than white, once exposed, spreads around it. A neon lamp has its own `glow` before exposure. |
| **glow_spread** | From close about the light (0) to wide (1). The sizes are shares of the frame's height, 0.6% to 15%, at any image size and in any view. |
| **shadows**, **highlights** | Stops of gain on all three channels together, based on luminance after glow. Shadows fade from full strength at 1/64 white to none at 1/4. Highlights rise from none at 1/4 to full at 8 times white. Both transitions use smoothstep in log₂ light. |
| **white** | Film only. How many times the display's white the light must be to be shown white. |
| **white_softness** | Film only. Over how many stops it gets there: a strong orange passes yellow on its way. |
| **depth** | How soon dim light sinks towards black. It acts before the style compresses highlights. |
| **curve** | A rising cubic curve through three handles at 25%, 50% and 75%, measured on both axes in square root of linear display luminance. It scales RGB together. |
| **color** | Saturation. 0 is grey, 1 the style's colour, more is stronger. |
| **shadow_tone**, **highlight_tone** | Wheel position gives hue and distance from centre gives strength. Red, green and blue lie 120° apart counterclockwise starting at the right. The grade adds colour at constant luminance, blending from the first wheel to the second over 25% to 80% brightness after the curve. It fades away at black and white. |
| **background** | Linear sRGB as displayed, behind the light: all of it where no light arrives, less as there is more light, none in white. |
| **opacity** | A fade to black: the pixels' values, background included, times this. |
| **look preset** | A whole look in a file of `looks/`, written as a shot's `look` object; the GUI applies and saves them. |
| **source** | In the GUI, one of the things a scene is lit by: a light, a material that glows and is on a shape, or the sky (`src/editor/sources.h`). |
| **light share** | The fraction of the light in the frame (mean luminance before the look) that one source gives: a light, a material that glows, the sky; the GUI measures it with a short render of each alone. |

## Measures

Of a picture as displayed; [FRAME_ANALYSIS.md](FRAME_ANALYSIS.md) has the definitions and the limits.

| Term | Definition |
|------|-----------|
| **tone** | CIE L*: mean, deviation, percentiles, histogram, shares of dark and of clipped pixels. |
| **color** | Oklab chroma, the hues it is in, and Hasler and Suesstrunk's colourfulness. |
| **detail** | RMS contrast by size, an octave a band. |
| **edges** | The 10 to 90 % widths of clear edges, and the share of the frame that has one. |
| **separation** | How far a region is from its ground in Oklab, along its outline. |
| **against** | The Oklab difference between two pictures; from it, the noise of a render. |
| **region** | A mask: the pixels a measure is of. |
| **flicker** | In a film, the second difference of the frames' mean lightness. |

## Animation (Python)

| Term | Definition |
|------|-----------|
| **Timeline** | Duration + fps. Derives `total_frames`, `dt`. |
| **FrameContext** | Immutable context per frame: `frame`, `time`, `progress`, `fps`, `dt`, `total_frames`, `duration`. |
| **Frame** | Return type for animate callbacks: `scene`, optional `camera`, `look`, `trace` overrides. |
| **AnimateFn** | `Callable[[FrameContext], Scene | Frame]` |
| **Track** | Keyframe interpolation with per-segment easing. |
| **Key** | Keyframe: `t` (time), `value`, `ease`. |
| **Wrap** | Track extrapolation: `clamp`, `loop`, `pingpong`. |
| **Quality** | Presets for a denoised frame: `draft` (500k rays), `preview` (1M), `production` (8M, a film), `final` (32M, a still). |

## JSON Format

| Term | Definition |
|------|-----------|
| **version** | Integer. Current: **18**. Anything else is rejected. |
| **Authored format** | Full explicit field sets for all blocks. Only `denoise`, `emission_spectrum` and `surface_id` are left out where they say nothing ([AUTHORED.md](AUTHORED.md)). |
| **Named materials** | Top-level `materials` map. Shapes reference via `material_id`. |

## Coordinate Systems

| Term | Definition |
|------|-----------|
| **world space** | Unbounded 2D coordinates where scene geometry lives. |
| **screen space** | Window pixel coordinates (GUI only). |
| **pixel space** | Output image coordinates [0, width) x [0, height). |

## GPU / Shaders

| Term | Definition |
|------|-----------|
| **trace.comp** | Main ray-tracing compute shader. |
| **postprocess.frag** | The display stage: a look applied to light and fill. |
| **measure.comp** | The measures of a picture, compiled once per pass. |
| **neon.vert**, **neon.frag** | Integrate the white core and coloured halo along each piece of a neon into the body glow texture. |
| **glow.frag** | One direction of one gaussian of a glow (`src/core/glow.h`). |
| **fill.vert / fill.frag** | Shape interior rasterization. |
| **SSBO** | Shader Storage Buffer Object (per-shape-type GPU buffers). |
| **uMaxDepth** | Shader uniform for max bounce depth (maps from `TraceConfig.depth`). |
