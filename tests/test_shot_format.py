"""The authored shot: JSON on disk, what the loader refuses, and the CLI reading the same thing."""

from __future__ import annotations

import json
import subprocess
from pathlib import Path

import numpy as np
import pytest
from _render import pixels
from PIL import Image

import _lpt2d
from anim import (
    Arc,
    Camera2D,
    Canvas,
    Circle,
    Ellipse,
    Group,
    LightSpectrum,
    Look,
    Material,
    PointLight,
    ProjectorLight,
    Scene,
    Segment,
    SegmentLight,
    Shot,
    Sky,
    TraceDefaults,
    Transform2D,
    tube,
)
from anim import Path as PathShape

REPO_ROOT = Path(__file__).resolve().parents[1]
CLI = REPO_ROOT / "build" / "lpt2d-cli"
SCENES = sorted((REPO_ROOT / "scenes").glob("*.json"))
PICTURES = sorted((REPO_ROOT / "shots").glob("*.json"))


def full_shot() -> Shot:
    """One of each shape and light, a group, and no block left at its defaults."""
    m, open_ = {"material_id": "glass"}, {"material_id": "steel"}
    bar = tube([(-1.0, 0.0), (1.0, 0.0)], 0.25, "glass", left="steel", right="neon", id="bar")
    bar.surface_id = "ember"
    return Shot(
        name="full",
        scene=Scene(
            materials={
                "glass": Material(kind="glass", ior=1.5, dispersion=0.25, color=(0.5, 0.75, 1.0), fill=0.25),
                "steel": Material(kind="mirror", reflectance=0.75, roughness=0.25),
                "neon": Material(kind="diffuse", reflectance=0.5, color=(0.25, 0.5, 1.0), emission=2.0, fill=0.5,
                                 emission_spectrum=LightSpectrum.of_lines([(640.0, 0.0, 1.0), (585.0, 4.0, 0.5)])),
                "ember": Material(kind="absorber", color=(1.0, 0.25, 0.0), emission=0.5, fill=0.25),
            },
            shapes=[
                Circle(id="circle", center=[-0.5, 0.0], radius=0.25, surface_id="steel", **m),
                Segment(id="segment", a=[-0.5, -0.25], b=[0.5, -0.25], **open_),
                Arc(id="arc", center=[0.0, 0.5], radius=0.25, angle_start=0.5, sweep=2.0, **open_),
                Ellipse(id="ellipse", center=[0.5, 0.0], semi_a=0.5, semi_b=0.25, rotation=0.5, surface_id="glass", **m),
                PathShape(id="path", vertices=[(0.0, 0.0), (0.0, 1.0, 0.125), (1.0, 0.0, "smooth")], closed=True, **m),
                PathShape(id="block", vertices=[(0.0, 0.0, 0.0, "steel"), (0.0, 1.0, 0.125, "glass"), (1.0, 0.0, "smooth", "steel")],
                          closed=True, surface_id="steel", **m),
                PathShape(id="line", vertices=[(0.0, 0.0), (0.5, 1.0, "smooth"), (1.0, 0.0, 0.25), (2.0, 0.0)],
                          **open_),
                # A bar with a mirror along one side, one that glows along the other, and at its ends a third.
                bar,
            ],
            lights=[
                PointLight(id="lamp", position=[0.0, 0.5], spectrum=LightSpectrum.range(550, 700)),
                SegmentLight(
                    id="tube", a=[-1.0, 0.0], b=[1.0, 0.0],
                    spectrum=LightSpectrum.colored((1.0, 0.5, 0.25)),
                ),
                ProjectorLight(id="beam", position=[-1.0, 0.0], direction=[1.0, 0.0], source_radius=0.125, spread=0.25,
                               softness=0.5, source="ball", spectrum=LightSpectrum.blackbody(2800.0)),
            ],
            groups=[
                Group(
                    id="group",
                    transform=Transform2D(translate=[0.25, 0.5], rotate=0.5, scale=[1.0, 2.0]),
                    shapes=[Circle(id="member", radius=0.125, **m)],
                )
            ],
        ),
        camera=Camera2D(center=[0.5, 0.25], width=3.0),
        canvas=Canvas(320, 200),
        look=Look(style="aces2", exposure=1.5, depth=0.125, color=1.75, white=4.0, white_softness=2.0, glow=0.5, glow_spread=0.75,
                  background=[0.0, 0.25, 0.5], opacity=0.875, warmth=0.5, tint=-0.5, shadows=1.0, highlights=-2.0,
                  curve=[0.125, 0.375, 0.875], shadow_tone=[-0.5, 0.75], highlight_tone=[0.375, -0.5]),
        trace=TraceDefaults(rays=1234, batch=567, depth=8, intensity=2.0, seed_mode="decorrelated"),
    )  # fmt: skip


