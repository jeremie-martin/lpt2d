"""From light to pixels: normalisation, replaying the look, statistics, seeds."""

from __future__ import annotations

import math

import numpy as np
import pytest
from _render import make_shot, pixels, render

import _lpt2d
from anim import Circle, Ellipse, Look, PointLight, diffuse, glass
from anim import Path as PathShape

GLASS = {"glass": glass(1.45, dispersion=5_000, absorption=0.1)}
LENS = Circle(id="lens", center=[0.0, 0.0], radius=0.3, material_id="glass")
LAMP = PointLight(id="lamp", position=[-0.6, 0.2])


def lens_shot(lamp=LAMP, **options):
    return make_shot([LENS], [lamp], GLASS, **options)


def assert_same_pixels(a, b, *, max_diff: int = 1, max_changed: float = 1e-3):
    """Equal, but for a rounding step in the odd channel that some drivers do not repeat."""
    diff = np.abs(pixels(a).astype(int) - pixels(b).astype(int))
    assert pixels(b).std() > 1.0  # an image, not a flat field
    assert diff.max() <= max_diff
    assert (diff > 0).mean() <= max_changed


# ── Normalisation ───────────────────────────────────────────────────────


@pytest.mark.parametrize("normalize", ["rays", "max"])
def test_brightness_does_not_depend_on_the_ray_count(normalize):
    exposure = {"rays": -5.0, "max": 4.0}[normalize]
    few, many = (
        render(lens_shot(rays=n, normalize=normalize, exposure=exposure)).metrics.mean_luma
        for n in (100_000, 1_000_000)
    )
    assert 0.05 < many < 0.9
    assert few == pytest.approx(many, rel=0.03)


def test_brightness_does_not_depend_on_the_resolution():
    small, large = (
        render(lens_shot(size=(n, n), rays=1_000_000, normalize="rays")).metrics.mean_luma
        for n in (120, 480)
    )
    assert 0.05 < large < 0.9
    assert small == pytest.approx(large, rel=0.02)


def test_dividing_by_a_percentile_is_brighter_than_by_the_maximum():
    session = _lpt2d.RenderSession(160, 160)
    try:
        session.render_shot(lens_shot().to_cpp())
        by_max, by_p99 = (
            session.postprocess(Look(normalize="max", normalize_pct=p).to_post_process())
            for p in (1.0, 0.99)
        )
    finally:
        session.close()
    assert by_p99.metrics.mean_luma > 1.5 * by_max.metrics.mean_luma


def brightest(shot) -> float:
    """The most light in a pixel of the shot's frame."""
    session = _lpt2d.RenderSession(shot.canvas.width, shot.canvas.height)
    try:
        session.render_shot(shot.to_cpp())
        return session.max_light()
    finally:
        session.close()


def test_fixed_reference_and_exposure_trade_one_for_one():
    """Twice the divisor is one stop less exposure."""
    reference = brightest(lens_shot())
    a = render(lens_shot(normalize="fixed", normalize_ref=reference, exposure=-1.0))
    b = render(lens_shot(normalize="fixed", normalize_ref=2.0 * reference, exposure=0.0))
    assert pixels(a).mean() > 5.0
    assert_same_pixels(a, b)


def test_a_frames_brightest_light_is_the_reference_that_shows_it_as_max_does():
    by_max = render(lens_shot(normalize="max"))
    # The same number whatever look the frame was rendered with.
    reference = brightest(lens_shot(normalize="rays"))
    assert reference == brightest(lens_shot(normalize="max"))
    assert_same_pixels(by_max, render(lens_shot(normalize="fixed", normalize_ref=reference)))


def test_the_fixed_reference_holds_at_any_ray_count_and_size():
    """Light is per ray and per world unit: one reference shows the same picture of the same scene."""
    reference = 0.5 * brightest(lens_shot(rays=400_000))
    mean = [
        pixels(
            render(lens_shot(normalize="fixed", normalize_ref=reference, rays=rays, **size))
        ).mean()
        for rays, size in [(400_000, {}), (1_600_000, {}), (1_600_000, dict(size=(320, 320)))]
    ]
    assert mean[0] > 5.0
    assert mean[1] == pytest.approx(mean[0], rel=0.02)
    assert mean[2] == pytest.approx(mean[0], rel=0.05)


