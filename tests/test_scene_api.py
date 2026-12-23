"""The scene model from Python: lookups, copies, overrides, and which objects are shared."""

from __future__ import annotations

import ast
import inspect
import pathlib

import pytest

import _lpt2d
from anim import (
    Circle,
    Group,
    LightSpectrum,
    Look,
    Material,
    Path,
    PointLight,
    ProjectorLight,
    Scene,
    SegmentLight,
    Shot,
    TraceDefaults,
    emissive,
    glass,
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


def test_what_a_scene_holds_is_changed_in_place():
    """Its lists and its materials are the scene's own, not copies of them."""
    scene = make_scene()
    scene.shapes.append(Circle(id="added", radius=0.1, material_id="glass"))
    scene.lights.insert(0, PointLight(id="first"))
    scene.materials["steel"] = Material(kind="mirror")
    scene.materials["glass"].ior = 1.7
    scene.groups[0].shapes.append(Circle(id="second member", radius=0.2, material_id="steel"))
    del scene.shapes[0]

    assert [shape.id for shape in scene.shapes] == ["added"]
    assert [light.id for light in scene.lights] == ["first", "lamp"]
    assert sorted(scene.materials) == ["glass", "steel"]
    assert scene.materials["glass"].ior == pytest.approx(1.7)
    assert scene.materials.get("missing") is None
    assert [name for name, _ in scene.materials.items()] == list(scene.materials.keys())
    assert scene.require_shape("second member").material_id == "steel"
    # What a render gets is what was written.
    assert _lpt2d.scene_fault(scene) == ""
    scene.shapes[0].material_id = "missing"
    assert "unknown material_id: missing" in _lpt2d.scene_fault(scene)


def test_a_list_of_the_scene_is_gone_through_as_a_python_list_is():
    """By index, so that changing it meanwhile is no more than that."""
    scene = Scene(shapes=[Circle(id=str(i), radius=1.0, material_id="m") for i in range(4)])
    seen = []
    for shape in scene.shapes:
        seen.append(shape.id)
        if shape.id == "1":
            del scene.shapes[0]
            scene.shapes.append(Circle(id="new", radius=1.0, material_id="m"))
    assert seen == ["0", "1", "3", "new"]
    scene.shapes += [Circle(id="more", radius=1.0, material_id="m")]
    assert [shape.id for shape in scene.shapes[-2:]] == ["new", "more"]
    assert [shape.id for shape in reversed(scene.shapes)][-1] == "1"
    assert scene.shapes.pop().id == "more"
    for name in scene.materials:  # a scene without materials: nothing to go through
        raise AssertionError(name)
    scene.materials.update({"m": Material(kind="mirror"), "n": Material(kind="mirror")})
    for name in scene.materials:
        scene.materials[name + "'"] = scene.materials[name]
    assert sorted(scene.materials) == ["m", "m'", "n", "n'"]
    assert scene.materials == {name: Material(kind="mirror") for name in ("m", "m'", "n", "n'")}
    assert scene.materials != {name: Material(kind="mirror") for name in ("m", "m'", "n", "x")}
    with pytest.raises(TypeError):
        _lpt2d.ShapeList([Circle(id="a", radius=1.0, material_id="m"), "not a shape"])
    with pytest.raises(IndexError):
        scene.shapes[len(scene.shapes)]
    with pytest.raises(KeyError):
        scene.materials["missing"]


def test_the_stub_declares_what_is_bound():
    """`_lpt2d.pyi` is written by hand: every class, function and public member the extension
    has is in it, and nothing else."""
    tree = ast.parse((pathlib.Path(__file__).parents[1] / "_lpt2d.pyi").read_text())
    declared = {}
    for node in tree.body:
        if isinstance(node, ast.ClassDef):
            members = {item.name for item in node.body if isinstance(item, ast.FunctionDef)}
            members |= {item.target.id for item in node.body if isinstance(item, ast.AnnAssign)}
            members |= {
                t.id for item in node.body if isinstance(item, ast.Assign) for t in item.targets
            }
            declared[node.name] = (
                members,
                [ast.unparse(base).split("[")[0] for base in node.bases],
            )

    def members_of(name):
        own, bases = declared[name]
        return own.union(*(members_of(base) for base in bases if base in declared))

    functions = {node.name for node in tree.body if isinstance(node, ast.FunctionDef)}
    bound = {name: value for name, value in vars(_lpt2d).items() if inspect.isclass(value)}
    assert {name for name in declared if not name.startswith("_")} == set(bound)
    assert functions == {
        name
        for name, value in vars(_lpt2d).items()
        if callable(value) and not inspect.isclass(value)
    }
    for name, cls in bound.items():
        public = {member for member in vars(cls) if not member.startswith("_")}
        assert {member for member in members_of(name) if not member.startswith("_")} == public, name
    # The lists and the materials are bound by hand, operator by operator.
    for name in ("ShapeList", "LightList", "GroupList", "VertexList", "MaterialMap"):
        operators = {member for member in vars(bound[name]) if member.startswith("__")}
        operators -= {"__module__", "__doc__", "__qualname__", "__hash__", "__new__"}
        assert {member for member in members_of(name) if member.startswith("__")} == operators, name


def test_a_glass_is_a_real_one_by_name_or_one_of_its_own_by_two_numbers():
    crown = glass("N-BK7", absorption=0.5)
    assert (crown.glass, crown.absorption) == ("N-BK7", 0.5)
    assert crown.ior == pytest.approx(1.5168, abs=1e-5)
    assert crown.dispersion == pytest.approx(0.5168 / 64.17, abs=1e-6)
    assert "N-BK7" in _lpt2d.glasses() and "water" in _lpt2d.glasses()
    # Its numbers and its name say one thing: a number given names no glass any more ...
    crown.ior = 1.6
    assert (crown.glass, crown.ior) == ("", pytest.approx(1.6))
    assert crown.index(587.5618) == pytest.approx(1.6, abs=1e-6)
    # ... and a name given brings the numbers of that glass.
    crown.glass = "diamond"
    assert crown.ior == pytest.approx(2.4175, abs=1e-4)
    crown.dispersion = 0.02
    assert crown.glass == ""
    assert crown.index(486.1327) - crown.index(656.2725) == pytest.approx(0.02, abs=1e-6)
    with pytest.raises(ValueError, match="is not one of N-BK7"):
        crown.glass = "unobtainium"
    assert crown.glass == ""
    with pytest.raises(ValueError, match="is not one of"):
        Material(kind="glass", glass="unobtainium")
    with pytest.raises(ValueError, match="has its own dispersion"):
        glass("N-BK7", dispersion=0.01)
    assert emissive(1.0, glass("fused silica")).glass == "fused silica"


def test_a_lamp_by_name_is_its_spectrum():
    sodium = LightSpectrum.lamp("sodium")
    assert (sodium.type, sodium.lines) == (
        "lines",
        ((589.0, 0.0, 2.0), (589.5999755859375, 0.0, 1.0)),
    )
    assert LightSpectrum.lamp("tungsten") == LightSpectrum.blackbody(2800.0)
    assert {"sodium", "white LED", "candle", "HeNe laser"} <= set(_lpt2d.lamps())
    with pytest.raises(ValueError, match="is not one of candle"):
        LightSpectrum.lamp("glow-worm")
    # The lines are given whole: there is no changing one where it would change nothing.
    with pytest.raises(TypeError):
        sodium.lines[0] = (600.0, 0.0, 1.0)
    sodium.lines = [(600.0, 5.0, 1.0)]
    assert sodium == LightSpectrum.of_lines([(600.0, 5.0, 1.0)])
    lamp = PointLight(spectrum=LightSpectrum.lamp("neon"))
    assert len(lamp.spectrum.lines) == 10


def test_a_path_is_edited_vertex_by_vertex():
    path = Path(material_id="glass", vertices=[(0.0, 0.0), (1.0, 0.0), (1.0, 1.0)], closed=True)
    path.vertices[1] = (1.0, 0.0, "smooth")
    path.vertices.append((0.0, 1.0, 0.25))
    assert list(path.vertices) == [(0.0, 0.0), (1.0, 0.0, "smooth"), (1.0, 1.0), (0.0, 1.0, 0.25)]
    with pytest.raises(TypeError):
        path.vertices.append((0.0, 1.0, "rounded"))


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
