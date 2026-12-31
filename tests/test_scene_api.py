"""The scene model from Python: lookups, copies, overrides, and which objects are shared."""

from __future__ import annotations

import ast
import copy
import gc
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
    assert scene.require_shape(entity_id="member").radius == 0.5  # members of groups are found too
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


def test_what_is_taken_from_a_scene_is_that_object_whatever_the_scene_does_after():
    """A scene's lists are Python lists and its materials a dict, of objects Python owns."""
    scene = make_scene()
    assert (type(scene.shapes), type(scene.groups[0].lights), type(scene.materials)) == (
        list,
        list,
        dict,
    )
    lens, lamp, member = scene.shapes[0], scene.lights[0], scene.groups[0].shapes[0]
    material, group = scene.materials["glass"], scene.groups[0]
    for i in range(3000):  # more than once what the lists had room for
        scene.shapes.insert(0, Circle(id=f"c{i}", radius=0.1, material_id="glass"))
        scene.lights.append(PointLight(id=f"l{i}"))
        group.shapes.append(Circle(id=f"m{i}", radius=0.1, material_id="glass"))
        scene.materials[f"g{i}"] = Material(kind="glass", ior=1.4)
    assert scene.shapes[-1] is lens and scene.find_shape("member") is member
    lens.radius = 0.75  # still the one in the scene
    assert scene.shapes[-1].radius == 0.75
    scene.shapes.clear(), scene.lights.clear(), scene.groups.clear(), scene.materials.clear()
    del scene
    gc.collect()
    assert (lens.id, lens.radius, lamp.id, member.id, group.id) == (
        "lens",
        0.75,
        "lamp",
        "member",
        "group",
    )
    assert (material.kind, material.ior) == ("glass", 1.5)


def test_a_scene_copies_the_lists_it_is_given_and_not_what_is_in_them():
    ball = Circle(id="ball", radius=0.2, material_id="glass")
    given = [ball]
    one = Scene(shapes=given, materials={"glass": Material(kind="glass")})
    other = Scene(shapes=(shape for shape in given))  # anything that can be gone through
    given.clear()
    assert one.shapes == [ball] and other.shapes[0] is one.shapes[0] is ball
    ball.radius = 0.5  # one shape in two scenes
    assert (one.shapes[0].radius, other.shapes[0].radius) == (0.5, 0.5)
    one.lights = (PointLight(id="lamp"),)
    assert type(one.lights) is list and one.lights[0].id == "lamp"
    # Scenes are equal that hold equal things.
    assert one != other and other == Scene(
        shapes=[Circle(id="ball", radius=0.5, material_id="glass")]
    )


@pytest.mark.parametrize(
    ("spoil", "fault"),
    [
        (lambda scene: scene.shapes.append("ball"), r"shapes\[1\] is a str, not a shape"),
        (
            lambda scene: scene.lights.insert(0, scene.shapes[0]),
            r"lights\[0\] is a .*Circle, not a light",
        ),
        (
            lambda scene: scene.groups.append(scene.shapes[0]),
            r"groups\[1\] is a .*Circle, not a Group",
        ),
        (
            lambda scene: scene.groups[0].lights.append(3),
            r"groups\[0\].lights\[0\] is a int, not a light",
        ),
        (
            lambda scene: scene.materials.update(steel="mirror"),
            "materials are Material objects by name",
        ),
        (lambda scene: scene.shapes.append(scene), r"shapes\[1\] is a .*Scene, not a shape"),
    ],
    ids=["shape", "light", "group", "light of a group", "material", "itself"],
)
def test_what_does_not_belong_in_a_scene_is_named_where_the_scene_is_used(spoil, fault):
    scene = make_scene()
    spoil(scene)
    shot = _lpt2d.Shot(scene=scene)
    session = _lpt2d.RenderSession(32, 32)
    for use in (
        lambda: _lpt2d.scene_fault(scene),
        lambda: _lpt2d.normalize_scene(scene),
        lambda: _lpt2d.save_shot(shot, "/nowhere/shot.json"),
        lambda: session.render_shot(shot),
        lambda: session.trace_paths(shot, 10),
        scene.clone,
    ):
        with pytest.raises(TypeError, match=fault):
            use()
    session.close()
    with pytest.raises(TypeError, match="a shot's scene is a Scene, not a list"):
        _lpt2d.Shot(scene=[])
    with pytest.raises(TypeError, match="a shot's scene is a Scene, not a str"):
        shot.scene = "prism"


def test_a_scene_that_holds_itself_is_collected():
    gc.collect()
    scene = Scene()
    scene.shapes.append(scene)
    group = Group(id="g")
    group.lights.append(group)
    shot = _lpt2d.Shot()
    shot.scene.materials["back"] = shot
    del scene, group, shot
    assert gc.collect() >= 7  # each of them, and each list or dict the cycle went through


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
    # A path's vertices are bound by hand, operator by operator.
    for name in ("VertexList",):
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


@pytest.mark.parametrize(
    "copy", [Scene.clone, copy.copy, copy.deepcopy], ids=["clone", "copy", "deepcopy"]
)
def test_a_copy_of_a_scene_shares_nothing_with_it(copy):
    scene = make_scene()
    copied = copy(scene)
    assert copied == scene
    copied.shapes[0].radius = 9.0
    copied.groups[0].shapes[0].radius = 9.0
    copied.groups[0].transform.rotate = 1.0
    copied.materials["glass"].ior = 2.0
    copied.lights.clear()
    assert scene == make_scene()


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


def test_normalize_scene_refuses_one_object_in_two_places():
    lamp, ball = PointLight(), Circle(material_id="m")
    for scene in (
        Scene(lights=[lamp, lamp]),
        Scene(materials={"m": Material()}, shapes=[ball], groups=[Group(shapes=[ball])]),
    ):
        with pytest.raises(RuntimeError, match="twice"):
            _lpt2d.normalize_scene(scene)
    assert lamp.id == "" and ball.id == ""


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
    shot = Shot(look=Look(exposure=-5.0, color=1.5), trace=TraceDefaults(rays=1000, depth=7))
    other = shot.with_look(exposure=5.0).with_trace(rays=2000, seed_mode="decorrelated")
    assert (other.look.exposure, other.look.color) == (5.0, 1.5)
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
