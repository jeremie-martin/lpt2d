"""Measures of pictures and films. docs/FRAME_ANALYSIS.md says what each means."""

from __future__ import annotations

import os
import subprocess
from collections.abc import Iterable, Iterator
from dataclasses import dataclass
from typing import Any

import numpy as np

import _lpt2d

from .types import Light, Material, Shot, Sky

_session: _lpt2d.MeasureSession | None = None


def measure(
    image: Any,
    *what: str,
    maps: Iterable[str] = (),
    region: np.ndarray | None = None,
    against: Any = None,
) -> _lpt2d.Measures:
    """Measure a picture: a ``RenderResult``, or an array (height, width, 3) of sRGB as displayed,
    8-bit codes or floats of 0 to 1.

    ``what`` names measures: ``"tone"``, ``"color"``, ``"detail"``, ``"edges"``, ``"hold"``, ``"separation"``.
    ``maps`` names maps: ``"detail"``, ``"edges"``, ``"hold"``, ``"steps"``, ``"against"``, ``"greys"``.
    ``region`` is an array of bool, the pixels to measure (``RenderSession.region`` makes one from a
    shape or a material). ``against`` is a second picture of the same size, to measure the difference
    from. What is not asked for is not computed, and is no attribute of the result.

    A session measures the frame it has just rendered without reading it back:
    ``session.measure("tone")``, with the same arguments. What has no answer in the picture or the
    region is NaN. Any thread may call this.
    """
    global _session
    if _session is None:
        _session = _lpt2d.MeasureSession()
    return _session.measure(image, *what, maps=maps, region=region, against=against)


@dataclass(frozen=True)
class FilmMeasures:
    """A film of n frames, over time. Per frame, not per second: compare films of one frame rate."""

    lightness: np.ndarray  # mean L* of each frame: n
    flicker: np.ndarray  # its second difference, before - 2 now + after: n - 2
    # 95th percentile of the pixels' Oklab difference from the frame before: n - 1
    change: np.ndarray


def measure_film(
    film: str | os.PathLike | Iterable[Any], *, region: np.ndarray | None = None
) -> FilmMeasures:
    """Measure a film, a frame at a time: a file ffmpeg reads, or pictures as ``measure`` takes. They
    may all be one array, filled again for each frame."""
    frames = _decoded(film) if isinstance(film, (str, os.PathLike)) else film
    lightness, change, before = [], [], None
    for frame in frames:
        if not isinstance(frame, _lpt2d.RenderResult):
            frame = np.array(frame)  # the next may be written over it
        m = measure(frame, "tone", region=region, against=before)
        lightness.append(m.tone.mean)
        if before is not None:
            change.append(m.against.p95)
        before = frame
    if not lightness:
        raise ValueError("measure_film: the film has no frame")
    means = np.array(lightness)
    return FilmMeasures(means, means[:-2] - 2.0 * means[1:-1] + means[2:], np.array(change))


def _decoded(path: str | os.PathLike) -> Iterator[np.ndarray]:
    """The frames of a file as stored, each once, by ffmpeg."""
    command = [
        "ffmpeg",
        "-v",
        "error",
        "-i",
        os.fspath(path),
        "-map",
        "0:v:0",
        "-fps_mode",
        "passthrough",
    ]
    command += ["-f", "image2pipe", "-c:v", "ppm", "-pix_fmt", "rgb24", "-"]
    with subprocess.Popen(command, stdout=subprocess.PIPE) as ffmpeg:
        assert ffmpeg.stdout is not None
        while ffmpeg.stdout.readline():  # P6, then the size and the largest value, a line each
            width, height = map(int, ffmpeg.stdout.readline().split())
            ffmpeg.stdout.readline()
            data = ffmpeg.stdout.read(width * height * 3)
            if len(data) == width * height * 3:
                yield np.frombuffer(data, np.uint8).reshape(height, width, 3)
    if ffmpeg.returncode:
        raise RuntimeError(f"measure_film: ffmpeg cannot read {os.fspath(path)}")


@dataclass(frozen=True)
class SourceMeasures:
    """One source's share of the light and what changes in the picture without it."""

    light: float
    seen: float
    gives: float
    takes: float
    without: _lpt2d.RenderResult | None
    maps: dict[str, np.ndarray]