def saved(shot: Shot, path: Path) -> dict:
    shot.save(path)
    return json.loads(path.read_text())


def test_everything_survives_a_round_trip(tmp_path):
    data = saved(full_shot(), tmp_path / "a.json")
    shapes = {s["id"]: s for s in data["shapes"]}
    lights = {light["id"]: light for light in data["lights"]}
    # What was authored is in the file ...
    assert [s["type"] for s in data["shapes"]] == [
        "circle",
        "segment",
        "arc",
        "ellipse",
        "path",
        "path",
        "path",
        "path",
    ]
    assert data["materials"]["ember"]["color"] == [1.0, 0.25, 0.0]
    # A surface is there where one was given, and nowhere else.
    assert {id: s["surface_id"] for id, s in shapes.items() if "surface_id" in s} == {
        "circle": "steel",
        "ellipse": "glass",
        "block": "steel",
        "bar": "ember",
    }
    named = [v[3] if len(v) == 4 else "" for v in shapes["bar"]["vertices"]]
    # Along each side, and at each end two arcs with the bar's own surface between them.
    assert sorted(named) == ["", "", *["neon"] * 3, *["steel"] * 3]
    assert shapes["block"]["vertices"] == [
        [0.0, 0.0, 0.0, "steel"],
        [0.0, 1.0, 0.125, "glass"],
        [1.0, 0.0, "smooth", "steel"],
    ]
    assert shapes["path"]["vertices"] == [[0.0, 0.0], [0.0, 1.0, 0.125], [1.0, 0.0, "smooth"]]
    assert shapes["path"]["closed"] is True
    assert shapes["line"]["vertices"] == [
        [0.0, 0.0],
        [0.5, 1.0, "smooth"],
        [1.0, 0.0, 0.25],
        [2.0, 0.0],
    ]
    assert shapes["line"]["closed"] is False
    assert lights["lamp"]["spectrum"] == {
        "type": "range", "wavelength_min": 550.0, "wavelength_max": 700.0,
    }  # fmt: skip
    assert lights["tube"]["spectrum"] == {"type": "color", "color": [1.0, 0.5, 0.25]}
    assert lights["beam"]["spectrum"] == {"type": "blackbody", "temperature": 2800.0}
    assert (lights["beam"]["softness"], lights["beam"]["source"]) == (0.5, "ball")
    assert data["materials"]["glass"] == {
        "type": "glass", "ior": 1.5, "dispersion": 0.25, "absorption": 0.0, "color": [0.5, 0.75, 1.0],
        "roughness": 0.0, "emission": 0.0, "fill": 0.25,
    }  # fmt: skip
    # The light of a material that glows is written when it is not the even white of any light.
    assert data["materials"]["neon"] == {
        "type": "diffuse", "reflectance": 0.5, "color": [0.25, 0.5, 1.0], "emission": 2.0,
        "emission_spectrum": {"type": "lines", "lines": [[640.0, 0.0, 1.0], [585.0, 4.0, 0.5]]}, "fill": 0.5,
    }  # fmt: skip
    assert data["groups"][0]["transform"]["scale"] == [1.0, 2.0]
    assert data["camera"] == {"center": [0.5, 0.25], "width": 3.0}
    assert data["look"] == {
        "style": "aces2", "exposure": 1.5, "depth": 0.125, "color": 1.75, "white": 4.0, "white_softness": 2.0, "glow": 0.5,
        "glow_spread": 0.75, "background": [0.0, 0.25, 0.5], "opacity": 0.875,
        "warmth": 0.5, "tint": -0.5, "shadows": 1.0, "highlights": -2.0, "curve": [0.125, 0.375, 0.875],
        "shadow_tone": [-0.5, 0.75], "highlight_tone": [0.375, -0.5],
    }  # fmt: skip
    assert data["trace"]["seed_mode"] == "decorrelated"
    # ... and loading it back loses none of it.
    assert saved(Shot.load(tmp_path / "a.json"), tmp_path / "b.json") == data


