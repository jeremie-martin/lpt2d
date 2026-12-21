"""Run the GPU R-HRC solver (build/lpt2d-rhrc) on NumPy grids."""

from __future__ import annotations

import os
import subprocess
import tempfile
from pathlib import Path

import numpy as np

TOOL = Path(__file__).resolve().parents[2] / "build" / "lpt2d-rhrc"


def gpu_env() -> dict[str, str]:
    """Environment that reaches the GPU without a display.

    Over SSH with X forwarding, EGL's default display is the forwarded X
    server, which only offers software rendering.
    """
    env = dict(os.environ)
    env.pop("DISPLAY", None)
    env.setdefault("EGL_PLATFORM", "surfaceless")
    return env


def fluence_gpu(emission, opacity, repeats=10, float32=False):
    """Fluence of an (N, N) or (N, N, 3) emission grid; returns (fluence, info)."""
    emission = np.asarray(emission, np.float32)
    if emission.ndim == 2:
        emission = np.repeat(emission[..., None], 3, axis=-1)
    n = emission.shape[0]
    grid = np.concatenate([emission, np.asarray(opacity, np.float32)[..., None]], axis=-1)
    with tempfile.TemporaryDirectory() as tmp:
        src, dst = Path(tmp) / "scene.f32", Path(tmp) / "fluence.f32"
        grid.tofile(src)
        cmd = [
            str(TOOL),
            "--n",
            str(n),
            "--in",
            str(src),
            "--out",
            str(dst),
            "--repeats",
            str(repeats),
        ]
        if float32:
            cmd.append("--float32")
        out = subprocess.run(cmd, check=True, capture_output=True, text=True, env=gpu_env()).stdout
        result = np.fromfile(dst, np.float32).reshape(n, n, 4)[..., :3]
    info = dict(line.split(": ", 1) for line in out.strip().splitlines())
    return result, info
