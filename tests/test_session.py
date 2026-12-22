"""Several render sessions in one process."""

from __future__ import annotations

import numpy as np
from _render import make_shot

import _lpt2d
from anim import Circle, Material, PointLight


def shot():
    glass = Material(ior=1.5, transmission=1.0)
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