def test_edits_after_loading_are_saved(tmp_path):
    saved(full_shot(), tmp_path / "a.json")
    shot = Shot.load(tmp_path / "a.json")
    shot.scene.require_shape("circle").radius = 0.375
    shot.scene.require_light("beam").position = [-1.0, 0.25]
    shot.scene.require_group("group").transform.translate = [0.75, 0.0]
    data = saved(shot, tmp_path / "b.json")
    assert data["shapes"][0]["radius"] == 0.375
    assert data["lights"][2]["position"] == [-1.0, 0.25]
    assert data["groups"][0]["transform"]["translate"] == [0.75, 0.0]


def test_a_named_glass_is_saved_by_its_name_and_one_of_its_own_by_its_numbers(tmp_path):
    shot = full_shot()
    shot.scene.materials["glass"].glass = "N-SF11"
    data = saved(shot, tmp_path / "named.json")
    assert data["materials"]["glass"] == {
        "type": "glass", "glass": "N-SF11", "absorption": 0.0, "color": [0.5, 0.75, 1.0],
        "roughness": 0.0, "emission": 0.0, "fill": 0.25,
    }  # fmt: skip
    loaded = Shot.load(tmp_path / "named.json").scene.materials["glass"]
    assert loaded == shot.scene.materials["glass"]
    assert (loaded.glass, loaded.ior) == ("N-SF11", pytest.approx(1.78472, abs=1e-5))


def test_a_spectrum_of_lines_is_saved_line_by_line(tmp_path):
    shot = full_shot()
    shot.scene.lights[0].spectrum = LightSpectrum.of_lines(
        [(450.0, 22.0, 0.25), (570.0, 125.0, 0.75)]
    )
    data = saved(shot, tmp_path / "lines.json")
    assert data["lights"][0]["spectrum"] == {
        "type": "lines",
        "lines": [[450.0, 22.0, 0.25], [570.0, 125.0, 0.75]],
    }
    assert (
        Shot.load(tmp_path / "lines.json").scene.lights[0].spectrum == shot.scene.lights[0].spectrum
    )


def test_a_sky_is_saved_with_its_scene(tmp_path):
    shot = full_shot()
    assert saved(shot, tmp_path / "none.json")["sky"]["intensity"] == 0.0  # none is said too
    shot.scene.sky = Sky(0.125, LightSpectrum.blackbody(9000.0))
    data = saved(shot, tmp_path / "sky.json")
    assert data["sky"] == {
        "intensity": 0.125,
        "spectrum": {"type": "blackbody", "temperature": 9000.0},
    }
    assert Shot.load(tmp_path / "sky.json").scene.sky == shot.scene.sky


def test_defaults_are_written_out(tmp_path):
    """A file states every value it relies on, so changing a default cannot change a saved shot."""
    data = saved(Shot(name="empty"), tmp_path / "a.json")
    assert data["version"] == 18
    fields = {n for n in dir(_lpt2d.Look()) if not n.startswith("_")}
    assert set(data["look"]) == {n for n in fields if not callable(getattr(_lpt2d.Look(), n))}
    assert set(data["trace"]) == {"rays", "batch", "depth", "intensity", "seed_mode"}


@pytest.mark.parametrize(
    ("camera", "written"),
    [
        (None, {}),
        (Camera2D(bounds=[-1.0, -2.0, 3.0, 4.0]), {"bounds": [-1.0, -2.0, 3.0, 4.0]}),
        (Camera2D(center=[0.5, 0.25], width=3.0), {"center": [0.5, 0.25], "width": 3.0}),
        # A width alone is about the origin, and a centre alone frames nothing (Camera2D::resolve).
        (Camera2D(width=3.0), {"center": [0.0, 0.0], "width": 3.0}),
        (Camera2D(center=[0.5, 0.25]), {}),
    ],
    ids=["none", "bounds", "centre and width", "width alone", "centre alone"],
)
def test_a_camera_is_written_as_it_frames(tmp_path, camera, written):
    data = saved(Shot(camera=camera), tmp_path / "a.json")
    assert data["camera"] == written
    assert saved(Shot.load(tmp_path / "a.json"), tmp_path / "b.json") == data


