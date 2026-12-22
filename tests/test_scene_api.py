"""The scene model from Python: lookups, copies, overrides, and which objects are shared."""

from __future__ import annotations

import pytest

import _lpt2d
from anim import (
    Circle,
    Group,
    LightSpectrum,
    Look,
    Material,
    PointLight,
    ProjectorLight,
    Scene,
    SegmentLight,
    Shot,
    TraceDefaults,
)


def make_scene() -> Scene:
    return Scene(
        materials={"glass": Material(kind="glass", ior=1.5)},
        shapes=[Circle(id="lens", radius=0.25, material_id="glass")],
        lights=[PointLight(id="lamp")],
        groups=[Group(id="group", shapes=[Circle(id="member", radius=0.5, material_id="glass")])],
    )


def test_lookup_returns_the_object_in_the_scene():
    scene = make_scene()
    assert scene.find_shape("lens") is scene.shapes[0]
    assert scene.find_light("lamp") is scene.lights[0]
    assert scene.find_group("group") is scene.groups[0]
    assert scene.require_shape("member").radius == 0.5  # members of groups are found too
    for kind in ("shape", "light", "group"):
        assert getattr(scene, f"find_{kind}")("missing") is None
        with pytest.raises(ValueError, match=f"{kind} not found: missing"):
            getattr(scene, f"require_{kind}")("missing")


def test_clone_shares_nothing():
    scene = make_scene()
    copy = scene.clone()
    copy.shapes[0].radius = 9.0
    assert scene.shapes[0].radius == 0.25


@pytest.mark.parametrize(
    "light",
    [
        PointLight(id="point"),
        SegmentLight(id="segment", a=[-1.0, 0.0], b=[1.0, 0.0]),
        ProjectorLight(id="projector", position=[0.0, 0.0], direction=[1.0, 0.0]),
    ],
    ids=lambda light: light.id,
)
def test_spectrum_can_be_edited_in_place(light):
    light.spectrum = LightSpectrum.colored((0.25, 0.5, 0.75))
    assert (light.spectrum.type, light.spectrum.color) == ("color", (0.25, 0.5, 0.75))
    light.spectrum.color = (1.0, 0.5, 0.0)
    assert light.spectrum.color == (1.0, 0.5, 0.0)
    light.spectrum = LightSpectrum.blackbody(2800.0)
    light.spectrum.temperature = 3200.0
    assert (light.spectrum.type, light.spectrum.temperature) == ("blackbody", 3200.0)
    light.spectrum = LightSpectrum.range(550.0, 700.0)
    light.spectrum.wavelength_min = 400.0
    assert light.spectrum.wavelength_min == 400.0


def test_normalize_scene_names_what_has_no_id():
    scene = Scene(
        materials={"glass": Material()},
        shapes=[Circle(radius=0.2, material_id="glass"), Circle(radius=0.3, material_id="glass")],
        lights=[PointLight()],
    )
    _lpt2d.normalize_scene(scene)
    ids = [e.id for e in (*scene.shapes, *scene.lights)]
    assert all(ids)
    assert len(set(ids)) == 3
    _lpt2d.validate_scene(scene)


def test_overrides_change_a_copy():
    shot = Shot(look=Look(exposure=-5.0, gamma=1.5), trace=TraceDefaults(rays=1000, depth=7))
    other = shot.with_look(exposure=5.0).with_trace(rays=2000, seed_mode="decorrelated")
    assert (other.look.exposure, other.look.gamma) == (5.0, 1.5)
    assert (other.trace.rays, other.trace.depth, other.trace.seed_mode) == (2000, 7, "decorrelated")
    assert (shot.look.exposure, shot.trace.rays, shot.trace.seed_mode) == (
        -5.0,
        1000,
        "deterministic",
    )
    with pytest.raises(AttributeError):
        shot.with_trace(ray=1)


def test_presets_are_fresh_each_time():
    first = Shot.preset("draft", width=123, rays=456)
    assert (first.canvas.width, first.trace.rays) == (123, 456)
    first.canvas.height = first.trace.depth = 99
    second = Shot.preset("draft")
    assert second.canvas.height != 99
    assert second.trace.depth != 99
    assert second.canvas.width != 123
