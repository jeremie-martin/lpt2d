# The Denoiser

`trace.denoise` shows the light of a few hundred thousand rays about as many
more rays would give it. A new shot has it on, and a
file that does not say has it off, so shots saved before there was one look as they
did. It is `--denoise` and `--no-denoise`, `TraceDefaults(denoise=...)`, and "Denoise" in the
GUI's Shot tab. Off, a frame has the same bytes as without it.

It changes only what the look is applied to. What was traced stays:
`read_light()` returns it, `read_light(exposure)` returns it denoised.
Measure with the first. What the denoiser shows is a good guess.

## What it reads

Noise here is thin straight lines, one for each ray, and so is much of what is
not noise: the edge of a beam, a ray in glass, a caustic. The picture alone does
not tell them apart. Two things that the renderer knows do:

- **How noisy the light must be.** One ray brings a known amount to the pixels
  it crosses, so the variance of a pixel is its light times that amount, times
  a factor for the scene that stays the same whatever the ray count (0.15 to
  0.85; 0.4 is used). Nothing has to be measured and no ray is traced twice.
- **Where the bodies end.** A number for the bodies each pixel is in, drawn from
  the same geometry as the fills.

It works on light in units of the display's white, so it weighs differences by
what is seen of them: for another exposure it runs again, without new rays. What
is more than 60,000 times as bright as white is dimmed to that, its colour kept:
it works in half floats.

## What it does

1. Every block of 4x4 pixels becomes one cell: its light, how far each pixel is
   from the block's mean against the noise expected there, where a body ends, and
   how the spread that is found compares with the one expected.
2. A network of about ten thousand numbers reads the cells at a quarter of the
   size, an eighth and a sixteenth, and says three numbers a cell for each of six
   passes: how alike two pixels must be to be averaged, how straight a ramp must
   be, and how much passes from one body to another.
3. Six passes of nine taps average the light, each reaching twice as far as the
   one before, up to 32 pixels. A tap counts if it is like the middle, or if it and
   the one opposite lie on a straight ramp with the middle. So the light inside a
   gradient is averaged without being flattened.

The network never makes a pixel. All it can do is average too much or too
little: there are no invented shapes, and the sum of the light stays the same to
within a percent.

`src/shaders/denoise.comp` is what runs. `tools/denoiser/model.py` is the same in
PyTorch, to train it, and `tests/_denoise.py` in NumPy, which
`tests/test_denoise.py` holds the engine to.

## What it gains

64 shots that were not trained on, nor any variation of them, at 1920x1080 on an Iris Xe,
each with its own look and the default sampler, against two references of 64 million rays
(`tools/denoiser/judge.py`). The light is compared, without fills and glowing insides. Times are of the
whole frame, denoising included, and medians.

| rays | PSNR plain | denoised | pixels off by > 3 levels | denoised | ms plain | denoised | worth how many times the rays: median | a tenth of shots under | least |
|---|---|---|---|---|---|---|---|---|---|
| 125k | 30.7 | 44.7 | 80% | 13% | 56 | 72 | 24 | 13 | 5.2 |
| 250k | 33.8 | 47.2 | 71% | 8% | 75 | 96 | 21 | 12 | 4.8 |
| 500k | 36.9 | 49.7 | 58% | 4% | 118 | 138 | 18 | 10 | 3.9 |
| 1M | 40.0 | 52.2 | 41% | 3% | 204 | 222 | 15 | 9 | 3.1 |
| 2M | 43.2 | 54.7 | 24% | 1% | 440 | 380 | 14 | 8 | 2.5 |
| 4M | 46.4 | 57.2 | 11% | 1% | 806 | 717 | 12 | 7 | 2.0 |

(From 2M rays each time is of one frame, and the differences between plain and denoised are chance.)

