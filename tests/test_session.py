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
        with pytest.raises(RuntimeError, match="no frame"):
            session.read_light()
        assert bytes(session.render_shot(shot).pixels) == before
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
