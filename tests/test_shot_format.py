"""The authored shot: JSON on disk, what the loader refuses, and the CLI reading the same thing."""

from __future__ import annotations

import json
import subprocess
from pathlib import Path

import pytest

import _lpt2d
from anim import (
    Arc,
    Bezier,
    Camera2D,
    Canvas,
    Circle,
    Ellipse,
    Group,
    LightSpectrum,
    Look,
    Material,
    PointLight,
    Polygon,
    PolygonJoinMode,
    ProjectorLight,
    Scene,
    Segment,
    SegmentLight,
    Shot,
    TraceDefaults,
    Transform2D,
)
from anim import Path as PathShape

REPO_ROOT = Path(__file__).resolve().parents[1]
CLI = REPO_ROOT / "build" / "lpt2d-cli"
SCENES = sorted((REPO_ROOT / "scenes").glob("*.json"))


def full_shot() -> Shot:
    """One of each shape and light, a group, and no block left at its defaults."""
    joins = [PolygonJoinMode.auto, PolygonJoinMode.sharp, PolygonJoinMode.smooth]
    m = {"material_id": "glass"}
    return Shot(
        name="full",
        scene=Scene(
            materials={"glass": Material(ior=1.5, transmission=1.0, cauchy_b=5000.0, fill=0.25)},
            shapes=[
                Circle(id="circle", center=[-0.5, 0.0], radius=0.25, **m),
                Segment(id="segment", a=[-0.5, -0.25], b=[0.5, -0.25], **m),
                Arc(id="arc", center=[0.0, 0.5], radius=0.25, angle_start=0.5, sweep=2.0, **m),
                Bezier(id="bezier", p0=[0.0, 0.0], p1=[0.5, 1.0], p2=[1.0, 0.0], **m),
                Polygon(
                    id="polygon",
                    vertices=[[0.0, 0.0], [0.0, 1.0], [1.0, 0.0]],
                    corner_radius=0.25,
                    corner_radii=[0.0, 0.125, 0.25],
                    join_modes=joins,
                    smooth_angle=1.25,
                    **m,
                ),
                Ellipse(id="ellipse", center=[0.5, 0.0], semi_a=0.5, semi_b=0.25, rotation=0.5, **m),
                PathShape(id="path", points=[[0.0, 0.0], [0.5, 1.0], [1.0, 0.0]], closed=True, **m),
            ],
            lights=[
                PointLight(id="lamp", position=[0.0, 0.5], spectrum=LightSpectrum.range(550, 700)),
                SegmentLight(
                    id="tube", a=[-1.0, 0.0], b=[1.0, 0.0],
                    spectrum=LightSpectrum.from_coeffs(-3.0, 0.5, 0.25),
                ),
                ProjectorLight(id="beam", position=[-1.0, 0.0], direction=[1.0, 0.0], source_radius=0.125, spread=0.25),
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
        look=Look(exposure=1.5, saturation=1.75, vignette=0.25, vignette_radius=0.875, tonemap="aces"),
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
    assert [s["type"] for s in data["shapes"]] == list(shapes)
    assert shapes["polygon"]["join_modes"] == ["auto", "sharp", "smooth"]
    assert shapes["polygon"]["corner_radii"] == [0.0, 0.125, 0.25]
    assert shapes["path"]["closed"] is True
    assert lights["lamp"]["spectrum"] == {
        "type": "range", "wavelength_min": 550.0, "wavelength_max": 700.0,
    }  # fmt: skip
    assert lights["tube"]["spectrum"]["spectral_c0"] == -3.0
    assert data["groups"][0]["transform"]["scale"] == [1.0, 2.0]
    assert data["camera"] == {"center": [0.5, 0.25], "width": 3.0}
    assert data["look"]["saturation"] == 1.75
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


def test_defaults_are_written_out(tmp_path):
    """A file states every value it relies on, so changing a default cannot change a saved shot."""
    data = saved(Shot(name="empty"), tmp_path / "a.json")
    assert data["version"] == 12
    fields = {n for n in dir(_lpt2d.Look()) if not n.startswith("_")}
    assert set(data["look"]) == {n for n in fields if not callable(getattr(_lpt2d.Look(), n))}
    assert set(data["trace"]) == {"rays", "batch", "depth", "intensity", "seed_mode"}


def test_version_11_range_lights_are_upgraded(tmp_path):
    data = saved(full_shot(), tmp_path / "a.json")
    data["version"] = 11
    data["lights"] = [
        {
            "id": "orange", "type": "point", "position": [0.0, 0.0], "intensity": 1.0,
            "wavelength_min": 550.0, "wavelength_max": 700.0,
        }
    ]  # fmt: skip
    (tmp_path / "v11.json").write_text(json.dumps(data))
    upgraded = saved(Shot.load(tmp_path / "v11.json"), tmp_path / "v12.json")
    assert upgraded["version"] == 12
    assert upgraded["lights"][0]["spectrum"] == {
        "type": "range", "wavelength_min": 550.0, "wavelength_max": 700.0,
    }  # fmt: skip


@pytest.mark.parametrize(
    ("damage", "message"),
    [
        (lambda d: d.update(version=4), "Unsupported shot version"),
        (lambda d: d.pop("version"), "Unsupported shot version"),
        (lambda d: d.pop("camera"), "requires key: camera"),
        (lambda d: d["look"].pop("gamma"), "requires key: gamma"),
        (lambda d: d["shapes"][0].pop("material_id"), "requires key: material_id"),
        (lambda d: d["shapes"][0].update(material_id="gone"), "unknown material_id: gone"),
        (lambda d: d["shapes"][0].update(id="arc"), "duplicate entity id: arc"),
        (lambda d: d["shapes"][4].update(corner_radii=[0.1]), "corner_radii"),
        (lambda d: d["shapes"][4].update(join_modes=["auto"]), "join_modes"),
        (lambda d: d["shapes"][4].update(join_modes=["auto", "bogus", "auto"]), "join_modes"),
        (lambda d: d["shapes"][0].update(typo=1), "typo"),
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
    """Every scene loads, and saving it changes nothing; all share the default look and trace,
    and a camera with bounds shows all four walls of the room, if there is one."""
    data = json.loads(path.read_text())
    assert saved(Shot.load(path), tmp_path / "again.json") == data
    defaults = saved(Shot(), tmp_path / "defaults.json")
    assert data["look"] == defaults["look"]
    assert data["trace"] == defaults["trace"]
    walls = {s["id"]: s for s in data["shapes"] if s["id"].startswith("wall_")}
    if set(walls) == {"wall_floor", "wall_ceiling", "wall_left", "wall_right"}:
        xs, ys = zip(*(w[end] for w in walls.values() for end in "ab"), strict=True)
        left, bottom, right, top = data["camera"]["bounds"]
        assert left <= min(xs) and bottom <= min(ys)
        assert right >= max(xs) and top >= max(ys)


# ── The CLI ─────────────────────────────────────────────────────────────


def cli(*args) -> subprocess.CompletedProcess:
    return subprocess.run([CLI, *map(str, args)], capture_output=True, text=True, timeout=60)


def test_cli_saves_the_same_shot_with_its_overrides(tmp_path):
    data = saved(full_shot(), tmp_path / "a.json")
    run = cli("--scene", tmp_path / "a.json", "--save-shot", tmp_path / "b.json",
              "--width", 640, "--exposure", 2.5, "--seed-mode", "deterministic")  # fmt: skip
    assert run.returncode == 0, run.stderr
    data["canvas"]["width"] = 640
    data["look"]["exposure"] = 2.5
    data["trace"]["seed_mode"] = "deterministic"
    assert json.loads((tmp_path / "b.json").read_text()) == data


def test_cli_refuses_bad_input_and_writes_nothing(tmp_path):
    bad, output = tmp_path / "bad.json", tmp_path / "out.png"
    good = json.dumps(saved(full_shot(), tmp_path / "a.json"))
    for text, message in [
        (good.replace('"version": 12', '"version": 4'), "Unsupported shot version"),
        (good + " trailing", "Invalid JSON"),
    ]:
        bad.write_text(text)
        run = cli("--scene", bad, "--output", output)
        assert run.returncode != 0
        assert message in run.stderr
    run = cli("--scene", "diamond", "--output", output, "--tonemap", "reinhard_extended")
    assert run.returncode != 0
    assert "Invalid tonemap: reinhard_extended" in run.stderr
    assert not output.exists()