In no shot and at no ray count was it worse than plain. What a denoised frame is worth
beyond 8 million rays is extrapolated. PSNR is enough to compare with: on 2,286 pictures, SSIM and LPIPS
named the same winner as it nine times in ten where a sampler
differed from standard by 0.3 dB or more.

Time to reach a given quality, each way with as many rays as it takes:

| PSNR | plain | denoised | faster: median | a tenth of shots under | least |
|---|---|---|---|---|---|
| 35 dB | 98 ms | 73 ms | 1.4 | 0.8 | 0.4 |
| 40 dB | 219 ms | 73 ms | 2.9 | 1.2 | 0.7 |
| 45 dB | 565 ms | 76 ms | 7.0 | 2.4 | 1.3 |
| 50 dB | 1554 ms | 138 ms | 10.0 | 4.6 | 2.1 |

(One shot did not reach 45 dB and two not 50 dB with 4 million denoised rays. The denoised
side starts at 125k rays, more than 40 dB takes in most shots.)

Denoising adds 17 to 21 ms to a frame at 1920x1080 on the Iris Xe, 9 on a Radeon Pro
WX 3200 and 8 on an NVIDIA T600, whatever the rays. At 1280x720 the last two take 3 to 6,
and the T600 about 33 at 3840x2160.

## How many rays

A faint line and the trace of a single ray look alike, so faint detail is what the denoiser loses
first, and rays are what bring it back. Of detail thinner than 9 pixels at 1080p (17 at 4K), this much
of its contrast is left, on 24 shots against two references of 256 million rays:

| rays | 500k | 1M | 2M | 4M | 8M | 16M | 32M |
|---|---|---|---|---|---|---|---|
| 1 to 4 levels of 255, 1920x1080 | 85% | 88% | 91% | 93% | 95% | 96% | 97% |
| the same, 3840x2160 | 84% | 87% | 90% | 93% | 94% | 96% | 97% |
| the same, the worst shot, 1920x1080 | 46% | 50% | 53% | 58% | 62% | 67% | 74% |
| 4 to 16 levels, 1920x1080 | 95% | 96% | 98% | 99% | 99% | 100% | 100% |

- **To look around**: 500k to 1M.
- **A film**: 4M a frame, 8M if it is full of fine caustics, with the deterministic seed.
- **To sort many stills**: 4M to 16M.
- **A finished still**: 32M, or 16M on a slow card.

The presets of `Shot.preset` follow this: `draft` 500k, `preview` 1M, `production` 8M (a film), `final` 32M.
Over the 16 pictures of `shots/`, 32M denoised is 2 to 3 dB nearer to 400M rays than 40M undenoised, and 8M
about equals it (-1.0 to +1.4 dB).

A picture of 3840x2160 needs no more rays than one of 1920x1080: with the same number it is 0.2 to
0.6 dB behind. On an Iris Xe it takes 0.4 s with 1M rays and 0.9 s with 4M (median of three shots), and line
space holds 2.4 GB.

## Films

Seven films at 1920x1080 with turning glass, moving lamps and caustics: how much a frame differs from the one
before where it should not, in levels of 255, by pixel and in patches of 16 pixels. The films themselves
change by 4.6 and 2.8.

| rays | by pixel, plain | denoised | in patches, plain | denoised |
|---|---|---|---|---|
| 500k | 5.9 | 1.8 | 1.34 | 0.98 |
| 1M | 4.2 | 1.4 | 0.95 | 0.73 |
| 2M | 3.0 | 1.2 | 0.68 | 0.55 |
| 4M | 2.2 | 0.9 | 0.48 | 0.40 |
| 8M | 1.5 | 0.7 | 0.34 | 0.29 |

That is with `seed_mode: deterministic`, the default. With `decorrelated` the patches flicker 1.3 times as
much. One of the seven was nearly clean without the denoiser, which added up to 0.35 levels by pixel there.

