"""Several render sessions in one process."""

from __future__ import annotations

import numpy as np
import pytest
from _render import make_shot

import _lpt2d
from anim import Circle, Material, PointLight


def shot():
    glass = Material(kind="glass", ior=1.5)
    return make_shot(
        [Circle(id="ball", center=[0.3, 0.0], radius=0.3, material_id="glass")],
        [PointLight(id="lamp", position=[-0.6, 0.2], intensity=1.0)],
        {"glass": glass},
        rays=50_000,
    ).to_cpp()


def light(session) -> np.ndarray:
    session.render_shot(shot())
    return np.array(session.read_light())


def test_rgb_buffer_keeps_one_immutable_frame_after_the_session_closes():
    frame = shot()
    session = _lpt2d.RenderSession(frame.canvas.width, frame.canvas.height)
    try:
        result = session.render_shot(frame)
        expected = result.pixels
        pixels = memoryview(result)
        assert pixels.readonly and pixels.format == "B" and pixels.ndim == 1
        assert pixels.obj is result
        del result
        frame.look.exposure += 2
        assert session.postprocess(frame.look).pixels != expected
        session.resize(17, 9)
    finally:
        session.close()
    assert pixels == expected
    with pytest.raises(TypeError):
        pixels[0] = 0


def test_sessions_do_not_disturb_each_other():
    """Each session has its own GL context; opening, using or closing one leaves the others as they were."""
    first = _lpt2d.RenderSession(160, 160)
    alone = light(first)
    assert alone.sum() > 0.0

    second = _lpt2d.RenderSession(64, 64)
    assert light(second).sum() > 0.0
    assert np.array_equal(light(first), alone)  # with another session open and last used

    third = _lpt2d.RenderSession(160, 160)
    assert np.array_equal(light(third), alone)
    second.close()
    assert np.array_equal(light(first), alone)  # after another session closed
    first.close()
    assert np.array_equal(light(third), alone)
    assert len(third.trace_paths(shot(), 1000)) >= 1000
    third.close()


def test_a_size_the_gpu_cannot_hold_is_refused_and_the_session_goes_on():
    """Line space for 30 000 pixels a side is over a hundred gigabytes."""
    with pytest.raises(RuntimeError, match="cannot hold an image of 30000 x 30000"):
        _lpt2d.RenderSession(30000, 30000)

    shot = make_shot([], [PointLight(id="lamp")], size=(48, 32), rays=20_000).to_cpp()
    huge = make_shot([], [PointLight(id="lamp")], size=(30000, 30000), rays=1000).to_cpp()
    session = _lpt2d.RenderSession(48, 32)
    try:
        before = bytes(session.render_shot(shot).pixels)
        for _ in range(2):
            with pytest.raises(RuntimeError, match="cannot hold an image of 30000 x 30000"):
                session.render_shot(huge)
            assert (session.width, session.height) == (1, 1)
        with pytest.raises(RuntimeError, match="no frame"):
            session.read_light()
        assert bytes(session.render_shot(shot).pixels) == before
        assert session.read_light().shape == (session.height, session.width, 3) == (32, 48, 3)
    finally:
        session.close()


def test_sky_paths_depend_on_the_shot_canvas_only():
    from anim import Camera2D, Sky

    frame = make_shot(size=(64, 32)).to_cpp()
    frame.camera = Camera2D(width=8)
    frame.scene.sky = Sky(1)
    session = _lpt2d.RenderSession(32, 32)
    try:
        # A sky enclosing an 8 x 4 frame starts just beyond the corners.
        paths = session.trace_paths(frame, 64)
        assert np.linalg.norm(paths[:, :2], axis=1) == pytest.approx(np.sqrt(20), rel=0.002)
        session.resize(64, 32)
        same = session.trace_paths(frame, 64)
        assert np.array_equal(paths[paths[:, 11].argsort()], same[same[:, 11].argsort()])
    finally:
        session.close()


def test_invalid_trace_is_refused_before_submission_or_save(tmp_path):
    frame = make_shot(lights=[PointLight(id="lamp")], size=(16, 16), rays=1)
    frame.trace.depth = 0
    session = _lpt2d.RenderSession(16, 16)
    try:
        with pytest.raises(ValueError, match="trace.depth"):
            session.render_shot(frame.to_cpp())
        with pytest.raises(ValueError, match="trace.depth"):
            session.trace_paths(frame.to_cpp(), 1)
        with pytest.raises(RuntimeError, match="trace.depth"):
            frame.save(tmp_path / "bad.json")
    finally:
        session.close()


def test_animation_reuses_only_unchanged_deterministic_paths():
    frame = shot()
    session = _lpt2d.RenderSession(frame.canvas.width, frame.canvas.height, profile="counts")
    reference = _lpt2d.RenderSession(frame.canvas.width, frame.canvas.height)

    def check(i, *, reuse=False):
        before = session.profile()["segments"]
        actual = session.render_animation_frame(frame, i)
        after = session.profile()["segments"]
        assert (after == before) == reuse
        assert actual.traced_rays == (0 if reuse else frame.trace.rays)
        expected = reference.render_shot(frame, i)
        assert actual.pixels == expected.pixels
        assert np.array_equal(session.read_light(), reference.read_light())

    try:
        check(0)
        frame.look.exposure += 1
        check(1, reuse=True)
        ball = frame.scene.shapes[0]
        assert isinstance(ball, Circle)
        ball.radius *= 0.8
        check(2)
        lamp = frame.scene.lights[0]
        assert isinstance(lamp, PointLight)
        lamp.intensity *= 0.5  # Only the power has changed. Its paths are identical.
        check(3, reuse=True)
        frame.camera.width = 3
        check(4)
        frame.trace.rays //= 2
        check(5)
        session.render_shot(shot())
        check(6)
        session.trace_paths(frame, 100)
        check(7)
        session.resize(32, 32)
        check(7)
        frame.trace.seed_mode = "decorrelated"
        check(8)
        check(9)
    finally:
        reference.close()
        session.close()