@dataclass(frozen=True)
class Sources:
    """Lamps by id (including those in groups), glowing materials by name, and the sky."""

    lamps: dict[str, SourceMeasures]
    materials: dict[str, SourceMeasures]
    sky: SourceMeasures
    whole: _lpt2d.RenderResult | None


class _Source:
    """Turn a source off and back on, leaving the lamp in place for auto framing."""

    def __init__(self, source: Light | Sky | Material):
        self.source = source
        self.light = 0.0
        self.power = source.emission if isinstance(source, Material) else source.intensity
        # What it shows by: what sends out rays and what is painted, a glowing body's core or the
        # tube of a neon, go out together as in the editor.
        names = ("emission", "fill") if isinstance(source, Material) else ("intensity", "glow")
        self.shown = {name: getattr(source, name) for name in names if hasattr(source, name)}

    def switch(self, on: bool):
        for name, value in self.shown.items():
            setattr(self.source, name, value if on else 0.0)


def sources(
    shot: Shot | _lpt2d.Shot,
    *,
    width: int = 640,
    rays: int | None = None,
    frame: int = 0,
    pictures: bool = False,
    maps: bool = False,
) -> Sources:
    """Render the whole shot, then leave each source out in turn, keeping its look and trace
    settings. ``rays`` overrides the shot's count for every render. The shot is left as it was.

    ``light`` is the share of the light before the look, measured with that source alone.
    ``seen`` is the share of pixels changed by at least 0.03 in Oklab. ``gives`` and ``takes`` are the
    shares of the grid of ``hold`` where the step is at least 0.02 stronger or weaker with it.
    ``maps=True`` keeps the three masks, ``pictures=True`` the whole picture and each one without.
    """
    if isinstance(shot, Shot):
        shot = shot.to_cpp()
    if min(width, shot.canvas.width, shot.canvas.height) < 1:
        raise ValueError("sources: width and canvas dimensions must be positive")
    height = max(1, round(width * shot.canvas.height / shot.canvas.width))
    scene = shot.scene.clone()
    _lpt2d.normalize_scene(scene)
    small = _lpt2d.Shot(
        scene=scene,
        camera=shot.camera,
        canvas=_lpt2d.Canvas(width, height),
        look=shot.look,
        trace=shot.trace,
    )
    if rays is not None:
        small.trace.rays = rays

    lamps = {lamp.id: _Source(lamp) for group in (scene, *scene.groups) for lamp in group.lights}
    materials = {name: _Source(scene.materials[name]) for name in _lpt2d.glowing_materials(scene)}
    sky = _Source(scene.sky)
    all_sources = [*lamps.values(), *materials.values(), sky]

    session = _lpt2d.RenderSession(width, height)
    try:
        whole = session.render_shot(small, frame)
        steps = session.measure(maps=("steps",)).maps["steps"]

        # Luminance of linear sRGB. Divide by the sum of the separate renders: their
        # rays are distributed differently when all the lamps shine at once.
        for source in all_sources:
            source.switch(False)
        for source in all_sources:
            if source.power:
                source.switch(True)
                session.trace_shot(small, frame)
                rgb = session.read_light().sum(axis=(0, 1), dtype=np.float64)
                source.light = float(rgb @ [0.2126, 0.7152, 0.0722])
                source.switch(False)
        total = sum(source.light for source in all_sources)
        for source in all_sources:
            source.switch(True)

        def contribution(source: _Source) -> SourceMeasures:
            if any(source.shown.values()):
                source.switch(False)
                without = (session.render_shot if pictures else session.trace_shot)(small, frame)
                comparison = session.measure(maps=("steps", "against"), against=whole).maps
                source.switch(True)
                seen = comparison["against"] >= 0.03
                change = steps - comparison["steps"]
            else:
                without = whole if pictures else None
                seen = np.zeros((height, width), bool)
                change = np.zeros_like(steps)
            gives, takes = change >= 0.02, change <= -0.02
            return SourceMeasures(
                source.light / total if total else float("nan"),
                float(seen.mean()),
                float(gives.mean()),
                float(takes.mean()),
                without,
                dict(seen=seen, gives=gives, takes=takes) if maps else {},
            )

        return Sources(
            {name: contribution(lamp) for name, lamp in lamps.items()},
            {name: contribution(material) for name, material in materials.items()},
            contribution(sky),
            whole if pictures else None,
        )
    finally:
        session.close()