Judge this on the frames, or on a film of 10 bits as `anim.render` writes it. In the calm third of two of the
films, patches of 8 pixels flicker by 0.2 and 0.7 levels at 4M rays. A file of 8 bits at CRF 18 adds 0.4 and
0.9, one of 8 bits without any loss 0.2 and 0.4, and one of 10 bits at CRF 12 0.2 and 0.4.

Mixing each finished frame with the one before and the one after where they agree takes off about a quarter of
the flicker at 4M and 5 to 10% of the error. Twice the rays do as much, and blur nothing that moves.

### For YouTube

YouTube compresses what it is given again, to some 1.5 Mbit/s in VP9 at 1080p, 4 at 1440p and 10 in 4K (medians
of 20 Shorts read by Sera Studio in October 2026; two of them had the last two). Three films put through these
rates with ffmpeg and seen at 1920x1080, in dB to frames of 48M rays. This imitates YouTube:

| uploaded | served | P65 turning | Annular | After the Rain |
|---|---|---|---|---|
| 1080p, 4M rays | 1080p | 44.0 | 39.8 | 26.6 |
| 4K, 4M | 1080p | 44.9 | 41.2 | 26.8 |
| 4K, 4M | 4K | 45.1 | 45.4 | 31.9 |
| 4K, 16M | 4K | 45.6 | 46.5 | 32.3 |

At the rate of 1080p, 48M rays are at most 0.7 dB better than 4M, 1M loses up to 2 dB, and added grain helps
nothing. What is full of fine light suffers most, whatever the rays.

Two films were then really sent, each in 2160x3840 and in 1080x1920, at 60 frames a second with 8M rays. A browser
showing a Short 982 pixels wide was given 1080p in AV1. That stream has the same rate whatever was sent, and is
as good to within a decibel, to clean frames made in 1080p and to clean frames made in 4K and reduced:

| 1080p in AV1 | rate | sent in 4K | sent in 1080p |
|---|---|---|---|
| P65 turning | 0.23 Mbit/s | 43.2 and 43.3 dB | 42.9 and 42.4 dB |
| Annular | 0.6 Mbit/s | 40.9 and 41.5 dB | 41.1 and 40.7 dB |

What was sent in 4K is also offered in 1440p and 4K, where P65 turning is at 46.1 and 47.3 dB (AV1 and VP9): that is
for who watches on a large screen or asks for it. So 1080p will do for Shorts, and 4K for a film to keep. Judge
what YouTube makes of a film after a quarter of an hour: its first streams are larger than those that stay.

On an RTX 4090 a frame of that size took 60 to 155 ms from scene to file in three films, two with 8M rays and
one with 16M: 2 to 5 minutes for 30 to 40 s at 60 frames a second. Encoding runs beside the renderer and takes 65 to 70 ms,
so below that more speed in the renderer brings nothing.

```python
anim.render(animate, timeline, "short.mp4", settings=Shot.preset("final", width=1080, height=1920, rays=8_000_000))
```

## Where it fails

- Thin faint lines at the level of the noise are averaged away: weak caustics and single reflections far
  from their source.
- A slope weaker than the noise is flattened, by about a percent of the light.
- What is left of the noise is soft and wide, in patches of 16 pixels and more, which no
  filter of this reach can remove. A still hides it. In a film it is a slow shimmer.

## What did not help

A network four times the size, filters in twice as many directions, a second stage
on a smaller picture, a seventh pass, filtering twice: all within 0.2 dB of this one, or under it.
Measuring the noise from two halves of the rays gained 0.1 dB and cost a second gather
(40 ms). Faint detail
stays within 2% of what it is when the training counts lost detail or flicker as worse mistakes, and when
the filter looks in eight directions or in others. Denoising
steep and flat rays apart, which line space keeps apart anyway, gained 0.1 to 0.3 dB and cost a second
run of the filter. Open Image Denoise as it comes changes next to nothing: lines are detail to it.

## Samplers

