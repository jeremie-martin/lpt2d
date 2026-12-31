# Measures Of A Picture

What is in a picture, as a few numbers that can be checked by hand. They find
faults and compare pictures. None of them says that a picture is good.

The engine computes them on the GPU (`src/core/measure.*`,
`src/shaders/measure.comp`), and only those asked for: a render measures
nothing. `tests/_measures.py` has the same formulas in NumPy.

## Use

```python
from anim import measure, measure_film, sources

result = session.render_shot(shot)
m = session.measure("tone", "color", "detail")   # the frame last shown, not read back
print(m.tone.p50, m.color.chroma, m.detail.lightness)

m = measure(image, "tone", "edges")              # a RenderResult or an array (height, width, 3)
print(m.edges.p50 * image.shape[0], "pixels")

noise = measure(seed_1, against=seed_2).against.noise

ball = session.region(shot, shape="ball")        # or material="glass": bool (height, width)
m = session.measure("tone", "separation", region=ball)

maps = measure(image, maps=("detail", "edges", "greys")).maps
m = measure(image, maps=("hold",))
print(m.hold.adrift, m.hold.crisp, m.maps["hold"].shape)

s = sources(shot, pictures=True, maps=True)
for name, lamp in s.lamps.items():
    print(name, lamp.light, lamp.seen, lamp.gives, lamp.takes)
print(s.sky.seen, s.materials.keys())

film = measure_film("film.mp4")                  # or any iterable of pictures
print(abs(film.flicker).max(), film.change.max())
```

`session.measure` and `measure` take the same arguments. A measure that was not
asked for is no attribute of the result. Asking for nothing is an error, and so is
a picture with a side longer than the GPU takes (16384 on an Iris Xe). Any thread
may call `measure`.

What has no answer is NaN: every number of an empty region, the widths where there
is no edge, the separation of a region without an outline in the frame, a map
outside the region. A count is then 0.

## The picture

A picture is what a display shows: sRGB codes of 8 bits, or floats of 0 to 1,
which mean the same codes unrounded. Linear light (`read_light()`) is not a
picture; apply a look first. All measures are of the picture after the look.

- **Lengths** are shares of the picture's height, so that two sizes of one
  picture agree.
- **Lightness** is CIE L*, from 0 to 100, with sRGB white as white.
- **Colour** is Oklab (Ottosson, 2020). Chroma is the distance from grey: pure
  red has 0.26, pure blue 0.31. Differences are distances in it: black and white
  are 1 apart.
- **Percentiles** are of the nearest rank: the value of a pixel that is there, to the
  step it is counted in: 0.01 L*, 0.0005 of chroma, 0.0001 of a difference, and a
  64th of an octave of an edge's width, whose middle is given.

## Measures

### tone

| Field | Definition |
|---|---|
| `mean`, `deviation` | Mean and standard deviation of L* |
| `p1` `p5` `p50` `p95` `p99` | Percentiles of L*, to 0.01 |
| `clipped` | Share of pixels with a channel at its maximum |
| `dark` | Share of pixels under L* 5 |
| `histogram` | Pixels in each unit of L*: 100 counts |

On 8 bits each of the 16.8 million colours is counted exactly. `mean`, `deviation`
and the percentiles are of L* rounded to 0.01 pixel by pixel, as is the lightness of
a film; `dark` and `histogram` are of L* unrounded. So a pixel of L* 4.996 is dark and
adds 5.00 to the mean, and a steady fade can have a flicker of up to 0.02.

It cannot tell where the light is, nor a dark picture that is meant from one
that is a mistake. `clipped` counts a saturated colour as it counts white.

### color

| Field | Definition |
|---|---|
| `chroma`, `chroma_p95` | Mean and 95th percentile of Oklab chroma, to 0.0005 |
| `hues` | Share of all the chroma in each 10 degrees of Oklab hue, from 0. A pixel counts by its chroma to the nearest 0.0005; all 0 if none has any |
| `colorfulness` | Hasler and Suesstrunk (2003) on 8-bit codes, on their own scale: 15 slightly, 33 moderately, 59 quite, 109 extremely colourful |

It cannot tell a few strong colours from much weak colour by the mean alone:
read `chroma_p95` with it. In a nearly grey picture the hues are those of its
noise.

### detail

RMS contrast by size: `lightness` in L*, `color` over Oklab a and b together.
`size` is from one crest to the next: 1, 1/2, 1/4 ... of the height, down to 4
pixels. A band is the difference of two gaussian blurs, the second twice as
wide, scaled so that a sine wave shows its own RMS contrast in the band of its
size. The blur a pixel itself makes is taken into account as one of variance 1/12.