def test_saving_names_what_has_no_id_and_writes_nothing_the_loader_would_refuse(tmp_path):
    def unnamed() -> Shot:
        m = {"material_id": "glass"}
        return Shot(
            scene=Scene(
                materials={"glass": Material()},
                shapes=[Circle(radius=0.25, **m), Circle(id="circle_0", radius=0.5, **m)],
                lights=[PointLight()],
                groups=[Group(shapes=[Circle(radius=0.125, **m)])],
            )
        )

    shot = unnamed()
    data = saved(shot, tmp_path / "a.json")
    ids = [
        e["id"]
        for e in (*data["shapes"], *data["lights"], *data["groups"], *data["groups"][0]["shapes"])
    ]
    assert all(ids) and len(set(ids)) == 5
    assert data["shapes"][1]["id"] == "circle_0"  # an id that was given is kept
    assert shot.scene.shapes[0].id == data["shapes"][0]["id"]  # and the shot knows its new names
    assert saved(Shot.load(tmp_path / "a.json"), tmp_path / "b.json") == data
    # The serializer itself names nothing: what it is given is written as it is, or not at all.
    with pytest.raises(RuntimeError, match="shape ids must be non-empty"):
        _lpt2d.save_shot(unnamed().to_cpp(), str(tmp_path / "c.json"))
    assert not (tmp_path / "c.json").exists()


@pytest.mark.parametrize(
    ("damage", "message"),
    [
        (lambda scene: setattr(scene.shapes[0], "radius", 0.0), "shape: radius must be > 0"),
        (
            lambda scene: setattr(scene.shapes[1], "material_id", "glass"),
            "glass fills a closed shape",
        ),
        (
            lambda scene: setattr(scene.shapes[1], "material_id", "gone"),
            "unknown material_id: gone",
        ),
        (lambda scene: setattr(scene.shapes[0], "surface_id", "gone"), "unknown surface_id: gone"),
        (
            lambda scene: scene.shapes[4].vertices.__setitem__(0, (0.0, 0.0, 0.0, "gone")),
            "unknown surface_id: gone",
        ),
        (
            lambda scene: setattr(scene.shapes[0], "material_id", "steel"),
            "only a closed shape of glass has a surface",
        ),
        (
            lambda scene: setattr(scene.shapes[6], "surface_id", "steel"),
            "only a closed shape of glass has a surface",
        ),
        (lambda scene: setattr(scene.lights[0], "intensity", -1.0), "intensity must be >= 0"),
        (lambda scene: setattr(scene.lights[0], "position", (np.nan, 0)), "position must be finite"),
        (lambda scene: setattr(scene.lights[1], "b", (0, np.inf)), "a and b must be finite"),
        (lambda scene: setattr(scene.lights[2], "direction", (np.inf, 0)), "direction must be finite"),
        (lambda scene: setattr(scene.sky, "intensity", -0.1), "sky: intensity must be >= 0"),
        (
            lambda scene: setattr(scene.sky, "spectrum", LightSpectrum.blackbody(100.0)),
            "sky: spectrum.temperature must be between 500 and 40000 kelvin",
        ),
        (
            lambda scene: setattr(scene.materials["glass"], "ior", 0.5),
            "material glass: ior must be >= 1",
        ),
    ],
)
def test_a_scene_that_means_nothing_is_refused_not_rendered(damage, message):
    """What the loader would refuse, a session refuses too, with the same words; ids it does not need."""
    shot = full_shot()
    shot.canvas = Canvas(64, 36)
    shot.trace.rays = 1000
    for shape in shot.scene.shapes:
        shape.id = ""
    session = _lpt2d.RenderSession(64, 36)
    assert session.render_shot(shot.to_cpp()).total_rays == 1000
    damage(shot.scene)
    with pytest.raises(ValueError, match=message):
        session.render_shot(shot.to_cpp())
    with pytest.raises(ValueError, match=message):
        session.trace_paths(shot.to_cpp(), 100)