It works with every sampler, and was trained on the light of the default one, `weighted`. At 1920x1080
on shots not trained on, the PSNR of the denoised picture (mean) and the time of a frame
(median; EARS without its fit, 1 ms on the first card and 5 on the second):

| rays | standard | weighted | EARS | ms on an RTX 4090 | | | ms on an Iris Xe | | |
|---|---|---|---|---|---|---|---|---|---|
| 125k | 43.2 | 45.0 | 44.8 | 3.4 | 3.2 | 3.2 | 78 | 83 | 77 |
| 500k | 48.3 | 50.2 | 50.0 | 5.3 | 4.8 | 4.9 | 142 | 143 | 133 |
| 2M | 53.2 | 55.2 | 55.1 | 11.5 | 11.0 | 10.2 | 388 | 444 | 393 |

(127 shots for the PSNR and the first card, 24 of them for the second. Times in the order of the samplers.)

Each doubling of the rays brings 2.5 dB with the denoiser and 3.3 without. In the same time, weighted
sampling is better than standard by 2.3 dB on the RTX 4090 and 1.7 on the Iris Xe; EARS is better than
weighted by 0.1 and 0.2 to 0.3, which a single still spends on the fit, but for many rays on a slow card.

What a shot's noise is taken to be assumes that each ray brings about the same light. Rays with
weights of their own stay close enough to it: the real variance was 0.6 to 0.8 of what is expected
(middle shot), against 1.1 to 1.2 with the standard sampler. Correcting for it gained 0.1 dB at most.

## Training it

Three folders of shots: to train on, to choose between trainings with, and to judge with at the
end. Keep variations of one scene in the same folder: a picture that is nearly in the training
set says nothing.

```bash
# 1. The light of every shot with few rays and with many. It can be stopped and resumed.
python tools/denoiser/data.py data/train     SHOTS/train/*.json     --size 1280x720 1920x1080 2560x1440
python tools/denoiser/data.py data/held_back SHOTS/held_back/*.json --size 1280x720 1920x1080 2560x1440
python tools/denoiser/data.py data/judged    SHOTS/judged/*.json    --size 1920x1080 --whole --target 64000000

# 2. Train a few times, keep the best on what is held back, and put it in the engine.
for seed in 0 1 2 3; do python tools/denoiser/train.py runs/$seed.pt data/train data/held_back --seed $seed; done
cp runs/BEST.pt tools/denoiser/model.pt
python tools/denoiser/export.py
cmake --build build -j$(nproc) && uv pip install -e .

# 3. Judge the engine itself, with each shot's own look, against the results from before.
python tools/denoiser/judge.py new.json data/judged SHOTS/judged/*.json --against old.json
```

- `tools/denoiser/model.pt` is the model in use, and `src/core/denoise_weights.inc` is made from it.
  Git keeps the earlier ones.
- `train.py` and `export.py` need PyTorch, which nothing else here does.
- After a change to the renderer, judge first (`data/judged` again, then step 3). It needs training
  again only if the light or its noise has become another.

The model in use was trained on 1068 shots: 669 different scenes, 200 of them again with other
glass, colours and lamps, and 199 scenes made up at random by `tools/stress.py`. On an RTX 4090 the data take
eight minutes and a training four.

What matters in training, measured on those 127 shots:

- The sampler, a little: light of `weighted` or `ears` teaches 0.1 to 0.2 dB better than light of
  `standard`, whatever sampler it is then used with.
- The number of scenes, a little: a quarter as many cost 0.2 dB, half 0.1.
- Made-up scenes help on scenes of that kind and do no harm to others.
- Targets of 32 million rays teach as well as those of 128 million.
- Chance: 0.3 dB between two seeds after 3,000 steps, 0.1 after 12,000.

The model before this one, trained on `standard` light, is as good on pictures like those of the first table,
0.2 to 0.3 dB behind on the benchmark's shots and 0.4 on made-up scenes.