Inside a region, each blur divides the weighted colour by the blurred mask.
The finest filters have small negative weights. Where these nearly cancel
the positive ones, that division amplifies rounding error. A sample counts
only if both mask values exceed one float epsilon times the peak weight of
a single pixel in the finer Gaussian, with a floor of 1e-12. Scaling this
limit with the band keeps a lone pixel measurable even in a very wide blur.
This affects analysis only. The look and the light buffer are unchanged.

Beyond its border the picture is mirrored. A wave as long as the picture is high
therefore shows its RMS contrast only if a crest or a trough is at the border: with
its middle there the mirror makes another wave of it, and the widest band has 0.59 of
the contrast, the next ones 0.83, 0.92 and 0.96.

Neighbouring bands overlap, so their squares do not add up to the variance. A
hard edge falls slowly from wide bands to fine ones; a long ramp is in the wide
ones only. It cannot tell texture from noise: compare two seeds for that. The
finest two bands depend on the pixels, and two sizes of a picture may differ
there. The GPU is within 0.5 % of the formula on a noisy picture and 1 % on a
single wave, wherever its crests fall.

### edges

The width of a clear edge is the distance over which lightness goes from 10 to
90 % of its rise. `p10`, `p50`, `p90` are percentiles of it over the length of
all edges. `share` is the share of the frame's cells, 32
to its height, that hold an edge.

Edges are looked for along rows and columns, and the slant is taken out of the
width. An edge is clear if it rises by 10 L* or more. A rise ends where it goes
back by 5 L*, or stays level for half the edge's width. What is wider than 0.03 of
the height is a gradient and no edge, and neither is its start or its end.

- It cannot tell a soft edge from one out of place, or an outline from a caustic.
- Edges of colour alone, at one lightness, are not seen.
- Two edges closer than their widths are measured as what is left between them.
- Pixel noise passes for edges when it is strong: none up to a deviation of 1 L*,
  a tenth of the cells at 1.5, all of them at 2. Measure noise first.
- The levels are read off straight lines between pixels, which makes a soft edge of
  a few pixels up to 5 % wider than it is.
- A hard edge is about one pixel wide, so its width depends on the picture's size.

### hold

How much of the picture is lit and far from anything the eye can hold on to.

Take a grid of 180 rows, its width in proportion, rounded to the nearest column
(half up, at least one). Average linear sRGB over each cell by area, counting
fractions of pixels. Take the Oklab of that mean. The grid must fit the GPU
like the picture itself.

The **step** at a cell is the largest Oklab difference across it, along the row,
column and both diagonals. Compare the 3 by 3 means two cells away on either
side. On a diagonal that is `sqrt(2)` each way, interpolated bilinearly. At
the frame's border repeat the last value for both the mean and the step.

- `crisp` is the share at an edge, a step of 0.12 or more.
- `adrift` is the mean of **lit** times **far**. Lit rises linearly from 0 at
  Oklab lightness 0.25 to 1 at 0.35, before the 3 by 3 mean. Far is the straight
  distance to the nearest edge divided by 18 cells (a tenth of the height),
  at most 1. Without an edge it is 1 everywhere.

This sees colour as well as lightness. Unlike `edges` it says nothing about
the width of an edge. A step near the threshold can come and go with a change
of resolution or a little noise.

`adrift` measures smoothness, not fog. Smooth and clear is a good thing to be:
some of the best liked pictures are far adrift, one of them praised as smooth
but not foggy. On 510 pictures, given one an artist called “foggy, blurry” and
one they did not, the first was further adrift only 0.61 of the time (0.5 is
chance).

### separation

A region against its ground. At each pixel along the region's outline, the
Oklab difference between the mean colours of the two sides, within 0.01 of the
height and at least one pixel. The outline is the pixels of the region with one of
their four neighbours in the frame outside it. `p10`, `p50`, `p90` along the outline: a low `p10` is an outline that is
lost somewhere. It needs a `region`. It cannot tell a body that is seen by its
texture from one that is not seen.

### against

The Oklab difference between two pictures, pixel by pixel: `rms`, `p95`, `p99`.
`rms` is of the differences as they are, the percentiles are to 0.0001.
`noise` is `rms / sqrt(2)`: the noise of each, if the two are one shot rendered
with two seeds. It says nothing of what both have wrong, and a picture moved by
one pixel differs along every edge.

