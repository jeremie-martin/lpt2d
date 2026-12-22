"""Line-space accumulation against blended quads.

A session with `line_space=False` traces exactly the same rays as the default
one and differs only in how segments become pixels: quads draw each line
three pixels wide, line space one. The two renders should agree up to that
blur. Which is closer to the exact image is `test_light_transport.py`'s
business.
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
    quads = _render(shot, line_space=False)
    lines = _render(shot)
    cmp = compare_render_results(quads, lines)
    print(f"\n  PSNR={cmp.psnr:.1f} dB  SSIM={cmp.ssim:.4f}  max_diff={cmp.max_diff}")
    # Observed (2026-12, Iris Xe, 256x144, 400k rays): 36.2 dB, SSIM 0.948.
    # At this size the quads' three-pixel lines are a visible blur, which is
    # all of the difference; a real fault (lost or misplaced light) scores far lower.
    assert cmp.psnr >= 33.0, f"PSNR {cmp.psnr:.1f} dB"
    assert cmp.ssim >= 0.92, f"SSIM {cmp.ssim:.4f}"


def test_conserves_light():
    """A segment deposits its length; its quad draws the same on average."""
    shot = _shot()
    quads = _render(shot, line_space=False)
    lines = _render(shot)
    assert lines.metrics.mean_luma == pytest.approx(quads.metrics.mean_luma, rel=0.01)


def test_is_reproducible():
    """The rounding is seeded by the segments, so a frame renders the same twice."""
    shot = _shot()
    session = _lpt2d.RenderSession(shot.canvas.width, shot.canvas.height)
    try:
        assert session.uses_line_space
        first = _pixels(session.render_shot(shot)).copy()
        second = _pixels(session.render_shot(shot))
        assert np.array_equal(first, second)
    finally:
        session.close()


def test_non_square_and_odd_sizes():
    """Sizes that are not multiples of the hierarchy's block length."""
    for width, height in ((250, 141), (141, 250)):
        shot = _shot(width, height)
        cmp = compare_render_results(_render(shot, line_space=False), _render(shot))
        assert cmp.psnr >= 33.0, f"{width}x{height}: PSNR {cmp.psnr:.1f} dB"


def test_with_half_float():
    """One resolve per frame into an RGBA16F buffer loses far less than many blended quads."""
    shot = _shot()
    reference = _render(shot)
    cmp = compare_render_results(reference, _render(shot, half_float=True))
    assert cmp.psnr >= 40.0, f"PSNR {cmp.psnr:.1f} dB"
