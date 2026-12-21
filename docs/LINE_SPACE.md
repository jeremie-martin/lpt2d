# Line-Space Accumulation

An optional replacement for the stage that turns traced ray segments into
pixels. Tracing is untouched: reflection, refraction, dispersion, materials and
spectral colour are exactly what the default pipeline computes. Only the
drawing changes, and with it the cost of a frame.

It is opt-in. The default pipeline remains the fidelity reference
(see `OPTIMIZATION_LOG.md`, "Current Guidance").

## Use

```python
session = _lpt2d.RenderSession(width, height, line_space=True)
```

```bash
./build/lpt2d-cli --scene scenes/prism.json --output render.png --line-space
```

The GUI always draws quads; line space has not been wired into its
progressive preview.

## When It Helps

The default pipeline draws every segment as a blended quad, so a frame costs
rays x segment length x line width. Line space costs a few memory writes per
segment plus a fixed pass over the image.

- Long renders (millions of rays at 1080p): 8 to 22 times faster on the authored
  scenes; see the table below.
- Short renders: the fixed pass is about 0.08 s at 1080p on an Iris Xe, so line
  space is ahead from roughly 100k rays (prism: 0.10 s against 0.20 s at 200k
  rays; 0.09 s against 0.06 s at 50k).
- Sparse renders: a single ray's line can sit up to half a pixel from where
  the quad would be, which only averages out over many rays. On prism and
  mirrors the match with quads is 48-52 dB at 1M rays, 43-47 dB at 200k and
  37-41 dB at 50k.

## How It Works

1. **Deposit** (`linespace_deposit.comp`). The rows a segment covers along its
   major axis (those whose centre it reaches) are cut into O(log length) blocks
   whose lengths are powers of two, and each block adds the segment's colour to
   one slot of a hierarchy of rays. A ray of level L spans L rows and ends D
   columns from where it starts, with |D| <= L. There are two hierarchies: one
   for lines closer to vertical, one for lines closer to horizontal. Each end
   of a block goes to the nearest column.
2. **Gather** (`linespace_gather.comp`). From the longest rays down, every ray
   hands its weight to its two half-length rays, until single rows remain. This
   is the downward pass of Holographic Radiance Cascades (Freeman, Sannikov,
   Margel, arXiv:2505.02041) in the transposed form of Reciprocal HRC (O. Reed,
   2026), with nothing in the way of the rays. It runs in place in the slot
   buffer and its cost depends on the image size only.
3. **Widen and add**. The single-row rays give lines one pixel wide. Still in
   line space, each ray shares part of its weight with a neighbour on either
   side, at right angles to its own direction, which brings the lines towards
   the quad cross-section and ends segments square as quads do. The result is
   written to an image and added to the normal accumulation buffer (`linespace_resolve.frag`). Everything after that
   (normalisation, tone mapping, analysis) is shared with the default pipeline.

Slots are 32-bit fixed point. The hierarchy is gathered once per frame, or every
16 million rays if a frame has more. A gather is reported on stderr if any slot
overflowed, and later frames get more headroom.

## Fidelity

Measured against the default pipeline with the same rays, 1920x1080, authored
ray counts, Intel Iris Xe, best of several frames
(`experiments/rhrc/compare_linespace.py`):

| Scene | Quads | Line space | Speedup | PSNR | SSIM | Largest pixel difference | Verdict |
| --- | --- | --- | --- | --- | --- | --- | --- |
| crystal_field | 36.0 s | 3.5 s | 10.4x | 51.6 dB | 0.9963 | 62 | warn |
| diamond | 93.3 s | 6.4 s | 14.7x | 51.2 dB | 0.9956 | 40 | warn |
| double_slit | 20.2 s | 1.3 s | 16.1x | 56.0 dB | 0.9977 | 10 | pass |
| fiber | 7.2 s | 0.9 s | 8.3x | 55.7 dB | 0.9983 | 16 | warn |
| lens | 92.8 s | 4.3 s | 21.7x | 45.5 dB | 0.9943 | 78 | warn |
| mirror_box | 90.5 s | 6.2 s | 14.5x | 51.6 dB | 0.9953 | 43 | warn |
| mirrors | 40.8 s | 3.9 s | 10.6x | 52.4 dB | 0.9968 | 43 | warn |
| prism | 10.8 s | 0.7 s | 15.7x | 56.2 dB | 0.9979 | 10 | pass |
| ring | 62.0 s | 4.9 s | 12.6x | 53.5 dB | 0.9972 | 26 | warn |
| three_spheres | 82.1 s | 5.8 s | 14.1x | 52.5 dB | 0.9958 | 30 | warn |
| twin_prisms | 54.0 s | 3.2 s | 16.8x | 45.7 dB | 0.9973 | 139 | warn |

