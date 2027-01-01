"""The examples run as a reader would run them."""

from __future__ import annotations

import runpy
import subprocess
import sys
from pathlib import Path

import pytest
from PIL import Image

import anim

REPO_ROOT = Path(__file__).resolve().parents[1]
EXAMPLES = sorted((REPO_ROOT / "examples" / "python").glob("*.py"))


def run(script: Path, *args) -> None:
    result = subprocess.run(
        [sys.executable, script, *map(str, args)], capture_output=True, text=True, timeout=180
    )
    assert result.returncode == 0, result.stderr


@pytest.mark.parametrize("script", EXAMPLES, ids=lambda p: p.stem)
def test_example_renders_a_frame(tmp_path, script):
    run(script, "--frame", 0, "--output", tmp_path / "frame.png")
    assert (tmp_path / "frame.png").read_bytes().startswith(b"\x89PNG")


@pytest.mark.parametrize("sampling", ["weighted", "ears"])
def test_example_still_uses_the_movie_sampler(tmp_path, sampling):
    # Both the geometry and the beam have moved since the calibration frame.
    script = REPO_ROOT / "examples" / "python" / "twin_prisms_scene_patch.py"
    path = tmp_path / "frame.png"
    run(script, "--frame", 75, "--sampling", sampling, "--output", path)

    example = runpy.run_path(str(script))
    timeline = anim.Timeline(example["DURATION"], fps=30)
    settings = example["make_settings"]()
    animate = example["frame"]
    if sampling == "ears":
        sampling = anim.plan_ears(anim.resolve_frame(animate, timeline, settings=settings))
    expected = anim.render_frame(animate, timeline, frame=75, settings=settings, sampling=sampling)
    with Image.open(path) as image:
        assert image.tobytes() == expected.pixels


@pytest.mark.parametrize("script", EXAMPLES, ids=lambda p: p.stem)
def test_example_saves_its_shot(tmp_path, script):
    run(script, "--save-json", tmp_path / "shot.json")
    shot = anim.Shot.load(tmp_path / "shot.json")
    assert shot.scene.shapes
    assert shot.scene.lights
