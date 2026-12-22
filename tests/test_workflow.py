"""Unit tests for workflow helpers: Scene/Group/Shot/Look mutation methods."""

from __future__ import annotations

import pytest

from anim.types import (
    Circle,
    Group,
    Look,
    Material,
    Scene,
    Shot,
    TraceDefaults,
)

# ── Pure API tests ────────────────────────────────────────────────


def test_scene_find_group():
    g1 = Group(id="prism")
    g2 = Group(id="mirror")
    scene = Scene(groups=[g1, g2])
    prism = scene.find_group("prism")
    assert prism is not None and prism.id == "prism"
    mirror = scene.find_group("mirror")
    assert mirror is not None and mirror.id == "mirror"
    assert scene.find_group("nonexistent") is None


def test_scene_find_group_empty():
    scene = Scene()
    assert scene.find_group("anything") is None


def test_scene_clone():
    mat = Material(ior=1.5)
    scene = Scene(materials={"glass": mat}, shapes=[Circle(center=[0, 0], radius=1.0, material_id="glass")])
    cloned = scene.clone()
    c0 = cloned.shapes[0]
    assert isinstance(c0, Circle)
    assert c0.center == (0, 0)
    c0.center = [1, 1]
    o0 = scene.shapes[0]
    assert isinstance(o0, Circle)
    assert o0.center == (0, 0)


def test_shot_with_look():
    shot = Shot(look=Look(exposure=-5.0, tonemap="reinhardx"))
    new_shot = shot.with_look(exposure=5.0, tonemap="reinhard")
    assert shot.look.exposure == -5.0
    assert shot.look.tonemap == "reinhardx"
    assert new_shot.look.exposure == 5.0
    assert new_shot.look.tonemap == "reinhard"
    assert new_shot.look.gamma == 2.0


def test_shot_with_trace():
    shot = Shot(trace=TraceDefaults(rays=10_000_000, seed_mode="decorrelated"))
    new_shot = shot.with_trace(rays=50_000_000, depth=16)
    assert shot.trace.rays == 10_000_000
    assert shot.trace.seed_mode == "decorrelated"
    assert new_shot.trace.rays == 50_000_000
    assert new_shot.trace.depth == 16
    assert new_shot.trace.seed_mode == "decorrelated"


def test_shot_with_trace_can_override_seed_mode():
    shot = Shot(trace=TraceDefaults(seed_mode="deterministic"))
    new_shot = shot.with_trace(seed_mode="decorrelated")

    assert shot.trace.seed_mode == "deterministic"
    assert new_shot.trace.seed_mode == "decorrelated"


def test_trace_defaults_to_trace_config_accepts_runtime_frame():
    trace = TraceDefaults(batch=1234, depth=9, intensity=2.5, seed_mode="decorrelated")

    default_cfg = trace.to_trace_config()
    cfg = trace.to_trace_config(7)

    assert default_cfg.frame == 0
    assert cfg.batch_size == 1234
    assert cfg.depth == 9
    assert cfg.intensity == pytest.approx(2.5)
    assert cfg.seed_mode == "decorrelated"
    assert cfg.frame == 7


def test_shot_preset_returns_isolated_mutable_state():
    first = Shot.preset("draft", width=123, rays=654_321)
    second = Shot.preset("draft")

    assert first.canvas.width == 123
    assert first.trace.rays == 654_321
    assert second.canvas.width == 480
    assert second.canvas.height == 480
    assert second.trace.rays == 200_000

    first.canvas.height = 999
    first.trace.depth = 42
    third = Shot.preset("draft")
    assert third.canvas.width == 480
    assert third.trace.rays == 200_000


def test_look_with_overrides():
    look = Look(exposure=-5.0, gamma=2.0)
    new_look = look.with_overrides(exposure=4.0)
    assert look.exposure == -5.0
    assert new_look.exposure == 4.0
    assert new_look.gamma == 2.0
