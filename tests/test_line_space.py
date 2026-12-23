"""Line space at sizes that are no multiple of its blocks.

How close line space is to the exact image of its rays is `test_light_transport.py`'s business;
here the image has sides that the hierarchy's blocks do not divide, and one is taller than wide.
"""

from __future__ import annotations

import numpy as np
import pytest
from _render import exact_light, light, scene_shot

# Neither side a multiple of the block length of the hierarchy, and one image taller than wide.
SIZES = [(250, 141), (141, 250)]


def averaged(image: np.ndarray, size: int = 9) -> np.ndarray:
    """The mean of each `size` x `size` window."""
    windows = np.lib.stride_tricks.sliding_window_view(image, (size, size), axis=(0, 1))
    return windows.mean(axis=(-2, -1))


@pytest.mark.parametrize("size", SIZES, ids=lambda size: f"{size[0]}x{size[1]}")
def test_light_is_where_the_rays_are_whatever_the_size(size):
    shot = scene_shot("prism", rays=40_000, size=size)
    drawn, exact = light(shot), exact_light(shot)
    assert drawn.sum() == pytest.approx(exact.sum(), rel=5e-3)
    # Light drawn one pixel aside would make this about 2 %, half a pixel 1 %.
    assert np.abs(averaged(drawn) - averaged(exact)).sum() < 7e-3 * averaged(exact).sum()
    # The rows and columns past the last whole block of the hierarchy get theirs too.
    for edge in (np.s_[:8], np.s_[-8:], np.s_[:, :8], np.s_[:, -8:]):
        assert drawn[edge].sum() == pytest.approx(exact[edge].sum(), rel=0.03)


def test_a_frame_renders_the_same_twice():
    """Line space rounds its deposits at random, seeded by the segments: the same frame, the same light."""
    first, second = light(scene_shot("crystal_field", rays=100_000, size=SIZES[0]), frames=(0, 0))
    assert first.sum() > 0.0
    assert np.array_equal(first, second)