@pytest.mark.parametrize(
    ("damage", "message"),
    [
        (lambda d: d.update(version=4), "Unsupported shot version"),
        (lambda d: d.pop("version"), "Unsupported shot version"),
        (lambda d: d.pop("camera"), "requires key: camera"),
        (lambda d: d.update(version=16), "Unsupported shot version"),
        (
            lambda d: d.update(version=17),
            r'version 17 .*"absorber" has a "color" now.* spectrum of its own, white if none is given',
        ),
        (lambda d: d.update(version=2**32 + 18), "Unsupported shot version"),
        (lambda d: d["canvas"].update(width=2**32 + 1), "canvas.width"),
        (lambda d: d["trace"].update(depth=1 - 2**32), "trace.depth"),
        (lambda d: d["trace"].update(rays=2**63), "trace.rays"),
        (lambda d: d["canvas"].update(height=0), "canvas.height"),
        (lambda d: d["camera"].update(width=-1), "camera"),
        (lambda d: d.update(camera={"bounds": [1, 0, 1, 1]}), "camera"),
        (lambda d: d["trace"].update(batch=0), "trace.batch"),
        (lambda d: d["trace"].update(depth=-1), "trace.depth"),
        (lambda d: d["trace"].update(rays=-1), "trace.rays"),
        (lambda d: d["trace"].update(intensity=-1), "trace.intensity"),
        (lambda d: d["shapes"][2].update(sweep=-0.1), "sweep"),
        (lambda d: d["shapes"][2].update(sweep=7), "sweep"),
        (lambda d: d["materials"]["ember"].pop("color"), "requires key: color"),
        *(
            (lambda d, key=key: d["look"].pop(key), f"requires key: {key}")
            for key in (
                "depth",
                "warmth",
                "tint",
                "shadows",
                "highlights",
                "curve",
                "shadow_tone",
                "highlight_tone",
            )
        ),
        (lambda d: d["look"].pop("style"), 'requires key: style.*"style": "film"'),
        (lambda d: d["look"].update(style="aces"), "invalid film style: aces"),
        (lambda d: d["look"].update(shadows=-3), "look: shadows"),
        (lambda d: d["look"].update(curve=[0.1, 0.8]), "curve must contain exactly 3 numbers"),
        (lambda d: d["look"].update(curve=[0.4, 0.3, 0.8]), "look: curve"),
        (lambda d: d["look"].update(curve=[0.1, 0.3, 1.0]), "look: curve"),
        (lambda d: d["look"].update(shadow_tone=[0.5, 1]), "look: shadow_tone"),
        (lambda d: d["look"].update(highlight_tone=[0.5, True]), "must be a number"),
        *(
            (lambda d, key=key: d["look"].update({key: 1.0}), f"unknown key in look: {key}")
            for key in ("tonemap", "normalize", "white_point", "gamma", "saturation", "vignette")
        ),
        (lambda d: d["look"].update(white=0.0), "look: white must be > 0"),
        (lambda d: d["look"].update(glow_spread=1.5), "glow_spread must be between 0 and 1"),
        (lambda d: d["shapes"][0].pop("material_id"), "requires key: material_id"),
        (lambda d: d["shapes"][0].update(material_id="gone"), "unknown material_id: gone"),
        (lambda d: d["shapes"][0].update(surface_id="gone"), "unknown surface_id: gone"),
        (lambda d: d["shapes"][0].update(surface_id=""), "surface_id must be a non-empty string"),
        (lambda d: d["shapes"][1].update(surface_id="steel"), "unknown key in .*surface_id"),
        (lambda d: d["shapes"][2].update(surface_id="steel"), "unknown key in .*surface_id"),
        (lambda d: d["shapes"][6].update(surface_id="steel"), "only a closed shape of glass"),
        (
            lambda d: d["shapes"][5]["vertices"].__setitem__(0, [0.0, 0.0, "steel"]),
            'must be a radius or "smooth"',
        ),
        (
            lambda d: d["shapes"][5]["vertices"].__setitem__(0, [0.0, 0.0, 0.0, "gone"]),
            "unknown surface_id: gone",
        ),
        (lambda d: d["shapes"][0].update(id="arc"), "duplicate entity id: arc"),
        (
            lambda d: d["shapes"][4]["vertices"].__setitem__(1, [0.0, 1.0, "round"]),
            'must be a radius or "smooth"',
        ),
        (lambda d: d["shapes"][4]["vertices"].__setitem__(1, [0.0]), r"vertices\[1\] must be"),
        (
            lambda d: d["shapes"][4]["vertices"].__setitem__(1, [0.0, 1.0, -0.5]),
            r"vertices\[1\] radius must be >= 0",
        ),
        (
            lambda d: d["shapes"][4].update(vertices=[[0.0, 0.0], [1.0, 0.0]]),
            "a closed path needs at least 3 vertices",
        ),
        (lambda d: d["shapes"][4].update(corner_radius=0.1), "corner_radius"),
        (
            lambda d: d["shapes"][6]["vertices"].__setitem__(3, [2.0, 0.0, "smooth"]),
            "end of an open path",
        ),
        (lambda d: d["shapes"][6].update(vertices=[[0.0, 0.0]]), "path needs at least 2 vertices"),
        (lambda d: d["shapes"][0].update(radius=0.0), "radius must be > 0"),
        (lambda d: d["shapes"][4].pop("closed"), "requires key: closed"),
        (lambda d: d["groups"][0]["shapes"][0].update(radius=-1.0), "radius must be > 0"),
        (lambda d: d["groups"][0]["transform"].update(scale=[0.0, 1.0]), "scale must not be 0"),
        (
            lambda d: d["shapes"][1].update(material_id="glass"),
            "shape segment: glass fills a closed shape",
        ),
        (lambda d: d["shapes"][3].update(semi_b=-1.0), "semi_a and semi_b must be > 0"),
        (lambda d: d["shapes"][0].update(typo=1), "typo"),
        (
            lambda d: d["materials"]["glass"].update(type="metal"),
            "type must be one of glass, mirror",
        ),
        (lambda d: d["materials"]["glass"].update(reflectance=0.5), "reflectance"),
        (lambda d: d["materials"]["glass"].pop("dispersion"), "requires key: dispersion"),
        (lambda d: d["materials"]["glass"].update(ior=0.9), "material glass: ior must be >= 1"),
        (
            lambda d: d["materials"]["glass"].update(ior=1.1),
            "the index of red light would be under 1",
        ),
        (lambda d: d["materials"]["glass"].update(glass="N-BK7"), "glass"),  # a name or two numbers
        (
            lambda d: (
                [d["materials"]["glass"].pop(k) for k in ("ior", "dispersion")]
                and d["materials"]["glass"].update(glass="unobtainium")
            ),
            "glass 'unobtainium' is not one of N-BK7",
        ),
        (
            lambda d: d["materials"]["glass"].update(roughness=1.5),
            "roughness must be between 0 and 1",
        ),
        (
            lambda d: d["materials"]["glass"].update(color=[1.0, 0.5, 1.5]),
            "color must have each channel",
        ),
        (lambda d: d["materials"]["glass"].update(absorption=-1.0), "absorption must be >= 0"),
        (lambda d: d["lights"][0].update(intensity=-1.0), "light lamp: intensity must be >= 0"),
        (
            lambda d: d["lights"][0].update(spectrum={"type": "lines", "lines": []}),
            "spectrum must have from 1 to 16 lines",
        ),
        (
            lambda d: d["lights"][0].update(
                spectrum={"type": "lines", "lines": [[300.0, 0.0, 1.0]]}
            ),
            "a line's wavelength must be between 380 and 780",
        ),
        (
            lambda d: d["lights"][0].update(
                spectrum={"type": "lines", "lines": [[500.0, 0.0, 0.0]]}
            ),
            "spectrum must have a line of some weight",
        ),
        (
            lambda d: d["lights"][0].update(spectrum={"type": "lines", "lines": [[500.0, 0.0]]}),
            "lines must hold",
        ),
        (
            lambda d: d["lights"][0]["spectrum"].update(wavelength_min=300.0),
            "380 <= wavelength_min",
        ),
        (
            lambda d: d["lights"][0]["spectrum"].update(wavelength_max=500.0),
            "wavelength_min <= wavelength_max",
        ),
        (lambda d: d["lights"][1]["spectrum"].update(white_mix=0.5), "white_mix"),
        (
            lambda d: d["lights"][2]["spectrum"].update(temperature=100.0),
            "between 500 and 40000 kelvin",
        ),
        (lambda d: d["lights"][2].update(direction=[0.0, 0.0]), "direction must have a length"),
        (lambda d: d["lights"][2].update(softness=2.0), "softness must be between 0 and 1"),
        (lambda d: d["lights"][2].update(profile="soft"), "profile"),
        (lambda d: d["lights"][2].pop("source"), "requires key: source"),
        (lambda d: d.pop("sky"), "requires key: sky"),
        (lambda d: d["sky"].update(intensity=-1.0), "sky: intensity must be >= 0"),
        (lambda d: d["sky"].update(color=[1, 1, 1]), "unknown key in sky: color"),
        (lambda d: d["sky"].update(intensity="bright"), "sky.intensity must be a number"),
    ],
    ids=lambda v: v.replace(" ", "_") if isinstance(v, str) else "",
)
def test_damaged_files_are_refused(tmp_path, damage, message):
    data = saved(full_shot(), tmp_path / "a.json")
    damage(data)
    (tmp_path / "bad.json").write_text(json.dumps(data))
    with pytest.raises(RuntimeError, match=message):
        Shot.load(tmp_path / "bad.json")