def test_indexed_animation_matches_fresh_uploads():
    """Camera, lamp and shading edits must agree with building the scene from scratch."""
    frame = make_shot(
        [
            Circle(
                id=f"ball{i}",
                center=[(i % 8 - 3.5) / 5, (i // 8 - 1.5) / 5],
                radius=0.07,
                material_id="m",
            )
            for i in range(32)
        ],
        [PointLight(id="lamp", position=[0.0, -0.8])],
        {"m": Material()},
        size=(96, 96),
        rays=12_000,
    ).to_cpp()
    session = _lpt2d.RenderSession(96, 96)

    def check(i):
        result = session.render_animation_frame(frame, i)
        fresh = _lpt2d.RenderSession(frame.canvas.width, frame.canvas.height)
        try:
            expected = fresh.render_shot(frame, i)
            assert result.pixels == expected.pixels
            np.testing.assert_array_equal(session.read_light(), fresh.read_light())
        finally:
            fresh.close()
        return result.pixels

    try:
        initial = check(0)
        frame.scene.materials["m"].fill = 0.4
        assert check(1) != initial
        frame.scene.materials["m"].fill = 0.0
        assert check(2) == initial
        frame.scene.materials["m"].emission = 0.2
        check(3)
        frame.scene.materials["m"].emission = 0.0
        lamp = frame.scene.lights[0]
        assert isinstance(lamp, PointLight)
        lamp.position = [0.1, 0.9]
        check(4)
        frame.camera = _lpt2d.Camera2D(width=1.6)
        frame.canvas = _lpt2d.Canvas(112, 80)
        check(5)
        ball = frame.scene.shapes[0]
        assert isinstance(ball, Circle)
        ball.center = [0.0, 0.6]
        check(6)
        session.render_shot(shot())  # replace the index with a direct traversal
        check(7)

        # Reframe the existing geometry and its luminous interiors. A change
        # of intensity or a sky that covers a different view needs a new upload.
        frame.scene.materials["m"].emission = 0.1
        frame.scene.materials["m"].fill = 0.2
        check(8)
        frame.camera.center = (0.25, 0)
        check(9)
        frame.trace.intensity *= 0.5
        check(10)
        frame.trace.seed_mode = "decorrelated"
        check(11)
        check(12)
        frame.scene.sky = _lpt2d.Sky(1)
        check(13)
        frame.camera.width = 6.0
        check(14)
        # A new canvas with the same world bounds still needs new fills.
        frame.canvas = _lpt2d.Canvas(224, 160)
        check(15)
        frame.trace.intensity = 0
        check(16)
        frame.trace.intensity = 1
        check(17)
        frame.scene.sky.intensity = -1
        with pytest.raises(ValueError, match="sky: intensity"):
            session.render_animation_frame(frame, 18)
        frame.scene.sky.intensity = 0
        check(19)
    finally:
        session.close()


def test_relighting_preserves_surface_emitters_and_group_placement():
    from anim import Group, Transform2D, neon

    lamp = PointLight(position=(0.5, 0.2))
    group = Group(
        shapes=[Circle(id="body", material_id="m", radius=0.25)],
        lights=[lamp],
    )
    frame = make_shot(
        materials={"m": Material(emission=0.3)}, groups=[group], size=(112, 80), rays=8192
    ).to_cpp()
    session = _lpt2d.RenderSession(112, 80)
    reference = _lpt2d.RenderSession(112, 80)

    def check(i):
        result = session.render_animation_frame(frame, i)
        expected = reference.render_shot(frame, i)
        assert result.pixels == expected.pixels
        np.testing.assert_array_equal(session.read_light(), reference.read_light())
        return result.pixels

    try:
        initial = check(0)
        lamp.intensity = 0
        assert check(1) != initial
        group.lights = [neon([(-0.3, 0.5), (0.3, 0.5)], "blue")]
        lit = check(2)
        group.transform = Transform2D(translate=(0.25, 0.1))
        assert check(3) != lit
        group.lights = [PointLight(intensity=-1)]
        with pytest.raises(ValueError, match="intensity"):
            session.render_animation_frame(frame, 4)
        # Removing the last neon must also remove its contribution from
        # the texture shared with the emission of the unchanged body.
        group.lights = [lamp]
        check(5)
        group.lights = []
        check(6)
        group.transform = Transform2D(scale=(0, 1))
        with pytest.raises(ValueError, match="scale"):
            session.render_animation_frame(frame, 7)
    finally:
        reference.close()
        session.close()


def test_banded_frames_rebuild_segment_ranges_when_the_batch_changes():
    """Revisit a lamp after a larger batch, including rays clipped away by the view."""
    size = (1729, 977)
    inside = make_shot(lights=[PointLight(position=[0.6, -0.3])], size=size, rays=4096).to_cpp()
    outside = make_shot(lights=[PointLight(position=[-2.0, 0.1])], size=size, rays=65537).to_cpp()
    session = _lpt2d.RenderSession(*size)
    try:
        session.render_shot(inside)
        reference = np.array(session.read_light())
        session.render_shot(outside)
        assert np.asarray(session.read_light()).sum() > 0
        session.render_shot(inside)
        np.testing.assert_array_equal(session.read_light(), reference)
    finally:
        session.close()
