"""The examples run as a reader would run them."""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

import pytest

from anim import Shot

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


def test_example_saves_its_shot(tmp_path):
    script = next(p for p in EXAMPLES if p.stem == "beam_chamber_starter")
    run(script, "--save-json", tmp_path / "shot.json")
    shot = Shot.load(tmp_path / "shot.json")
    assert shot.scene.shapes
    assert shot.scene.lights
