"""Line space at sizes that are no multiple of its blocks.

How close line space is to the exact image of its rays is `test_light_transport.py`'s business;
here the image has sides that the hierarchy's blocks do not divide, and one is taller than wide.
"""

from __future__ import annotations

import numpy as np
import pytest
from _render import exact_light, light, make_shot, scene_shot

import anim

# Neither side a multiple of the block length of the hierarchy, and one image taller than wide.
SIZES = [(250, 141), (141, 250)]


@pytest.mark.parametrize("sampling", ["standard", "weighted"])
@pytest.mark.parametrize("stop", [2**-14, 0.125])
def test_short_pieces_and_the_last_fraction_of_a_row_keep_their_length(sampling, stop):
    # One world unit per pixel. The part before x=0 is smaller than
    # 0.0001 pixel. In the first case so is the part after it.
    shot = make_shot(
        [anim.Segment("stop", a=(stop, -1), b=(stop, 1))],
        [anim.ProjectorLight(position=(-(2**-14), 0.5), source_radius=0, spread=0)],
        {"stop": anim.absorber()},
        size=(64, 32),
        rays=1_048_576,
        bounces=1,
    )
    shot.camera = anim.Camera2D(bounds=[-32, -16, 32, 16])
    expected = exact_light(shot, rays=1, sampling=sampling).sum(axis=(0, 2))
    actual = light(shot, sampling=sampling).sum(axis=(0, 2))
    assert min(expected[31:33]) > 0
    # Stochastic rounding has only about 1500 fixed-point units here.
    np.testing.assert_allclose(actual[31:33], expected[31:33], rtol=0.1)


def test_exact_light_accounts_for_trace_intensity():
    shot = scene_shot("prism", rays=12_000, size=(96, 54))
    shot.trace.intensity = 3.0
    assert light(shot).sum() == pytest.approx(exact_light(shot).sum(), rel=0.01)


def averaged(image: np.ndarray, size: int = 9) -> np.ndarray:
    """The mean of each `size` x `size` window."""
    windows = np.lib.stride_tricks.sliding_window_view(image, (size, size), axis=(0, 1))
    return windows.mean(axis=(-2, -1))


@pytest.mark.parametrize("size", SIZES, ids=lambda size: f"{size[0]}x{size[1]}")
def test_light_is_where_the_rays_are_whatever_the_size(size):
    # The part of the scene that fills the image, so that there is light along all four edges.
    half = min(1.2, 0.675 * size[0] / size[1])

    def crop(doc):
        doc["camera"] = {"bounds": [-half, -0.675, half, 0.675]}

    shot = scene_shot("prism", crop, rays=160_000, size=size)
    drawn, exact = light(shot), exact_light(shot)
    assert drawn.sum() == pytest.approx(exact.sum(), rel=5e-3)
    # Light drawn one pixel aside would make this about 2 %, half a pixel 1 %.
    # Observed: 0.17 % and 0.40 %, noise that falls as the rays grow (0.13 % and 0.22 % at 640 000).
    assert np.abs(averaged(drawn) - averaged(exact)).sum() < 6e-3 * averaged(exact).sum()
    # The rows and columns past the last whole block of the hierarchy get theirs too.
    for edge in (np.s_[:8], np.s_[-8:], np.s_[:, :8], np.s_[:, -8:]):
        assert exact[edge].sum() > 1e-3 * exact.sum()
        assert drawn[edge].sum() == pytest.approx(exact[edge].sum(), rel=0.03)


def test_a_frame_renders_the_same_twice():
    """Line space rounds its deposits at random, seeded by the segments: the same frame, the same light."""
    first, second = light(scene_shot("crystal_field", rays=100_000, size=SIZES[0]), frames=(0, 0))
    assert first.sum() > 0.0
    assert np.array_equal(first, second)


def test_each_frame_starts_with_empty_slots():
    """Both orientations span several dispatch rows with a partial last row."""
    from contextlib import closing

    import _lpt2d

    size = (641, 359)
    first = scene_shot("prism", rays=20_000, size=size)
    second = scene_shot("lens", rays=20_000, size=size)
    with closing(_lpt2d.RenderSession(*size)) as session:
        session.render_shot(first)
        before = session.read_light()
        session.render_shot(second)
        session.render_shot(first)
        np.testing.assert_array_equal(session.read_light(), before)
