"""Easing curves and keyframe tracks."""

from __future__ import annotations

import math

import pytest

from anim import Key, Track, Wrap
from anim.easing import EASING_DERIVATIVES, EASINGS, resolve_easing_derivative


@pytest.mark.parametrize("name", sorted(EASINGS))
def test_easing_derivative_matches_finite_differences(name):
    ease, derivative, h = EASINGS[name], EASING_DERIVATIVES[name], 1e-6
    for t in (0.01, 0.25, 0.5, 0.75, 0.99):
        assert derivative(t) == pytest.approx((ease(t + h) - ease(t - h)) / (2 * h), abs=1e-4)


@pytest.mark.parametrize("name", sorted(EASINGS))
def test_easing_runs_from_zero_to_one(name):
    assert (EASINGS[name](0.0), EASINGS[name](1.0)) == pytest.approx((0.0, 1.0), abs=1e-3)


def test_derivative_of_a_custom_easing():
    assert resolve_easing_derivative(lambda t: t**4)(0.5) == pytest.approx(0.5, abs=1e-4)
    # sqrt does not exist left of 0; its derivative there is taken from the right.
    assert math.isfinite(resolve_easing_derivative(math.sqrt)(0.0))
    with pytest.raises(ValueError, match="Unknown easing"):
        resolve_easing_derivative("nonexistent")


KEYS = [Key(0.0, 0.0), Key(1.0, 10.0), Key(3.0, 50.0)]


@pytest.mark.parametrize(
    ("wrap", "time", "value", "velocity"),
    [
        (Wrap.CLAMP, -1.0, 0.0, 0.0),
        (Wrap.CLAMP, 0.5, 5.0, 10.0),
        (Wrap.CLAMP, 2.0, 30.0, 20.0),
        (Wrap.CLAMP, 4.0, 50.0, 0.0),
        (Wrap.LOOP, 3.5, 5.0, 10.0),
        (Wrap.LOOP, 5.0, 30.0, 20.0),
        (Wrap.PINGPONG, 4.0, 30.0, -20.0),
        (Wrap.PINGPONG, 5.5, 5.0, -10.0),
        (Wrap.PINGPONG, 6.5, 5.0, 10.0),
    ],
)
def test_value_and_velocity(wrap, time, value, velocity):
    track = Track(KEYS, wrap=wrap)
    assert track(time) == pytest.approx(value)
    assert track.velocity_at(time) == pytest.approx(velocity)


def test_tracks_of_points_ease_each_coordinate():
    track = Track([Key(0.0, (0.0, 0.0)), Key(2.0, (10.0, 20.0), ease="smoothstep")])
    assert track(1.0) == pytest.approx((5.0, 10.0))
    assert track.velocity_at(1.0) == pytest.approx((7.5, 15.0))  # smoothstep peaks at 1.5
    assert track.velocity_at(1e-6) == pytest.approx((0.0, 0.0), abs=1e-3)


def test_a_single_key_stands_still():
    track = Track([Key(5.0, (1.0, 2.0))])
    assert track(0.0) == (1.0, 2.0)
    assert track.velocity_at(5.0) == (0.0, 0.0)
