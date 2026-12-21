"""Line-space accumulation against the quad pipeline.

`RenderSession(line_space=True)` traces exactly the same rays as the default
session and differs only in how segments become pixels, so the two renders
should agree closely once there are enough rays for the random rounding to
average out.
"""

from __future__ import annotations

from pathlib import Path

import numpy as np
import pytest

from evaluation import compare_render_results

try:
    import _lpt2d
except ImportError:
    pytest.skip("_lpt2d not available", allow_module_level=True)

SCENE = Path(__file__).resolve().parent.parent / "evaluation" / "scenes" / "crystal_field.json"
RAYS = 400_000


def _shot(width: int = 256, height: int = 144):
    if not SCENE.exists():
        pytest.skip("crystal_field.json not found")
    shot = _lpt2d.load_shot(str(SCENE))
    shot.canvas.width, shot.canvas.height = width, height
    shot.trace.rays = RAYS
    shot.trace.seed_mode = "deterministic"
    return shot


def _render(shot, **options) -> _lpt2d.RenderResult:
    session = _lpt2d.RenderSession(shot.canvas.width, shot.canvas.height, **options)
    try:
        return session.render_shot(shot)
    finally:
        session.close()


def _pixels(result) -> np.ndarray:
    return np.frombuffer(result.pixels, dtype=np.uint8).reshape(result.height, result.width, 3)


def test_matches_quads():
    shot = _shot()
    quads = _render(shot)
    lines = _render(shot, line_space=True)
    cmp = compare_render_results(quads, lines)
    print(f"\n  PSNR={cmp.psnr:.1f} dB  SSIM={cmp.ssim:.4f}  max_diff={cmp.max_diff}")
    # Observed (2026-12, Iris Xe, 256x144, 400k rays): 45.0 dB, SSIM 0.9922.
    assert cmp.psnr >= 40.0, f"PSNR {cmp.psnr:.1f} dB"
    assert cmp.ssim >= 0.98, f"SSIM {cmp.ssim:.4f}"


def test_conserves_light():
    """A segment deposits, on average, the weight its quad draws."""
    shot = _shot()
    quads = _render(shot)
    lines = _render(shot, line_space=True)
    assert lines.metrics.mean_luma == pytest.approx(quads.metrics.mean_luma, rel=0.01)


def test_is_reproducible():
    """The rounding is seeded by the segments, so a frame renders the same twice."""
    shot = _shot()
    session = _lpt2d.RenderSession(shot.canvas.width, shot.canvas.height, line_space=True)
    try:
        first = _pixels(session.render_shot(shot)).copy()
        second = _pixels(session.render_shot(shot))
        assert np.array_equal(first, second)
    finally:
        session.close()


def test_non_square_and_odd_sizes():
    """Sizes that are not multiples of the hierarchy's block length."""
    for width, height in ((250, 141), (141, 250)):
        shot = _shot(width, height)
        cmp = compare_render_results(_render(shot), _render(shot, line_space=True))
        assert cmp.psnr >= 38.0, f"{width}x{height}: PSNR {cmp.psnr:.1f} dB"


def test_with_half_float():
    """One resolve per frame into an RGBA16F buffer loses far less than many blended quads."""
    shot = _shot()
    reference = _render(shot)
    cmp = compare_render_results(reference, _render(shot, half_float=True, line_space=True))
    assert cmp.psnr >= 40.0, f"PSNR {cmp.psnr:.1f} dB"
