"""Measures of pictures and films. docs/FRAME_ANALYSIS.md says what each means."""

from __future__ import annotations

import os
import subprocess
from collections.abc import Iterable, Iterator
from dataclasses import dataclass
from typing import Any

import numpy as np

import _lpt2d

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

    ``what`` names measures: ``"tone"``, ``"color"``, ``"detail"``, ``"edges"``, ``"separation"``.
    ``maps`` names maps: ``"detail"``, ``"edges"``, ``"greys"``. ``region`` is an array of bool, the
    pixels to measure (``RenderSession.region`` makes one from a shape or a material). ``against``
    is a second picture of the same size, to measure the difference from. What is not asked for is
    not computed, and is no attribute of the result.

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