The verdicts are those of `evaluation`: `pass` needs PSNR 45 dB, SSIM 0.995 and
no pixel off by more than 10; `warn` needs PSNR 40 dB and SSIM 0.98.

Total light is conserved on average: a segment deposits its colour on every row
whose centre it reaches, as the quads do. The differences are in single pixels
at the edges of regions far brighter than their surroundings: saturated beams,
and walls that enclose trapped light. Two cases outside the table show the
limit:

- `examples/python/beam_chamber_starter.py`, frame 0, 960x540: 35.7 dB, SSIM
  0.982. Its chamber is saturated far beyond white and the one-pixel rim along
  its walls differs.
- One zero-width ray bouncing in a mirror box, so that all the light of the
  frame sits on a few lines: 16 to 25 dB depending on exposure. Saturated
  lines show the full footprint of the method, 4 to 5 pixels wide against the
  quads' 3.

Most scenes cannot reach `pass`, and no change within this method will get them
there. The quad cross-section is sampled at pixel centres from the exact
sub-pixel position of each line. A hierarchy at pixel resolution can only mix
lines that sit on whole pixels, so what it reproduces is the cross-section
averaged over sub-pixel positions. For a single line the best achievable match
is within about 30% of the peak at the worst pixel; over many rays this averages
out, except where light is bright enough for one pixel of its edge to matter.

In one respect line space is the more exact of the two: every ray deposits the
same energy per unit length. A quad's energy depends on where the line falls
between pixel centres, from 2.00 to 2.48 per pixel of length for an
axis-aligned line (2.25 on average).

## Cost

- GPU memory: about 600 MB at 1920x1080 and 2.4 GB at 3840x2160, in one buffer
  per orientation. If a buffer cannot be allocated the session falls back to
  quads and says so.
- Above 1080p the gain shrinks on the Iris Xe, and at 3840x2160 it is not
  dependable. With the same 10M rays, prism takes 0.7 s at 1080p (15.7x faster
  than quads). At 3840x2160 the image is as close (55.6 dB, `pass`), but the
  same build took 12 s in some runs and 34 s in others, against 38 s for
  quads; mirrors took 69 s and 133 s against 144 s. Each deposit gets slower
  as the buffers grow (0.9 ns at 1080p, 2.4 ns at 1440p, 7.6 ns or more at
  2160p on prism). The cause is not established.
- Fixed time per frame: about 0.08 s at 1080p on an Iris Xe.
- `LPT2D_LINESPACE_PROFILE=1` prints segment and deposit counts and the time
  spent tracing, depositing and gathering when the session closes.

## Design Notes Worth Keeping

Measured on the Iris Xe; see `OPTIMIZATION_LOG.md` for the numbers.

- Deposits are bound by memory access, not arithmetic. Top-level rays of 16
  rows are the best compromise between 8 and 32, and storing the offsets of one
  start cell next to each other beats storing one offset per plane.
- Grouping every level of an image tile together was about five times slower.
  Ordering start cells by column instead of by row was 0 to 30% slower.
- A widening kernel with negative taps fits the quad cross-section better on
  average but leaves dark fringes beside very bright beams.
- Segments must end on whole rows chosen by their centres, and widening must
  act at right angles to each ray. A kernel applied to the finished image,
  with end rows weighted by how much of them the segment covers, carried light
  a pixel past every surface and scored up to 5 dB lower; widening straight
  across the columns scored 2 dB lower on the beam chamber.
- Rounding block ends to the nearest column beats rounding them at random.
  Random rounding makes the expected position exact but blurs lines by a
  further pixel and adds noise: about 1 dB lower at low ray counts, the same
  or lower at high ones.
- The buffer is cleared in a compute pass. `glClearBufferData` runs on the CPU
  in Mesa and took 240 ms for 600 MB, three times the rest of the gather.
- Finer hierarchies buy little: in a NumPy model, columns at half a pixel halve
  the single-line error for four times the memory, and running rays between
  row centres instead of row boundaries gains 0.6 dB.
- Radiance cascades as a renderer, in place of the tracer, cannot express
  mirrors or refraction: they resolve direction finely only far from a point.
  `experiments/rhrc/` keeps that solver and its comparison with lpt2d.
