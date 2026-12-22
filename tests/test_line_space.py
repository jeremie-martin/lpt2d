"""Line-space accumulation and blended quads draw the same rays.

A session with `line_space=False` traces exactly the same rays as the default
one and differs only in how segments become pixels: quads draw each line three
pixels wide, line space one. Averaged over a few pixels the two hold the same
light, everywhere in the image. Which is closer to the exact image is
`test_light_transport.py`'s business.
"""

from __future__ import annotations

import numpy as np
import pytest
from _render import light, scene_shot

# Neither side a multiple of the block length of the hierarchy, and one image taller than wide.
SIZES = [(250, 141), (141, 250)]


def averaged(image: np.ndarray, size: int = 9) -> np.ndarray:
    """The mean of each `size` x `size` window, which is wider than the blur of the quads."""
    windows = np.lib.stride_tricks.sliding_window_view(image, (size, size), axis=(0, 1))
    return windows.mean(axis=(-2, -1))


@pytest.mark.parametrize("size", SIZES, ids=lambda size: f"{size[0]}x{size[1]}")
def test_lines_and_quads_put_the_same_light_in_the_same_places(size):
    shot = scene_shot("crystal_field", rays=100_000, size=size)
    lines, quads = light(shot), light(shot, line_space=False)
    assert lines.sum() == pytest.approx(quads.sum(), rel=5e-3)
    # Observed (2026-12, Iris Xe): 0.3 % and 0.4 %. Light drawn one pixel aside would make this
    # 1.9 %, half a pixel 0.9 %, and 2 % of it lost 2 %.
    difference = np.abs(averaged(lines) - averaged(quads)).sum()
    assert difference < 7e-3 * averaged(quads).sum()
    # The rows and columns past the last whole block of the hierarchy get theirs too.
    for edge in (np.s_[:8], np.s_[-8:], np.s_[:, :8], np.s_[:, -8:]):
        assert lines[edge].sum() == pytest.approx(quads[edge].sum(), rel=0.03)


def test_a_frame_renders_the_same_twice():
    """Line space rounds its deposits at random, seeded by the segments: the same frame, the same light."""
    first, second = light(scene_shot("crystal_field", rays=100_000, size=SIZES[0]), frames=(0, 0))
    assert first.sum() > 0.0
    assert np.array_equal(first, second)