@pytest.mark.parametrize("path", SCENES, ids=lambda p: p.stem)
def test_built_in_scenes_are_in_canonical_form(tmp_path, path):
    """Every scene loads, and saving it changes nothing; all share the default trace and,
    but for the exposure, look; and a camera with bounds shows all four walls of the room, if there is one."""
    data = json.loads(path.read_text())
    assert saved(Shot.load(path), tmp_path / "again.json") == data
    defaults = saved(Shot(), tmp_path / "defaults.json")
    assert data["look"] == {**defaults["look"], "exposure": data["look"]["exposure"]}
    assert data["trace"] == defaults["trace"]
    walls = {s["id"]: s for s in data["shapes"] if s["id"].startswith("wall_")}
    if set(walls) == {"wall_floor", "wall_ceiling", "wall_left", "wall_right"}:
        xs, ys = zip(*(w[end] for w in walls.values() for end in "ab"), strict=True)
        left, bottom, right, top = data["camera"]["bounds"]
        assert left <= min(xs) and bottom <= min(ys)
        assert right >= max(xs) and top >= max(ys)


@pytest.mark.parametrize("path", PICTURES, ids=lambda p: p.stem)
def test_finished_pictures_open_and_save_unchanged(tmp_path, path):
    assert saved(Shot.load(path), tmp_path / "again.json") == json.loads(path.read_text())


