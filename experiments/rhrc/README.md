# Radiance-cascade experiments

Working material behind `docs/LINE_SPACE.md`.

- `rhrc.py`, `check_rhrc.py` - NumPy port of Reciprocal HRC (a grid-based 2D
  global-illumination solver) and its checks against finite differences and a
  brute-force ray march.
- `gpu.py` - runs the GPU version of that solver (`build/lpt2d-rhrc`,
  `src/core/rhrc.*`, `src/shaders/rhrc.comp`) and provides the environment that
  reaches the GPU without a display.
- `compare_lpt2d.py`, `compare_scenes.py` - the solver as a renderer against
  lpt2d. It is fast and cannot do mirrors or refraction.
- `linespace.py` - NumPy prototype of line-space accumulation, and the fit of
  its widening kernel.
- `compare_linespace.py` - quad pipeline against line-space accumulation on the
  authored scenes: time and fidelity.
