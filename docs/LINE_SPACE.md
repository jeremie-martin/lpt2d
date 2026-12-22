# Line-Space Accumulation

The stage that turns traced ray segments into pixels. It is the default in
`RenderSession` and the CLI. The alternative, one blended quad per segment, is
kept as `line_space=False` / `--quads`, and is what the GUI draws: line space
has not been wired into its progressive preview.

```python
session = _lpt2d.RenderSession(width, height)                     # line space
session = _lpt2d.RenderSession(width, height, line_space=False)   # quads
session.uses_line_space   # False if the GPU could not hold the buffers
```

Both draw the same rays. Neither is the reference for the other: each is
judged against the exact image of those rays, obtained by drawing them at four
times the resolution and averaging down.

## How It Works

1. **Deposit** (`linespace_deposit.comp`). A segment is clipped to the image.
   Along its major axis, the rows it covers completely are cut into O(log
   length) blocks whose lengths are powers of two, and each block adds the
   segment's colour to one slot of a hierarchy of rays. The rows it covers
   partly, at its two ends, are added one by one with the fraction covered, so
   a segment deposits exactly its length. A ray of level L spans L rows and
   ends D columns from where it starts, with |D| <= L. There are two
   hierarchies: one for lines closer to vertical, one for lines closer to
   horizontal. Each end of a block goes to one of its two neighbouring columns
   at random, in proportion to how close it is. A block gives all its rows one
   colour, so a segment that fades along its length (absorption) is not drawn
   as a fade: it is drawn at its full colour in eight equal shares, each of
   which stops at a random point, placed so that the share still going at any
   distance is the exponential on average. That is exact in the mean, leaves
   no steps that line up from ray to ray, and costs a few stretches however
   strong the absorption.
2. **Gather** (`linespace_gather.comp`). From the longest rays down, every ray
   hands its weight to its two half-length rays, until single rows remain. This
   is the downward pass of Holographic Radiance Cascades (Freeman, Sannikov,
   Margel, arXiv:2505.02041) in the transposed form of Reciprocal HRC (O. Reed,
   2026), with nothing in the way of the rays. It runs in place in the slot
   buffer and its cost depends on the image size only.
3. **Add**. The single-row rays are lines one pixel wide. They are written to
   an image and added to the accumulation buffer (`linespace_resolve.frag`).
   Everything after that (normalisation, tone mapping, analysis) is shared with
   the quads.

Slots are 32-bit fixed point. The hierarchy is gathered once per frame, or every
16 million rays if a frame has more. A gather is reported on stderr if any slot
overflowed, and later frames get more headroom.

## Accuracy And Speed

Against the same rays drawn as quads at four times the resolution and averaged
down. 2M rays at 480x270 for the accuracy columns; authored settings at
1920x1080 for the times (whole CLI run, Intel Iris Xe). PSNR is taken on the
light itself (`read_light`) after a fixed display curve.

| Scene | Quads | Line space | Quads time | Line-space time |
| --- | --- | --- | --- | --- |
| crystal_field | 42.4 dB | 49.1 dB | 51 s | 10.2 s |
| diamond | 47.8 dB | 55.8 dB | 129 s | 10.9 s |
| double_slit | 45.9 dB | 52.7 dB | 30 s | 2.8 s |
| fiber | 40.5 dB | 48.9 dB | 11 s | 2.5 s |
| lens | 35.3 dB | 44.0 dB | 124 s | 7.5 s |
| mirror_box | 48.4 dB | 56.6 dB | 129 s | 11.2 s |
| mirrors | 45.3 dB | 50.9 dB | 58 s | 7.6 s |
| prism | 41.8 dB | 47.3 dB | 16 s | 2.2 s |
| ring | 45.4 dB | 51.6 dB | 92 s | 9.7 s |
| three_spheres | 47.0 dB | 53.9 dB | 116 s | 12.6 s |
| twin_prisms | 34.3 dB | 38.0 dB | 81 s | 6.2 s |

The quads lose to their own width: a line is drawn three pixels wide, which
blurs every edge. Line space draws it one pixel wide. What separates line
space from the exact image is that a line's position across its width is
rounded to a whole pixel, at random so that it is right on average; it shows
most where very bright beams have sharp edges (lens, twin_prisms).

Total light agrees with the exact image to 0.1 % for line space and 0.3 % for
quads (a little is rounded off the edge of the image).

`tests/test_light_transport.py` holds line space to 40 dB on prism and lens and
to within 1 dB of the quads or better.

## Cost

- GPU memory: about 600 MB at 1920x1080 and 2.4 GB at 3840x2160, in one buffer
  per orientation. If a buffer cannot be allocated the session prints a
  warning, draws quads, and reports `uses_line_space == False`.
- Time is in the deposits: on prism at 1080p, tracing takes 0.24 s,
  depositing 1.4 s and the gather 0.08 s. A white ray writes three channels
  per deposit.
- At 3840x2160 on the Iris Xe each deposit is several times slower than at
  1080p and timings vary between runs; the cause is not established.
- `LPT2D_LINESPACE_PROFILE=1` prints segment and deposit counts and the time
  spent tracing, depositing and gathering when the session closes.
- A GPU submission that runs for many seconds can be cancelled by the driver,
  which used to leave a near-empty frame with no error. The session bounds
  each submission, waits for it, and raises if the GPU reports a reset.

## Design Notes Worth Keeping

Measured on the Iris Xe; see `OPTIMIZATION_LOG.md` for the numbers.

- Deposits are bound by memory access, not arithmetic. Top-level rays of 16
  rows are the best compromise between 8 and 32, and storing the offsets of one
  start cell next to each other beats storing one offset per plane.
- Grouping every level of an image tile together was about five times slower.
  Ordering start cells by column instead of by row was 0 to 30% slower.
- Lines are not widened. An earlier version widened them towards the quads'
  three pixels and ended segments on whole rows, because it was scored
  against the quads; against the exact image both lose several dB.
- Block ends are rounded at random, not to the nearest column. Nearest
  puts a single line closer to where it belongs (mirrors: 55.9 dB against
  50.9), but rays leaving one point in nearly the same direction then share a
  line of the hierarchy, and every point light is surrounded by spokes.
- Random rounding alone does not remove the spokes. How a block's light is
  spread across its line depends on the fraction of a column its slope leaves
  over, which among rays from one point repeats every (distance / block
  length) columns: a few pixels, close to a light. Depositing row by row
  shows none. So the first segment of a ray from a point source, which the
  tracer marks in the record, uses blocks no longer than a quarter of their
  distance from that point: about ten more deposits for those segments only.
  Doing it for every segment nearly tripled the deposit time on mirrors.
- The two ends are rounded independently. One shift shared by both ends, or
  an exact start with a randomly rounded slope, left stronger spokes or block
  edges. An offset longer than the block is drawn again rather than cut
  short, which gathered light along the diagonals; a very faint dotted
  diagonal through point lights is what is left of that.
- The buffer is cleared in a compute pass. `glClearBufferData` runs on the CPU
  in Mesa and took 240 ms for 600 MB, three times the rest of the gather.
- Finer hierarchies buy little: in a NumPy model, columns at half a pixel halve
  the single-line error for four times the memory, and running rays between
  row centres instead of row boundaries gains 0.6 dB.
- Radiance cascades as a renderer, in place of the tracer, cannot express
  mirrors or refraction: they resolve direction finely only far from a point.
  `experiments/rhrc/` keeps that solver and its comparison with lpt2d.
