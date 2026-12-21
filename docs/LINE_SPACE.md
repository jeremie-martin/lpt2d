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

The GUI always draws quads: line space pays a fixed cost per displayed frame
that an interactive preview cannot afford.

## When It Helps

The default pipeline draws every segment as a blended quad, so a frame costs
rays x segment length x line width. Line space costs a few memory writes per
segment plus a fixed pass over the image.

- Long renders (millions of rays at 1080p): 5 to 20 times faster on the authored
  scenes; see the table below.
- Short renders: the fixed pass (about 0.35 s at 1080p on an Iris Xe) dominates.
  Below roughly one million rays at 1080p, quads are faster.
- Sparse renders: below about 100k rays at 1080p the random rounding of line
  positions is visible as noise.

## How It Works

1. **Deposit** (`linespace_deposit.comp`). Each segment is cut along its major
   axis into O(log length) pieces whose lengths are powers of two, and each
   piece adds its colour to one slot of a hierarchy of rays. A ray of level L
   spans L rows and ends D columns from where it starts, with |D| <= L. There
   are two hierarchies: one for lines closer to vertical, one for lines closer
   to horizontal. Column positions are rounded at random so that the expected
   position is exact.
2. **Gather** (`linespace_gather.comp`). From the longest rays down, every ray
   hands its weight to its two half-length rays, until single rows remain; those
   are written to an image. This is the downward pass of Holographic Radiance
   Cascades (Freeman, Sannikov, Margel, arXiv:2505.02041) in the transposed form
   of Reciprocal HRC (O. Reed, 2026), with nothing in the way of the rays. It
   runs in place in the slot buffer and its cost depends on the image size only.
3. **Widen** (`linespace_resolve.frag`). A five-tap kernel widens the
   one-pixel lines towards the quad cross-section, and the result is added to
   the normal accumulation buffer. Everything after that (normalisation, tone
   mapping, analysis) is shared with the default pipeline.

Slots are 32-bit fixed point. The hierarchy is gathered once per frame, or every
16 million rays if a frame has more. A gather is reported on stderr if any slot
overflowed, and later frames get more headroom.

## Fidelity

Measured against the default pipeline with the same rays, 1920x1080, authored
ray counts, Intel Iris Xe (`experiments/rhrc/compare_linespace.py`):

| Scene | Quads | Line space | Speedup | PSNR | SSIM | Largest pixel difference |
| --- | --- | --- | --- | --- | --- | --- |
| crystal_field | 36.0 s | 6.7 s | 5.4x | 51.6 dB | 0.9964 | 50 |
| diamond | 93.3 s | 7.0 s | 13.2x | 49.8 dB | 0.9953 | 39 |
| double_slit | 20.2 s | 1.3 s | 15.1x | 54.5 dB | 0.9974 | 19 |
| fiber | 7.2 s | 1.2 s | 5.9x | 50.1 dB | 0.9982 | 67 |
| lens | 92.8 s | 4.7 s | 19.8x | 43.7 dB | 0.9925 | 79 |
| mirror_box | 90.5 s | 6.9 s | 13.0x | 50.0 dB | 0.9951 | 31 |
| mirrors | 40.8 s | 4.6 s | 8.9x | 47.9 dB | 0.9964 | 49 |
| prism | 10.8 s | 0.8 s | 13.2x | 55.1 dB | 0.9977 | 18 |
| ring | 62.0 s | 5.9 s | 10.6x | 52.8 dB | 0.9971 | 31 |
| three_spheres | 82.1 s | 6.5 s | 12.5x | 51.3 dB | 0.9958 | 24 |
| twin_prisms | 54.0 s | 3.7 s | 14.7x | 43.4 dB | 0.9968 | 182 |

Every scene gets the `warn` verdict of `evaluation` (PSNR at least 40 dB, SSIM
at least 0.98).

Total light is conserved: mean luminance agreed within 0.1% on the three scenes
where it was compared. The differences are in single pixels at the edges of
beams far brighter than their surroundings, and where segments end on surfaces.

No scene reaches the `pass` verdict (PSNR 45 dB, SSIM 0.995, no pixel off by
more than 10), and none can with this method. The quad cross-section is sampled
at pixel centres from the exact sub-pixel position of each line. A hierarchy at
pixel resolution can only mix lines that sit on whole pixels, so what it
reproduces is the cross-section averaged over sub-pixel positions. For a single
line the best achievable match is within about 30% of the peak at the worst
pixel; over many rays this averages out, except where a beam is bright enough
for one pixel of its edge to matter.

## Cost

- GPU memory: about 600 MB at 1920x1080; it grows with the pixel count. If the
  buffer cannot be allocated the session falls back to quads and says so. On the
  Iris Xe, whose buffers are limited to 2 GB, that happens at 3840x2160.
- Fixed time per frame: about 0.35 s at 1080p on an Iris Xe.
- `LPT2D_LINESPACE_PROFILE=1` prints segment and deposit counts and the time
  spent tracing, depositing and gathering when the session closes.

## Design Notes Worth Keeping

Measured on the Iris Xe; see `OPTIMIZATION_LOG.md` for the numbers.

- Deposits are bound by memory access, not arithmetic. Top-level rays of 16
  rows beat both 8 and 32, and storing the offsets of one start cell next to
  each other beats storing one offset per plane.
- Grouping every level of an image tile together was about five times slower.
- A widening kernel with negative taps fits the quad cross-section better on
  average but leaves dark fringes beside very bright beams.
- Depositing every outcome of the random rounding removes its noise at twice
  the deposit cost, for a few tenths of a dB at production ray counts.
- Radiance cascades as a renderer, in place of the tracer, cannot express
  mirrors or refraction: they resolve direction finely only far from a point.
  `experiments/rhrc/` keeps that solver and its comparison with lpt2d.
