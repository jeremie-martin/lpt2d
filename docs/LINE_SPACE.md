# Line-Space Accumulation

The stage that turns traced ray segments into pixels, in `RenderSession`, the
CLI and the GUI alike. (Until format 14 there was a second one, a blended quad
per segment three pixels wide; it was slower and blurrier and is gone.)

It is judged against the exact image of the rays it was given: every piece of
every path gives each pixel its colour times the length of it inside that
pixel. `exact_light` in `tests/_render.py` computes that image from
`trace_paths()`.

## How It Works

1. **Deposit** (`linespace_deposit.comp`). A segment is clipped to the image.
   Along its major axis, the rows it covers completely are cut into O(log
   length) blocks whose lengths are powers of two, and each block adds the
   segment's colour to one slot of a hierarchy of rays. The rows it covers
   partly, at its two ends, are added one by one with the fraction covered.
   There is no minimum length. For pieces shorter than a row we transform
   the displacement before translating the origin, so a positive length
   survives even when both ends round to the same pixel coordinate.
   A ray of level L spans L rows and
   ends D columns from where it starts, with |D| <= L. There are two
   hierarchies: one for lines closer to vertical, one for lines closer to
   horizontal. A block's ends are not on columns, so it is drawn as one of the
   rays around it, at random, such that their mean is the block (see below).
   A block gives all its rows one colour. For [absorption](#absorption)
   we divide the segment into stretches of constant colour, with random
   boundaries chosen to reproduce the fall in light on average.
2. **Gather** (`linespace_gather.comp`). From the longest rays down, every ray
   hands its weight to its two half-length rays, until single rows remain. This
   is the downward pass of Holographic Radiance Cascades (Freeman, Sannikov,
   Margel, arXiv:2505.02041) in the transposed form of Reciprocal HRC (O. Reed,
   2026), with nothing in the way of the rays. Each workgroup gathers
   32 columns by 8 rows of pixels. It reads the fixed-point deposits and
   keeps the intermediate sums in shared memory. The groups overlap in
   what they read, and each writes its own pixels once per orientation.
   A single-row deposit rounds the sum of its end columns to an integer.
   Its start and end are the floor and ceiling of half that sum. This
   leaves only offsets 0 and 1 to store at level 1. Offset −1 still
   receives its full contribution from level 2 during the gather.
   The number of slots visited depends on the image size. Busy slots
   also need their carry counts read.
3. **Add**. The single-row rays are lines one pixel wide. They are written to
   an image and added to the accumulation buffer (`linespace_resolve.frag`).
   Everything after that (normalisation, the look, the measures) works on
   that buffer, or on what the [denoiser](DENOISER.md) makes of it.

Eight consecutive rows starting on a multiple of eight all use the same
16-row parent block. Across columns, a pixel reads level-1 rays starting
up to one column away. A half of length `c` starts at most `c` columns
from its parent. So a margin of `c` columns at level `c` needs at most
`2c` columns at level `2c`. This includes the steepest diagonals.
At each level, the workgroup reads the parents in the original order,
waits until everyone has finished reading, then reuses that space for
the children. The largest level in shared memory holds 816 RGB triples.

Each slot holds three 32-bit fixed-point sums. Every 16 million primaries
and at the end of the frame, gather adds these sums to the floating-point
image and clears the slots. An intermediate preview can read the slots
without clearing them. It combines partial sums with a copy of any earlier
complete runs. The rounding stream depends on the segment, its sampling
coordinate and its band. Changing how often the preview refreshes or how
many rays fit in a submission preserves the arithmetic.

A ray deposits its colour, with light
power applied to the image afterwards. A ray can still cross the same slot
many times. If a sum overflows, the renderer traces the frame again with a
step four times as coarse. The next frame starts from the usual step.

### Absorption

The tracer clips a piece once and keeps its optical depth, the product of
the absorption coefficient and the length in the medium. Inferring this
from the ratio of the endpoint colours used to draw too much light in
dense glass when transmission rounded to zero. A single exponential takes
ten floats including geometry. Its eight equal shares stop at stratified
positions so that the expected fraction still going at distance `t` along
the piece is `exp(-depth * t)`, with `t` between zero and one.

Wavelengths travelling together can fade at different rates. Standard
sampling draws them separately. In scenes with selective absorption,
weighted sampling draws one 16-float packet per piece. It keeps both
endpoint colours, an optical depth for each XYZ channel and the sampling
grid for drawing the fade.
For one channel let wavelength `i` contribute `A_i` at the start and
`B_i = A_i exp(-d_i)` at the end. Write `A` and `B` for their sums.
Draw `d_i` in proportion to `A_i - B_i` and use

```
B + (A - B) (exp(-d_i t) - exp(-d_i)) / (1 - exp(-d_i)).
```

In expectation the second term sums the remaining losses of all four
wavelengths. A channel with no loss stays constant. The same quantile
selects the three depths. It has its own scrambled Sobol coordinate and
never feeds back into the path.

To share boundaries across channels, take the slowest selected depth
`b` and set `u = exp(-b t)`. Each channel's loss has density
`M u^(a-1)` on `[exp(-b), 1]`, where `a = d_i/b >= 1` and
`M = (A-B) a / (1-exp(-d_i))`. The draw accumulates these contributions
from the end of the piece, sampling the unit interval with a randomly
shifted grid. If the fraction of samples below `v = exp(-b)` is `f`,
add `min(A, B/v) (f-v)` to the base colour `B` for positive `v`.
This has mean zero and keeps the base nonnegative. At a common rate it
recovers the usual equal shares.

The peak density `M` bounds variation. Balance a squared integration
error proportional to `|M|²/n²` against work proportional to `n`. The
minimum is proportional to the cube root of the squared norm. Because
rays share a unit of emitted power we can spend less on faint pieces.
We use six strata at unit white, with a work limit on very bright pieces.

```
variation = min(dot(M, M) / 3, 225)
n = max(1, ceil(6 variation^(1/3)))
```

The spectral response floor bounds the ratio of depths by
`1 - log(1e-6) < 15`, so `M <= 15 A` per channel. The work limit
corresponds to that extreme for unit white. It caps the number of
strata at 37. The light itself is never clamped by this limit.
The continuous fade has the same mean for any subdivision count.
The way its pieces fall on the pixel grid can depend on the cuts.
The tracer therefore chooses the count from the physical packet before
applying the reciprocal continuation weight. It stores the count above
the 24 bits of an independent scrambled Sobol offset in one word.
Splitting and roulette change the weight without changing the filter.

`trace_paths()` retains the separate 12-float records with both endpoint
colours. For transmission below the float range use the analytic slab
test in `tests/test_light_transport.py` as the reference.

### Adding three channels in one word

After stochastic rounding, `linespace_slots.glsl` adds the integer amounts
`x + (y << 10) + (z << 21)` to one 32-bit word. Its three digits have
10, 11 and 11 bits. The atomic add returns the previous word. If each
new digit is at least as large as its input, the deposit is complete.
Otherwise the first digit that carried must have ended up smaller than
its input. Count the carries, including any upper bits of the inputs
themselves, in three more fields.

For exact channel totals `X`, `Y` and `Z`, the carry totals are

```
Hx = floor(X / 1024)
Hy = floor((Y + Hx) / 2048)
Hz = floor((Z + Hy) / 2048)
```

In the atomic order of the first word, each add contributes the difference
between successive values of these totals. Those differences can be added
in any order. Each total fits in 22 bits whenever the three channels fit
in 32. The carry counts occupy two further words and two bits per slot.
An addition crossing a word boundary propagates into the next word. An
addition exceeding a 22-bit field signals overflow.

Gather joins each digit to its carry count and subtracts `(0, Hx, Hy)`
before converting to float. For Y and Z the joined value can legitimately
have a 33rd bit. It must equal the borrow from that subtraction. A
mismatch signals overflow. Multiple tiles can report the same overflow
safely, and every slot is read, including the outer rows and columns.

The two extra bits share a four-bit tag with a flag set on any carry.
Gather skips both upper words when the flag is clear. The clear pass
always zeros the first word and tag of every slot. It clears the upper
words in groups of 32 if any tag in the group was set. Allocation and
overflow force a full clear, since even the tags can wrap on overflow.
`tests/cpp/test_linespace.cpp` checks the integer sums and clearing on
the GPU, including the exact limit and one unit over in each channel.

## What A Deposit Is

Gathered, a ray of the hierarchy puts in each of its rows its own chord at
the row's centre, shared between the two columns next to it there in
proportion to how close each is. That is the reference: the image of a
segment is the segment, row by row, shared between columns in that way.

- **A single row is exact.** Only the sum of a row's two ends shows; it is
  rounded at random, up in proportion to its fraction. Rows drawn one by one
  are the reference, with nothing but the noise of the rounding.
- **A longer block is exact in the rows where every chord it may be drawn as
  lies between the same two columns as the segment.** In the others the light
  is spread a little wider than the reference, never by more than a pixel and
  never changing its amount or where its middle is. So the chords are kept as
  close to the segment as they can be: the two ends are rounded opposite ways
  with one random number, which turns the chord about the middle of the block
  (where it is then exact) instead of moving it aside. A block within a
  column of the diagonal has no room for that, a chord turned further being
  longer than the hierarchy holds; both its ends take the same shift.
- **The spread is harmless unless neighbouring rays repeat it in step**, which
  the rays leaving one point do: it depends on where a block's ends fall
  between columns, and among such rays that repeats every (distance / block
  length) columns. Where the spread changes within its own reach, what it
  moves out of a pixel is not made up by the neighbours. The result is spokes
  around the point, as deep as (block length / distance) squared, and a
  dotted line along each diagonal, where one hierarchy's rays end and their
  spread has nothing to meet.

The rays that pass through one point are those of a lamp, of its image in a
mirror or through a lens, and those that touch a caustic at one place. The
tracer knows which: every ray carries the curvature of the wavefront of the
rays it travels with, which is one over the distance behind it at which it
meets them. That distance starts at zero at a point light, grows with the
path, and changes at each surface by the mirror law or Snell's law and the
curvature of the surface there, exactly (ray differentials, reduced in two
dimensions to one number). `tests/test_optics.py` checks it against where
traced neighbours cross. A sharp spectral line keeps a wavefront of
its own after refraction, including in a mixture with broader lines.
After dispersion over a continuous spectrum or scattering, neighbours
differ in a second way. The renderer then stops using the focus to
choose blocks and thin the fan.

Every segment is recorded with that distance, and for one whose ray has a
meeting point (its focus), wherever on its line that is:

- a block is no longer than an eighth of its distance from the focus;
- a steep block, whose spread is the widest, is no longer than about a 32nd
  of that distance (between a 16th and a 48th, drawn per segment, so that the
  first steep blocks of a fan do not all start in one row, which left a dot
  on the diagonal there). Towards the diagonal the blocks get shorter, down
  to single rows, and the spread fades out instead of ending at an edge;
- a ray is not drawn all the way to its focus. The pixels next to one are
  crossed by hundreds of times the rays that reach a pixel across the image,
  and writing them is what the two rules above cost. Of the rays through a
  block at distance d, d in 128 are drawn, that much brighter, and all of
  them beyond 128 rows: the same image, with as many rays to a pixel next to
  a lamp as there are 128 rows away from it. The rays drawn are those whose
  number is under that share, and the number is a coordinate of the same
  low-discrepancy point that gave the ray its direction, so they are spread
  as evenly among their neighbours as all the rays are. Next to a lamp the
  noise is then what it is across the image, not what picking rays at random
  would make it.

Both samplers keep at least one eighth of those rays. A retained
ray then carries at most eight times its ordinary weight from this step.
This trades extra deposits within 16 rows of the focus for less noise
near lamps and caustics. The fast skip over whole blocks uses the same
lower bound as the individual row test.

The same coordinate also chooses the chord, whichever method traced
the segment. A block with retention probability `p` is drawn
when the ray's coordinate `u` is below `p`. Given that choice, `u/p` is
uniform on the unit interval. Using it instead of a fresh draw for each
block stratifies chord choices across nearby rays, and correlates the
choices along one ray. The block lengths, retention probabilities and
fixed-point rounding rule are unchanged.

Measured against the reference (512 pixels square, 40 million rays, two
frames with different noise; what the two errors share is pattern, the rest
noise), around a point light in an empty image:

| | Pattern, rms | Along the diagonals, largest |
| --- | --- | --- |
| Ends rounded independently, blocks to a quarter of the distance | 0.3 to 1.0 % | 2 to 8.5 % |
| Ends rounded opposite ways, with the three rules above | 0.01 to 0.14 % | 0.4 to 1.0 % (the noise of the measure) |

and above a lamp 3 to 100 pixels from a flat mirror, where half the light is
that of its image: 0.2 to 0.9 % with the rules applied to the lamp's own rays
only, 0.03 to 0.15 % applied by focus. The pattern that remains is under the
noise of such a frame; `tests/test_light_transport.py` holds it there for
both.

## Accuracy And Speed

Against the exact image of the same rays (`exact_light`), 200 000 rays at
480x270, for the accuracy column. The times are a frame at authored settings
(10 million rays, depth 12) at 1920x1080 and 3840x2160 on an Intel Iris Xe,
from `tools/bench.py`. PSNR is taken on the light itself (`read_light`) after
a fixed display curve.

| Scene | Against the exact image | 1920x1080 | 3840x2160 |
| --- | --- | --- | --- |
| crystal_field | 43.8 dB | 4.9 s | 10.0 s |
| diamond | 48.7 dB | 8.3 s | 16.3 s |
| double_slit | 46.1 dB | 2.2 s | 4.1 s |
| fiber | 40.1 dB | 1.7 s | 2.9 s |
| lens | 38.2 dB | 8.4 s | 15.4 s |
| mirror_box | 49.1 dB | 8.0 s | 15.4 s |
| mirrors | 48.8 dB | 5.0 s | 9.5 s |
| prism | 39.0 dB | 1.7 s | 3.1 s |
| ring | 46.0 dB | 6.7 s | 12.7 s |
| three_spheres | 47.9 dB | 7.7 s | 14.7 s |
| twin_prisms | 36.0 dB | 6.7 s | 13.0 s |

What separates line space from the exact image is that a line is one pixel
wide wherever it falls across the pixels, and that its position across its
width is rounded to a whole pixel, at random so that it is right on average.
It shows most where very bright beams have sharp edges (lens, twin_prisms),
and with few rays, which leave single lines: prism is 35 dB at 40 000 rays.

Total light is that of the exact image to 0.01 % away from the edge of the
frame. In the last row of pixels a line a pixel wide falls partly outside, so
a scene with walls along its frame has 0.1 % less in all.

`tests/test_light_transport.py` holds line space to these on prism, lens and
twin_prisms at 40 000 rays.

## Cost

- The two slot buffers and intermediate image occupy 606 MB at 1920×1080
  and 2.42 GB at 3840×2160. The buffers have one orientation each. If
  allocation fails, the session raises an error and the GUI waits for
  a smaller canvas.
- With eight bands or more the first band records each clipped segment's
  first and last band in one word. Subsequent bands scan these words and
  skip misses before loading segment data. The original overlap test still
  runs on survivors. Band numbers also seed random rounding and stay the
  same. The index grows with batch capacity, up to 64 MB for a 640 MB
  segment buffer, and is reused until the canvas is released.
- In the original Iris Xe measurements with three full words updated
  separately, at 1080p tracing, depositing and the gather took
  0.45 s, 1.1 s and 0.08 s on prism, and 1.4 s, 3.5 s and 0.09 s on mirrors,
  where 97 million pieces of ray make 2.5 billion deposits.
- A cache miss is expensive. The slots span hundreds of MB and a ray's
  blocks are far apart in them. Keeping the first words in their own plane
  makes most writes land in a third of that space. The tracer also goes
  through the rays of a batch in an order
  that keeps neighbours together (`ray_of` in `trace.comp`): what they write
  then lies together too, and deposits take 1.4 to 2 times less than with the
  same rays in no order. A narrow beam gains nothing: all its rays are
  neighbours already.
- The slots are also far more memory than the GPU reaches at once: writes at
  random over more than a few hundred megabytes take several times as long
  each (measured: 1.2 ns a deposit within 300 MB, 5 to 10 ns over the 2.4 GB
  of a 3840x2160 image, where every block of a ray lies in a memory page of
  its own). So the segments are gone through once for every band of rows,
  each time writing only the blocks in that band (`band_cells` in
  `linespace.cpp`: on an Iris Xe 1.5 million start cells, about 200 MB of
  slots; two bands at 1920x1080, six or eight at 3840x2160). The image is the
  same. An NVIDIA card gets bands of 0.2 million: on an RTX 4090 a frame at
  1920x1080 takes 3.5 to 4.6 times less than with 1.5 million. What follows
  was measured on the Iris Xe. At
  3840x2160 a frame takes 3 to 5 times less for it (mirrors: 46 s to 9.5 s),
  and twice what it does at 1920x1080, as the number of deposits says it
  should. At 1920x1080 scenes whose rays go every way take up to 1.8 times
  less; a single narrow beam pays for the second pass (fiber: a tenth more).
- `tools/bench.py` times every scene and says what the time went to;
  `lpt2d-cli --profile times` and `RenderSession(w, h, profile="times")`
  with `profile()` give the same split for one render. `counts` also counts
  the pieces and the deposits, with a deposit shader that is slower for it:
  its times are not those of a render.
- A GPU submission that runs for many seconds can be cancelled by the driver,
  which used to leave a near-empty frame with no error. The session bounds
  each submission, waits for it, and raises if the GPU reports a reset.

## Design Notes Worth Keeping

Measured on the Iris Xe; see `OPTIMIZATION_LOG.md` for the numbers.

- Deposits are bound by memory access, not arithmetic. Top-level rays of 16
  rows are the best compromise between 8 and 32 (measured again with rays in
  order: 32 rows take 1.7 times as long, 8 rows 1.2 times), and storing the
  offsets of one start cell next to each other beats storing one offset per
  plane.
- In the global slot buffers, storing all levels of an image tile
  together was about five times slower. The tiled gather leaves that
  storage in level order.
  Ordering start cells by column instead of by row was 0 to 30% slower.
- Lines are not widened. An earlier version widened them towards the three
  pixels of the quads it was then scored against, and ended segments on whole
  rows; against the exact image both lose several dB.
- Block ends are rounded at random, not to the nearest column. Nearest
  puts a single line closer to where it belongs, but its error is then the
  same for every ray that falls the same way between columns, which is a
  pattern and not noise.
- Of the ways to round two ends at random, opposite ways is the one that
  keeps the chord nearest the segment. Independently spreads the light about
  twice as far, one shift for both ends four times. Drawing a chord again
  when it came out longer than the hierarchy holds, as an earlier version
  did, favoured the short ones and left a dotted line along the diagonals.
- Rules that differ from one ray to its neighbour are worse than the spread
  they are meant to reduce: making blocks shorter towards the diagonal, or
  only the steep ones, moved the pattern to wherever the rule changed and
  made it deeper. What changes with the rows alone (the block length with
  distance) leaves none, and neither does what changes by chance from ray to
  ray (whether a block is steep).
- The deposits next to a focus are the expensive ones: every ray through it
  writes the same few slots, and short blocks are many writes. Thinned as
  above, treating every focus costs the scenes whose light is dispersed
  nothing measurable (their refracted rays have none), and a scene of plain
  mirrors and point lights, where every reflection is the sharp image of a
  lamp, about a sixth more deposit time (mirrors: 7.0 s to 8.2 s).
- Steep blocks were first forbidden outright for a segment with a focus,
  however far away. That cost mirrors 60 % and was no better: bounded by
  distance as the other blocks are, they leave less along the diagonals far
  from the focus than single rows did.
- Picking the rays to draw by a random number instead of the ray's own
  low-discrepancy number tripled the noise next to a lamp.
- The buffer is cleared in a compute pass. `glClearBufferData` runs on the CPU
  in Mesa and took 240 ms for 600 MB, three times the rest of the gather.
  Neighbouring GPU threads clear consecutive groups of four words in the
  first plane. Each thread also owns a group of 32 slots in the other planes.
- Finer hierarchies buy little: in a NumPy model, columns at half a pixel halve
  the single-line error for four times the memory, and running rays between
  row centres instead of row boundaries gains 0.6 dB.
- Radiance cascades as a renderer, in place of the tracer, cannot express
  mirrors or refraction: they resolve direction finely only far from a point.