# ── The CLI ─────────────────────────────────────────────────────────────


def cli(*args) -> subprocess.CompletedProcess:
    return subprocess.run([CLI, *map(str, args)], capture_output=True, text=True, timeout=60)


@pytest.mark.parametrize(
    ("flag", "bad"),
    [
        ("--width", "96px"),
        ("--height", 2**32 + 1),
        ("--rays", 2**63),
        ("--frame", "first"),
        ("--intensity", "bright"),
        ("--background", "0.5,0.1"),
    ],
)
def test_cli_does_not_publish_partially_parsed_numbers(tmp_path, flag, bad):
    path = tmp_path / "last.json"
    path.write_bytes(b"previous")
    run = cli("--scene", "prism", "--save-shot", path, flag, bad)
    assert run.returncode == 1 and run.stderr
    assert path.read_bytes() == b"previous"


def test_cli_reports_render_failure_without_aborting(tmp_path):
    path = tmp_path / "out.png"
    run = cli("--scene", "prism", "--width", 30000, "--height", 30000, "--output", path)
    assert run.returncode == 1 and "cannot hold an image" in run.stderr
    assert not path.exists()


def test_cli_saves_the_same_shot_with_its_overrides(tmp_path):
    data = saved(full_shot(), tmp_path / "a.json")
    run = cli("--scene", tmp_path / "a.json", "--save-shot", tmp_path / "b.json",
              "--width", 640, "--style", "agx", "--exposure", 2.5, "--look-depth", 0.25, "--color", 0.5, "--white", 3,
              "--white-softness", 1.5, "--glow", 0.125, "--glow-spread", 1, "--background", "0.5,0.25,0",
              "--warmth", -1, "--tint", 1, "--shadows", -2, "--highlights", 3, "--curve", "0.2,0.6,0.8",
              "--shadow-tone", "0.6,0.8", "--highlight-tone", "0,-1", "--opacity", 0.5, "--seed-mode", "deterministic")  # fmt: skip
    assert run.returncode == 0, run.stderr
    data["canvas"]["width"] = 640
    data["look"] = {
        "style": "agx", "exposure": 2.5, "depth": 0.25, "color": 0.5, "white": 3.0, "white_softness": 1.5, "glow": 0.125,
        "glow_spread": 1.0, "background": [0.5, 0.25, 0.0], "opacity": 0.5,
        "warmth": -1, "tint": 1, "shadows": -2, "highlights": 3, "curve": [0.2, 0.6, 0.8],
        "shadow_tone": [0.6, 0.8], "highlight_tone": [0, -1],
    }  # fmt: skip
    data["trace"]["seed_mode"] = "deterministic"
    assert json.loads((tmp_path / "b.json").read_text()) == data