@pytest.mark.parametrize("line_space", [True, False])
def test_light_and_pixels_are_the_same_way_up_and_round(line_space):
    """A lamp up and to the right is in the upper right of both, rows from the top."""
    shot = make_shot(
        [], [PointLight(id="lamp", position=[0.5, 0.25])], size=(64, 64), exposure=-6.0
    )
    session = _lpt2d.RenderSession(64, 64, line_space=line_space)
    try:
        shown = pixels(session.render_shot(shot.to_cpp())).sum(axis=2)
        light = np.array(session.read_light()).sum(axis=2)
    finally:
        session.close()
    for image in (shown, light):
        row, col = np.unravel_index(image.argmax(), image.shape)
        assert abs(row - 24) <= 1 and abs(col - 48) <= 1


def test_fill_is_not_exposed():
    """A shape's fill is an absolute brightness, whatever the exposure (docs/FILL_SEMANTICS.md)."""
    disc = Circle(id="disc", center=[0.0, 0.0], radius=0.5, material_id="solid")
    for exposure in (-3.0, 3.0):
        shot = make_shot(
            [disc], [], {"solid": glass(fill=0.25)}, tonemap="none", gamma=1.0, exposure=exposure
        )
        image = pixels(render(shot))
        assert image[80, 80] == pytest.approx(np.full(3, 0.25 * 255), abs=2)
        assert image[5, 5].max() == 0


def test_every_closed_shape_is_filled_as_it_is_traced():
    """A path of curves, one with a rounded and an inward corner, an ellipse: the area that is filled."""
    shapes = {
        "curves": PathShape(id="s", vertices=[(0.6, 0.0), (0.7, 0.7, "smooth"), (0.0, 0.5), (-0.8, 0.8, "smooth"),
                                              (-0.5, 0.0), (-0.7, -0.8, "smooth"), (0.0, -0.5), (0.5, -0.8, "smooth")],
                            closed=True, material_id="solid"),
        "polygon": PathShape(id="s", vertices=[(-0.6, -0.6, 0.2), (0.6, -0.6), (0.6, 0.6), (0.0, 0.1), (-0.6, 0.6)],
                             closed=True, material_id="solid"),
        "ellipse": Ellipse(id="s", center=[0.1, 0.0], semi_a=0.7, semi_b=0.3, rotation=0.5, material_id="solid"),
        "open path": PathShape(id="s", vertices=[(0.6, 0.0), (0.7, 0.7, "smooth"), (0.0, 0.5)], closed=False,
                               material_id="solid"),
    }  # fmt: skip
    for name, shape in shapes.items():
        solid = {"solid": diffuse(1.0, color=(1.0, 0.5, 0.25), fill=0.8)}
        shot = make_shot([shape], [], solid, tonemap="none", gamma=1.0, size=(200, 200))
        image = pixels(render(shot)) / 255.0
        pieces, closed = _lpt2d.trace_outline(shot.to_cpp().scene.shapes[0])
        if name == "ellipse":
            area = math.pi * 0.7 * 0.3
        elif not closed:
            area = 0.0
        else:  # the shoelace formula over the outline, finely cut
            fine = np.array(
                [
                    _conic_point(p, u)
                    for p in pieces
                    for u in np.linspace(0.0, 1.0, 200, endpoint=False)
                ]
            )
            area = 0.5 * abs(
                np.sum(fine[:, 0] * np.roll(fine[:, 1], -1) - np.roll(fine[:, 0], -1) * fine[:, 1])
            )
        # Each pixel is (2 / 200) ** 2 of the world, and a filled one has the material's colour times its fill.
        filled = image.sum(axis=(0, 1)) * (2.0 / 200) ** 2
        assert filled == pytest.approx(
            area * 0.8 * np.array([1.0, 0.5, 0.25]), rel=0.01, abs=1e-6
        ), name


def _conic_point(piece, u: float) -> np.ndarray:
    p0, p1, p2, w = np.array(piece[0:2]), np.array(piece[2:4]), np.array(piece[4:6]), piece[6]
    if w == 0.0:
        return p0 + (p2 - p0) * u
    a, b, c = (1.0 - u) ** 2, 2.0 * w * u * (1.0 - u), u * u
    return (a * p0 + b * p1 + c * p2) / (a + b + c)


# ── Replaying the look on a traced frame ────────────────────────────────


