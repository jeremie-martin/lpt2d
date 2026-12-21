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

- Long renders (millions of rays at 1080p): 7 to 21 times faster on the authored
  scenes; see the table below.
- Short renders: the fixed pass is about 0.08 s at 1080p on an Iris Xe, so line
  space is ahead from roughly 100k rays (prism: 0.10 s against 0.20 s at 200k
  rays; 0.09 s against 0.06 s at 50k).
- Sparse renders: the random rounding of line positions shows as noise until
  there are enough rays to average it. On prism and mirrors the match with
  quads is 48-51 dB at 1M rays, 42-46 dB at 200k and 37-40 dB at 50k.

## How It Works

1. **Deposit** (`linespace_deposit.comp`). The rows a segment covers along its
   major axis (those whose centre it reaches) are cut into O(log length) blocks
   whose lengths are powers of two, and each block adds the segment's colour to
   one slot of a hierarchy of rays. A ray of level L spans L rows and ends D
   columns from where it starts, with |D| <= L. There are two hierarchies: one
   for lines closer to vertical, one for lines closer to horizontal. Column
   positions are rounded at random so that the expected position is exact.
2. **Gather** (`linespace_gather.comp`). From the longest rays down, every ray
   hands its weight to its two half-length rays, until single rows remain. This
   is the downward pass of Holographic Radiance Cascades (Freeman, Sannikov,
   Margel, arXiv:2505.02041) in the transposed form of Reciprocal HRC (O. Reed,
   2026), with nothing in the way of the rays. It runs in place in the slot
   buffer and its cost depends on the image size only.
3. **Widen and add**. The single-row rays give lines one pixel wide. Still in
   line space, each is widened across its rays towards the quad cross-section
   (a three-tap kernel), written to an image, and added to the normal
   accumulation buffer (`linespace_resolve.frag`). Everything after that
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
| crystal_field | 36.0 s | 4.8 s | 7.5x | 51.6 dB | 0.9961 | 62 | warn |
| diamond | 93.3 s | 6.4 s | 14.6x | 50.4 dB | 0.9948 | 43 | warn |
| double_slit | 20.2 s | 1.3 s | 15.8x | 55.8 dB | 0.9975 | 9 | pass |
| fiber | 7.2 s | 0.9 s | 8.3x | 55.0 dB | 0.9981 | 12 | warn |
| lens | 92.8 s | 4.3 s | 21.5x | 44.6 dB | 0.9933 | 79 | warn |
| mirror_box | 90.5 s | 6.3 s | 14.4x | 50.6 dB | 0.9944 | 48 | warn |
| mirrors | 40.8 s | 3.9 s | 10.5x | 52.2 dB | 0.9965 | 42 | warn |
| prism | 10.8 s | 0.7 s | 14.7x | 55.9 dB | 0.9977 | 9 | pass |
| ring | 62.0 s | 4.9 s | 12.6x | 53.4 dB | 0.9969 | 26 | warn |
| three_spheres | 82.1 s | 5.9 s | 14.0x | 51.8 dB | 0.9952 | 25 | warn |
| twin_prisms | 54.0 s | 3.3 s | 16.5x | 44.4 dB | 0.9968 | 133 | warn |

The verdicts are those of `evaluation`: `pass` needs PSNR 45 dB, SSIM 0.995 and
no pixel off by more than 10; `warn` needs PSNR 40 dB and SSIM 0.98.

Total light is conserved on average: a segment deposits its colour on every row
whose centre it reaches, as the quads do. The differences are in single pixels
at the edges of regions far brighter than their surroundings: saturated beams,
and walls that enclose trapped light. `examples/python/beam_chamber_starter.py`
is the worst case seen: its chamber is saturated far beyond white, the
one-pixel rim along its walls differs, and frame 0 scores 33.5 dB.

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

- GPU memory: about 600 MB at 1920x1080; it grows with the pixel count. If the
  buffer cannot be allocated the session falls back to quads and says so. On the
  Iris Xe, whose buffers are limited to 2 GB, that happens at 3840x2160.
- Fixed time per frame: about 0.08 s at 1080p on an Iris Xe.
- `LPT2D_LINESPACE_PROFILE=1` prints segment and deposit counts and the time
  spent tracing, depositing and gathering when the session closes.

## Design Notes Worth Keeping

Measured on the Iris Xe; see `OPTIMIZATION_LOG.md` for the numbers.

- Deposits are bound by memory access, not arithmetic. Top-level rays of 16
  rows are the best compromise between 8 and 32, and storing the offsets of one
  start cell next to each other beats storing one offset per plane.
- Grouping every level of an image tile together was about five times slower.
- A widening kernel with negative taps fits the quad cross-section better on
  average but leaves dark fringes beside very bright beams.
- Widening must not act along the rays, and segments must end on whole rows
  chosen by their centres. A kernel applied to the finished image, with end
  rows weighted by how much of them the segment covers, carried light a pixel
  past every surface and scored up to 5 dB lower.
- Depositing every outcome of the random rounding removes its noise at twice
  the deposit cost, for a few tenths of a dB at production ray counts.
- The buffer is cleared in a compute pass. `glClearBufferData` runs on the CPU
  in Mesa and took 240 ms for 600 MB, three times the rest of the gather.
- Finer hierarchies buy little: in a NumPy model, columns at half a pixel halve
  the single-line error for four times the memory, and running rays between
  row centres instead of row boundaries gains 0.6 dB.
- Radiance cascades as a renderer, in place of the tracer, cannot express
  mirrors or refraction: they resolve direction finely only far from a point.
  `experiments/rhrc/` keeps that solver and its comparison with lpt2d.