### Sources

`sources(shot, width=640, rays=None, frame=0, pictures=False, maps=False)` renders
the whole shot, then leaves out each source in turn. It uses one session, the
canvas in proportion at that width, the same camera, look, exposure, frame and
seed mode, and the shot's ray count unless `rays` is given. It leaves the shot
as it was.

- `lamps` holds lamps by id, including group members and lamps turned down to
  zero. An unnamed lamp gets the id it would get on saving the shot. A neon goes
  out with its painted tube, which shows even where its rays are turned down.
- `materials` holds glowing materials by name. A body, coating or path edge
  counts, each material once however many shapes use it. Its emission and
  painted core go out together as in the editor. The shape stays in place.
- `sky` is the light from all sides, even when turned off.

Each has four shares.

| Field | Definition |
|---|---|
| `light` | Share of the light **before** the look. Render each source alone, sum the luminance of its `read_light()` over the frame, divide by the total of those sums. NaN if there is no light. |
| `seen` | Share of pixels in the finished picture that change by at least 0.03 in Oklab without it |
| `gives` | Share of the grid of `hold` where the step falls by at least 0.02 without it |
| `takes` | Share where the step rises by at least 0.02 without it |

`pictures=True` keeps `whole` on the result and `without` on each source, both
`RenderResult`s. `maps=True` keeps boolean masks in each source's `maps`, keyed
by `"seen"`, `"gives"` and `"takes"`, on the same grids as the numbers.

Only the light shares add to one. An even fill can take contrast away while
lighting much of the picture. Painted fills and the glow inside a body show in
the picture but are absent from `read_light()`. With one source gone, the
others share out its rays, so noise can show up as change even with the same
seed. Compare more rays if a small change matters.

### A film

`measure_film` reads a frame at a time and keeps one. `lightness` is the mean L*
of each frame. `flicker` is its second difference, `before - 2 now + after`: a
steady fade has none. `change` is the 95th percentile of the pixels' difference
from the frame before. All are per frame and not per second: compare films of
one frame rate. A `region` holds for all frames. Flicker that leaves the mean alone shows in `change` only,
together with motion.

## Regions

`region` is an array of bool, the pixels to measure; masks combine as arrays do
(`ball & ~core`). `session.region` makes one from a closed shape's id or a
material's name, as the shot frames it. Every measure takes one. In `detail`,
what is outside is left out of each blur and not taken as black, so the outline
is no detail of the region, and each place counts by the share of the region in
the finer blur there. A share of a trillionth or less in either blur counts as
empty. For scattered single pixels the finest band is rough, 5 % from the
formula at one pixel in a hundred. In `separation` the ground is what is outside.

In `hold` a region selects where to read the picture. Each cell counts by the
fraction of it covered. An edge outside the region still counts towards the
distance, and the region's boundary makes no edge of its own.

## Maps

| Name | Array, top row first |
|---|---|
| `"detail"` | One per band, from the widest: the L* that the band holds, on a grid that is coarser for wide bands; NaN outside the region |
| `"edges"` | The width of the edge at each pixel, 0 where there is none; NaN outside the region |
| `"hold"` | Lit times far on the grid of 180 rows, NaN where the region covers nothing |
| `"steps"` | Oklab step on that same grid, before the edge threshold, NaN outside the region |
| `"against"` | Oklab difference per pixel from the picture given by `against`, NaN outside the region |
| `"greys"` | Bool: mid-tones without colour, L* 25 to 75 and chroma under 0.04 |

## In the GUI

The foot of the side panel ("Picture") shows how the pixels spread over
lightness and the chroma over hue, and says the share of pixels near black
(L* under 5) and burnt to white (L* 99 and over), and the 60 degrees of hue that
hold most of the colour. It measures tone and colour, 5 ms at most four times a
second, and nothing when it is closed.

The Statistics window (F2) shows tone, colour, edges and detail of the image in
the viewport, at most four times a second. In a free view it is of that view,
and the window says so. The numbers are of the preview as it stands: of fewer
rays while it is tracing, of fewer pixels while it is reduced, and without the
objects hidden in it.

## Cost

On an Iris Xe at 1920 x 1080, from the call to the numbers in Python: tone and
colour about 2.5 ms each, detail 9 to 10, the three together 14, edges 21,
separation 2 to 3, against 5 to 6. Detail of a region takes twice as long.
`python tools/bench.py --measures` times them.
