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
| **Look** | Authored display intent (exposure, tonemap, etc.). Saved in JSON. |
| **PostProcess** | Runtime GPU uniform state. Identical fields to Look; converted via `to_post_process()`. |
| **TraceDefaults** | Authored ray-tracing parameters (`rays`, `batch`, `depth`, `intensity`, `seed_mode`). |
| **TraceConfig** | Runtime trace parameters (`batch_size`, `depth`, `intensity`, `seed_mode`, `frame`). |

## Shapes

| Term | Definition |
|------|-----------|
| **Circle** | Center + radius. Fields: `center`, `radius`. |
| **Segment** | Line segment between two points. Fields: `a`, `b`. |
| **Arc** | Circular arc. Fields: `center`, `radius`, `angle_start`, `sweep`. |
| **Ellipse** | Axis-aligned then rotated ellipse. Fields: `center`, `semi_a`, `semi_b`, `rotation`. |
| **Path** | An outline through `vertices`, open or `closed`: a polyline, a polygon, a lens, a curve. A vertex is `[x, y]` (sharp), `[x, y, radius]` (rounded) or `[x, y, "smooth"]`. |
| **Shape** | Union type of all shape variants. |

## Path Geometry

| Term | Definition |
|------|-----------|
| **vertex / vertices** | What a path is given by: a place and how the outline passes it. The field is always `vertices`. |
| **edge** | The line from one vertex to the next; a closed path has one more, back to the first. |
| **outline** | What a shape other than a circle or an ellipse is traced as: a chain of straight pieces and conic arcs that share their end points. See `OUTLINES.md`. |
| **corner** | How the outline passes a vertex: sharp (through it), rounded (a circular arc of the vertex's radius) or smooth (a curve touching both edges, the vertex a control point). All are geometry. |
| **winding** | Which way round a closed path runs. It does not matter: outlines are made counter-clockwise (`path_signed_area2()`). |

## Lights

| Term | Definition |
|------|-----------|
| **PointLight** | Omnidirectional point source. Fields: `position`, `intensity`, `spectrum`. |
| **SegmentLight** | Linear source between two points. Fields: `a`, `b`, `intensity`, `spectrum`. |
| **ProjectorLight** | A beam from an aperture. Fields: `position`, `direction`, `source_radius` (half the aperture; 0 a point), `spread` (full angle; 0 collimated), `source` (`line` or `ball`), `softness` (the share of the beam, from its edge inwards, that fades out: 0 a hard edge, 1 a bell), `intensity`, `spectrum`. |
| **LightSpectrum** | What a light emits at each wavelength: `range` evenly between two wavelengths, `color` white light through a filter of a colour, `blackbody` Planck's law at a temperature, `lines` bells or sharp lines about a few wavelengths. `LightSpectrum.lamp(name)` gives that of a real lamp (`src/core/lamp.cpp`). |
| **Light** | Union type of all light variants. |
| **intensity** | Total emitted power of a light source whose spectrum is a range, a black body or lines; of the white light behind the filter when it is a colour. |
| **sky** | Scene field: light the same from every side, `intensity` at any point of empty space, with a light's `spectrum`. It has no place; 0 is none. |
| **emission** | Material field: power per unit length that the surface of a shape gives off, evenly along it and by Lambert's law, outwards from a closed shape and on both sides of an open one. |

## Materials

| Term | Definition |
|------|-----------|
| **Material** | What a surface does to light, and what its inside is. One of five kinds; the fields of each are in [AUTHORED.md](AUTHORED.md). |
| **glass** | Kind: reflects and refracts (Fresnel, Snell), and fills the inside of its shapes as a medium. |
| **mirror** | Kind: reflects a share and absorbs the rest. |
| **splitter** | Kind: reflects a share; the rest goes through unbent. |
| **diffuse** | Kind: scatters a share every way by Lambert's law and absorbs the rest. |
| **absorber** | Kind: stops all light. |
| **ior** | Index of refraction of a glass for yellow light (587.6 nm), at least 1. |
| **dispersion** | How much higher the index of a glass is for blue (486.1 nm) than for red (656.3 nm); its Abbe number is `(ior - 1) / dispersion`. |
| **glass** (field) | The name of a real glass, in place of `ior` and `dispersion`: its index is then its maker's at every wavelength (`src/core/glass.h`). |
| **absorption** | Beer-Lambert absorption inside a glass: over a distance of 1 / absorption light falls to 1/e and white light takes on the material's colour (coefficient `absorption * (1 - ln(colour))` at each wavelength). |
| **reflectance** | The share of the light a mirror or a splitter reflects, or a diffuse surface scatters. |
| **roughness** | Width (`alpha`) of the GGX distribution of the slopes of a surface's facets: 0 is smooth, 1 very rough. |
| **color** | Linear sRGB, 0 to 1 per channel, realised as the smooth spectrum that looks that colour (Jakob & Hanika). Greys are exactly flat. |
| **fill** | Interior fill intensity. 0 = no fill, >0 = rasterized solid interior. |
| **material_id** | String reference to a named entry in `Scene.materials`. |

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
| **free view** | The GUI's viewport looking anywhere else: the preview renders what it sees at the window's size (`FreeView`: a world rectangle and a raster). Same rays and look as the frame; brightness, vignette and chromatic aberration stay tied to the frame. |
| **ViewTransform** | GUI world <-> window coordinate conversion. |
| **frame** | The world rectangle a shot's image covers: the camera's bounds fitted to the canvas. Also, in `trace`, the frame number. |
| **Bounds** | Axis-aligned bounding box: `min`, `max` (both Vec2). |

## Rendering

| Term | Definition |
|------|-----------|
| **RenderSession** | Headless GPU render context. Methods: `render_shot()`, `postprocess()` (new look, same light), `read_light()` (the light before the look), `max_light()` (the most of it in a pixel), `trace_paths()` (ray paths, undrawn), `resize()`, `close()`. |
| **RenderResult** | Output: `pixels` (RGB8), `width`, `height`, `total_rays`, `metrics`, `analysis`, `time_ms`. |
| **rays** | Total ray count for a render. |
| **batch** / **batch_size** | Rays per GPU compute dispatch. |
| **depth** | Maximum ray bounce depth. |
| **frame** | Runtime frame index (for seed decorrelation and animation). |
| **SeedMode** | `deterministic` (same seed every frame) or `decorrelated` (varied per frame). |

## Post-Processing (Look / PostProcess)

| Term | Definition |
|------|-----------|
| **light** | What a pixel holds before the look (`RenderSession.read_light()`, `--hdr`): the length of ray inside the pixel, times the ray's colour, over the pixel's area in world units, per ray traced and times the lights' intensity. A lamp of intensity 1 alone in empty space gives 1 / (2 pi r) at distance r, at any ray count, image size and zoom. |
| **exposure** | Exposure in stops: light times 2^exposure is what the tone map is given. |
| **tonemap** | Tone mapping operator: `none`, `reinhard`, `reinhardx`, `aces`, `log`. |
| **white_point** | White point for reinhardx/log tonemaps. |
| **normalize** | What the light is divided by before exposure: `max` the brightest pixel (or the `normalize_pct` percentile), `rays` nothing, `fixed` `normalize_ref`, `off` shows what has accumulated, which grows with the ray count. |
| **normalize_ref** | The light shown as 1 under `fixed`. Light is per ray and per world unit, so the reference holds at any ray count, image size and zoom; `RenderSession.max_light()` is the one that shows a frame as `max` does. |
| **look preset** | A whole look in a file of `looks/`, written as a shot's `look` object; the GUI applies and saves them. |
| **light share** | The fraction of the light in the frame (mean luminance before the look) that one light gives; the GUI measures it with a short render of each light alone. |
| **ambient** | Constant light added after exposure, before tonemap, where there is any light. |
| **background** | Linear RGB applied to unlit pixels. |
| **opacity** | Global opacity (fade-to-black). |
| **saturation** | Color saturation (1 = normal). |
| **vignette** / **vignette_radius** | Radial edge darkening. |
| **temperature** | Warm/cool color shift. |
| **highlights** / **shadows** | Pre-tonemap luminance adjustment. |
| **hue_shift** | Hue rotation in degrees. |
| **grain** / **grain_seed** | Film grain effect. |
| **chromatic_aberration** | Red and blue are sampled further from and nearer to the centre of the frame, by this fraction of the distance. |

## Statistics & Metrics

| Term | Definition |
|------|-----------|
| **ImageStats** | Compact normalized image summary: luma percentiles, robust contrast, saturation, colorfulness, clipping, and washed-out bright-neutral fraction. |
| **ImageDebugStats** | Expanded diagnostics: luma/saturation/hue histograms, additional percentiles, entropy, and colored-pixel summaries. |
| **FrameAnalysis** | Full image analysis result: `image`, `debug`, and point-light appearance records. |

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
| **Quality** | Presets: `draft`, `preview`, `production`, `final`. |

## JSON Format

| Term | Definition |
|------|-----------|
| **version** | Integer. Current: **16**. Anything else is rejected. |
| **Authored format** | Full explicit field sets for all blocks. No sparse keys in committed scenes. |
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
| **postprocess.frag** | Tone-mapping and post-effects fragment shader. |
| **fill.vert / fill.frag** | Shape interior rasterization. |
| **line.vert / line.frag** | Instanced line segment rendering. |
| **SSBO** | Shader Storage Buffer Object (per-shape-type GPU buffers). |
| **uMaxDepth** | Shader uniform for max bounce depth (maps from `TraceConfig.depth`). |
| **uToneMapOp** | Shader uniform for tonemap operator index. |