def test_cli_renders_what_a_session_renders(tmp_path):
    """The picture and the light before the look (`--hdr`), byte for byte."""
    shot = full_shot()
    shot.trace.rays = 50_000
    shot.save(tmp_path / "a.json")
    run = cli(
        "--scene", tmp_path / "a.json", "--output", tmp_path / "a.png", "--hdr", tmp_path / "a.pfm"
    )
    assert run.returncode == 0, run.stderr

    session = _lpt2d.RenderSession(320, 200)
    try:
        result = session.render_shot(shot.to_cpp())
        light = np.array(session.read_light())
    finally:
        session.close()
    assert light.max() > 0.0
    picture = np.asarray(Image.open(tmp_path / "a.png"))
    # A portable float map: three lines of text, then rows of little-endian floats from the bottom up.
    kind, size, scale, floats = (tmp_path / "a.pfm").read_bytes().split(b"\n", 3)
    assert (kind, size, scale) == (b"PF", b"320 200", b"-1.0")
    written = np.frombuffer(floats, "<f4").reshape(200, 320, 3)[::-1]
    assert np.array_equal(written, light)
    assert np.array_equal(picture, pixels(result))


def test_cli_refuses_bad_input_and_writes_nothing(tmp_path):
    bad, output = tmp_path / "bad.json", tmp_path / "out.png"
    good = json.dumps(saved(full_shot(), tmp_path / "a.json"))
    for text, message in [
        (good.replace('"version": 18', '"version": 17'), 'give it "emission_spectrum"'),
        (good + " trailing", "Invalid JSON"),
    ]:
        bad.write_text(text)
        run = cli("--scene", bad, "--output", output)
        assert run.returncode != 0
        assert message in run.stderr
    for flag, bad_value in [("--curve", "0.2,0.5"), ("--tint", "blue"), ("--shadow-tone", "1,0,1")]:
        run = cli("--scene", "diamond", "--output", output, flag, bad_value)
        assert run.returncode != 0 and "Expected" in run.stderr
    run = cli("--scene", "diamond", "--output", output, "--white", 0)
    assert run.returncode != 0
    assert "Invalid look: white must be > 0" in run.stderr
    run = cli("--scene", "diamond", "--output", output, "--style", "aces")
    assert run.returncode != 0 and "Invalid film style: aces" in run.stderr
    run = cli("--scene", "diamond", "--output", output, "--tonemap", "aces")
    assert run.returncode != 0
    assert "Unknown option: --tonemap" in run.stderr
    run = cli(
        "--scene", "diamond", "--output", output, "--fast"
    )  # half-float sums, which lost light
    assert run.returncode != 0
    assert "Unknown option: --fast" in run.stderr
    assert not output.exists()


def test_version_17_diagnostic_leads_to_a_loadable_look(tmp_path):
    path = tmp_path / "prism.json"
    prism = json.loads((REPO_ROOT / "scenes/prism.json").read_text())
    old = json.loads(json.dumps(prism))
    old["version"] = 17
    fields = "style warmth tint shadows highlights curve shadow_tone highlight_tone".split()
    for field in fields:
        del old["look"][field]
    path.write_text(json.dumps(old))
    with pytest.raises(RuntimeError, match="version 17") as refused:
        Shot.load(path)
    message = str(refused.value)
    assert "standalone presets" in message and "docs/AUTHORED.md#look" in message
    guide = (REPO_ROOT / "docs/AUTHORED.md").read_text()
    migration = guide.split("### From version 17 to 18")[1].split("## ")[0]
    assert "(#look)" in migration and "standalone" in migration
    sample = guide.split("## Look\n")[1].split("```json")[1].split("```")[0]
    neutral = json.loads("{" + sample + "}")["look"]
    old["version"] = 18
    for field in fields:
        assert field in message
        old["look"][field] = neutral[field]
    path.write_text(json.dumps(old))
    assert saved(Shot.load(path), tmp_path / "again.json") == prism


def test_material_names_round_trip_without_truncation(tmp_path):
    shot = Shot(scene=Scene(materials={"a": Material(kind="mirror"), "a\0b": Material(kind="glass")},
                            shapes=[Circle(id="disc", material_id="a\0b")]))
    path = tmp_path / "names.json"
    shot.save(path)
    loaded = Shot.load(path).scene
    assert loaded.materials["a"].kind == "mirror"
    assert loaded.materials[loaded.shapes[0].material_id].kind == "glass"