@pytest.mark.parametrize(
    "look",
    [
        dict(exposure=-4.0),
        dict(gamma=0.7, contrast=1.2),
        dict(tonemap="none", gamma=1.0, normalize="fixed", normalize_ref=0.5),
        dict(tonemap="aces", temperature=0.2, saturation=0.8),
        dict(vignette=0.35, vignette_radius=0.4),
        dict(normalize="max", normalize_pct=0.99),
    ],
    ids=lambda look: ",".join(look),
)
def test_postprocess_equals_rendering_with_that_look(look):
    session = _lpt2d.RenderSession(160, 160)
    try:
        before = session.render_shot(lens_shot(exposure=-6.5).to_cpp())
        replay = session.postprocess(Look(**look).to_post_process(), analyze=True)
    finally:
        session.close()
    full = render(lens_shot(**look), analyze=True)
    assert_same_pixels(replay, full)
    assert np.abs(pixels(replay).astype(int) - pixels(before)).max() > 10  # the look did change
    assert replay.total_rays == full.total_rays
    assert replay.metrics.mean_luma == pytest.approx(full.metrics.mean_luma, abs=1e-4)
    assert [l.id for l in replay.analysis.lights] == ["lamp"]  # noqa: E741


def test_postprocess_uses_the_latest_frame():
    other = PointLight(id="lamp", position=[0.6, -0.4])
    session = _lpt2d.RenderSession(160, 160)
    try:
        session.render_shot(lens_shot().to_cpp())
        session.render_shot(lens_shot(other).to_cpp())
        replay = session.postprocess(Look(gamma=1.1).to_post_process())
    finally:
        session.close()
    assert_same_pixels(replay, render(lens_shot(other, gamma=1.1)))


def test_postprocess_needs_a_frame_of_the_current_size():
    look = Look().to_post_process()
    session = _lpt2d.RenderSession(160, 160)
    try:
        with pytest.raises(RuntimeError, match="no frame"):
            session.postprocess(look)
        session.render_shot(lens_shot().to_cpp())
        session.resize(160, 160)  # the same size: the frame is still good
        session.postprocess(look)
        session.resize(168, 168)
        with pytest.raises(RuntimeError, match="no frame"):
            session.postprocess(look)
    finally:
        session.close()
    with pytest.raises(RuntimeError, match="closed"):
        session.postprocess(look)


# ── Statistics, seeds ───────────────────────────────────────────────────


def test_statistics_describe_the_pixels():
    """What the GPU reports about an image is what NumPy finds in it."""
    result = render(lens_shot(exposure=-3.0), analyze=True)
    image = pixels(result).astype(np.float64)
    luma = image @ [0.2126, 0.7152, 0.0722] / 255.0
    stats = result.metrics
    step = 1.0 / 255.0
    assert (stats.width, stats.height) == (160, 160)
    assert stats.mean_luma == pytest.approx(luma.mean(), abs=step)
    assert stats.median_luma == pytest.approx(np.median(luma), abs=2 * step)
    assert stats.p95_luma == pytest.approx(np.percentile(luma, 95), abs=2 * step)
    assert stats.rms_contrast == pytest.approx(luma.std(), abs=step)
    clipped = (image == 255).any(axis=2).mean()
    assert 0.0 < clipped < 0.5
    assert stats.clipped_channel_fraction == pytest.approx(clipped, abs=1e-6)
    assert result.analysis.image.mean_luma == stats.mean_luma
    assert sum(result.analysis.debug.luma_histogram) == 160 * 160


def test_analysis_finds_the_light_only_when_asked():
    lamp = PointLight(id="lamp", position=[0.0, 0.5])
    shot = make_shot([], [lamp])
    assert list(render(shot).analysis.lights) == []
    (found,) = render(shot, analyze=True).analysis.lights
    assert found.id == "lamp"
    assert found.visible
    assert (found.image_x, found.image_y) == pytest.approx((80.0, 40.0), abs=1.0)
    assert 0.0 < found.radius_ratio < 0.25


def test_seed_mode_decides_whether_noise_changes_from_frame_to_frame():
    def frame(mode: str, index: int) -> bytes:
        shot = lens_shot(rays=2_000)
        shot.trace.seed_mode = mode
        return render(shot, frame=index).pixels

    assert frame("deterministic", 0) == frame("deterministic", 1)
    assert frame("decorrelated", 0) != frame("decorrelated", 1)
    assert frame("decorrelated", 1) == frame("decorrelated", 1)
